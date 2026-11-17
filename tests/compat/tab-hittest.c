/*
 * Verify SysTabControl32 returns HTCLIENT on tab items and HTTRANSPARENT outside them,
 * allowing clicks/hit-testing to pass through to underlying sibling pages/controls.
 */
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/commctrl.h>

static unsigned failures;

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

void mainCRTStartup(void)
{
    INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_TAB_CLASSES};
    InitCommonControlsEx(&icc);

    HINSTANCE mod = GetModuleHandleW(0);
    WNDCLASSW cls = {.lpfnWndProc = DefWindowProcW, .hInstance = mod, .lpszClassName = L"TabHitTestHost"};
    RegisterClassW(&cls);

    HWND host = CreateWindowExW(0, L"TabHitTestHost", L"Host", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                100, 100, 420, 320, 0, 0, mod, 0);
    HWND tab = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                               10, 10, 360, 240, host, (HMENU)100, mod, 0);
    TCITEMW item = {.mask = TCIF_TEXT, .pszText = L"General"};
    SendMessageW(tab, TCM_INSERTITEMW, 0, (LPARAM)&item);

    /* Create a sibling page button below the tab control in Z-order (HWND_BOTTOM). */
    HWND page_btn = CreateWindowExW(0, L"Button", L"PageBtn", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                    30, 80, 120, 32, host, (HMENU)101, mod, 0);
    SetWindowPos(tab, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    RECT tab_item = {};
    check((BOOL)SendMessageW(tab, TCM_GETITEMRECT, 0, (LPARAM)&tab_item), "TCM_GETITEMRECT succeeded");

    POINT pt_tab = {(tab_item.left + tab_item.right) / 2, (tab_item.top + tab_item.bottom) / 2};
    ClientToScreen(tab, &pt_tab);
    LRESULT hit_tab = SendMessageW(tab, WM_NCHITTEST, 0, MAKELPARAM(pt_tab.x, pt_tab.y));
    check(hit_tab == HTCLIENT, "WM_NCHITTEST on tab item returns HTCLIENT");

    POINT pt_pane = {90, 96};
    ClientToScreen(host, &pt_pane);
    LRESULT hit_pane = SendMessageW(tab, WM_NCHITTEST, 0, MAKELPARAM(pt_pane.x, pt_pane.y));
    check(hit_pane == HTTRANSPARENT, "WM_NCHITTEST in tab body returns HTTRANSPARENT");

    RECT btn_rc = {};
    GetWindowRect(page_btn, &btn_rc);
    POINT pt_btn = {(btn_rc.left + btn_rc.right) / 2, (btn_rc.top + btn_rc.bottom) / 2};
    LRESULT hit_empty = SendMessageW(tab, WM_NCHITTEST, 0, MAKELPARAM(pt_btn.x, pt_btn.y));
    check(hit_empty == HTTRANSPARENT, "WM_NCHITTEST over underlying sibling returns HTTRANSPARENT");

    DestroyWindow(host);
    check(!failures, "TAB HITTEST REGRESSION PASS");
    ExitProcess(!!failures);
}
