/*
 * Verify MDIClient ignores non-WS_EX_MDICHILD overlay/pane children during activation and destruction.
 */
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

#define WM_MDIDESTROY 0x0221
#define WM_MDIACTIVATE 0x0222
#define WM_MDINEXT 0x0224

typedef struct {
    HANDLE WindowMenu;
    UINT FirstChild;
} TEST_CLIENTCREATE;

static unsigned failures, pane_mdi_activate;
static HWND g_client;

static void check(BOOL ok, const char *s)
{
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &w, 0);
    if (!ok)
        failures++;
}

static LRESULT CALLBACK pane_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_MDIACTIVATE)
        pane_mdi_activate++;
    return DefWindowProcW(h, m, w, l);
}

static LRESULT CALLBACK mdi_child_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    return DefMDIChildProcW(h, m, w, l);
}

static LRESULT CALLBACK frame_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_CREATE) {
        TEST_CLIENTCREATE ccs = {0, 100};
        g_client = CreateWindowExW(0, L"MDIClient", 0, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                                   0, 0, 300, 200, h, (HMENU)1, GetModuleHandleW(0), &ccs);
        return 0;
    }
    return DefFrameProcW(h, g_client, m, w, l);
}

void mainCRTStartup(void)
{
    HINSTANCE mod = GetModuleHandleW(0);
    WNDCLASSW fcls = {.lpfnWndProc = frame_proc, .hInstance = mod, .lpszClassName = L"MdiNonChildFrame"};
    WNDCLASSW ccls = {.lpfnWndProc = mdi_child_proc, .hInstance = mod, .lpszClassName = L"MdiNonChildDoc"};
    WNDCLASSW pcls = {.lpfnWndProc = pane_proc, .hInstance = mod, .lpszClassName = L"MdiNonChildPane"};
    RegisterClassW(&fcls);
    RegisterClassW(&ccls);
    RegisterClassW(&pcls);

    HWND frame = CreateWindowExW(0, L"MdiNonChildFrame", L"Frame", WS_OVERLAPPEDWINDOW, 0, 0, 400, 300, 0, 0, mod, 0);
    check(frame && g_client, "MDI frame and client created");

    HWND pane = CreateWindowExW(0, L"MdiNonChildPane", L"", WS_CHILD | WS_VISIBLE, 0, 0, 100, 100, g_client, 0, mod, 0);
    MDICREATESTRUCTW mcs = {L"MdiNonChildDoc", L"Doc1", mod, CW_USEDEFAULT, CW_USEDEFAULT, 200, 150, 0, 0};
    HWND doc1 = (HWND)SendMessageW(g_client, WM_MDICREATE, 0, (LPARAM)&mcs);
    check(pane && doc1, "pane and MDI child document created");

    check((HWND)SendMessageW(g_client, WM_MDIGETACTIVE, 0, 0) == doc1, "doc1 is active before close");

    SendMessageW(g_client, WM_MDIACTIVATE, (WPARAM)pane, 0);
    check((HWND)SendMessageW(g_client, WM_MDIGETACTIVE, 0, 0) == doc1, "WM_MDIACTIVATE ignores non-MDICHILD pane");

    SendMessageW(g_client, WM_MDINEXT, (WPARAM)doc1, 0);
    check((HWND)SendMessageW(g_client, WM_MDIGETACTIVE, 0, 0) == doc1, "WM_MDINEXT ignores non-MDICHILD pane");

    SendMessageW(g_client, WM_MDIDESTROY, (WPARAM)doc1, 0);
    check(pane_mdi_activate == 0, "WM_MDIDESTROY does not send WM_MDIACTIVATE to non-MDICHILD pane");
    check((HWND)SendMessageW(g_client, WM_MDIGETACTIVE, 0, 0) == nullptr, "active MDI child clears to NULL");

    DestroyWindow(frame);
    check(!failures, "MDI NONCHILD REGRESSION PASS");
    ExitProcess(!!failures);
}
