/* MDI APIs must recognize applications that superclass MDICLIENT with another class name. */
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#define WM_MDIACTIVATE 0x222
__declspec(dllimport) HWND WINAPI CreateMDIWindowW(LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HINSTANCE,
                                                   LPARAM);
static unsigned fails, activates, contexts;
static int context;
static HWND client;
static void check(BOOL ok, const char *s)
{
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &w, 0);
    if (!ok)
        fails++;
}
static LRESULT CALLBACK child(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_CREATE) {
        const CREATESTRUCTW *create = (const CREATESTRUCTW *)l;
        const MDICREATESTRUCTW *mdi = create->lpCreateParams;
        if (mdi && mdi->lParam == (LPARAM)&context)
            contexts++;
    }
    if (m == WM_MDIACTIVATE && h == (HWND)l)
        activates++;
    return DefMDIChildProcW(h, m, w, l);
}
static LRESULT CALLBACK frame(HWND h, UINT m, WPARAM w, LPARAM l)
{
    return DefFrameProcW(h, client, m, w, l);
}
void mainCRTStartup(void)
{
    HINSTANCE mod = GetModuleHandleW(0);
    WNDCLASSW wc = {.lpfnWndProc = frame, .hInstance = mod, .lpszClassName = L"SuperMdiFrame"};
    RegisterClassW(&wc);
    wc.lpfnWndProc = child;
    wc.lpszClassName = L"SuperMdiChild";
    RegisterClassW(&wc);
    WNDCLASSW mc = {};
    check(GetClassInfoW(0, L"MDICLIENT", &mc), "retrieve MDI client class");
    mc.hInstance = mod;
    mc.lpszClassName = L"ApplicationMdiClient";
    check(RegisterClassW(&mc) != 0, "register MDI superclass");
    HWND f = CreateWindowExW(0, L"SuperMdiFrame", L"Frame", WS_OVERLAPPEDWINDOW, 0, 0, 400, 300, 0, 0, mod, 0);
    struct {
        HANDLE menu;
        UINT id;
    } c = {0, 100};
    client = CreateWindowExW(0, L"ApplicationMdiClient", L"", WS_CHILD | WS_VISIBLE, 0, 0, 300, 200, f, 0, mod, &c);
    check(client != 0, "create superclass client");
    HWND d = CreateMDIWindowW(L"SuperMdiChild", L"Doc1", WS_VISIBLE, 0, 0, 100, 100, client, mod, (LPARAM)&context);
    check(d != 0, "CreateMDIWindow accepts superclass client");
    HWND d2 = CreateWindowExW(WS_EX_MDICHILD, L"SuperMdiChild", L"Doc2", WS_CHILD | WS_VISIBLE, 0, 0, 100, 100, client,
                              0, mod, &context);
    check(d2 != 0, "CreateWindowEx creates superclass MDI child");
    check((HWND)SendMessageW(client, WM_MDIGETACTIVE, 0, 0) == d2, "CreateWindowEx activates superclass MDI child");
    check(activates >= 2, "both children receive activation");
    check(contexts == 2, "both creation paths wrap the application context in MDICREATESTRUCT");
    check((HWND)DefFrameProcW(f, client, WM_MDIGETACTIVE, 0, 0) == d2, "DefFrameProc forwards superclass MDI messages");
    DestroyWindow(f);
    check(!fails, "MDI SUPERCLASS REGRESSION PASS");
    ExitProcess(fails ? 1 : 0);
}
