/*
 * Regression test for DefWindowProcW(WM_RBUTTONUP) -> WM_CONTEXTMENU synthesis
 * and multi-level child bubbling preserving originating HWND in wParam.
 */
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

static unsigned failures;

static void report(BOOL ok, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = wvsprintfA(buf, fmt, ap);
    va_end(ap);
    DWORD written = 0;
    HANDLE out = GetStdHandle((DWORD)-11);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, 0);
    WriteFile(out, buf, (DWORD)n, &written, 0);
    WriteFile(out, "\r\n", 2, &written, 0);
    if (!ok)
        failures++;
}

static int g_ctx_count;
static HWND g_ctx_target;
static HWND g_ctx_receiver;
static POINT g_ctx_pt;
static BOOL g_eat_rbuttonup;

static LRESULT CALLBACK top_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_RBUTTONUP && g_eat_rbuttonup)
        return 0;
    if (msg == WM_CONTEXTMENU) {
        g_ctx_count++;
        g_ctx_receiver = hwnd;
        g_ctx_target = (HWND)wp;
        g_ctx_pt.x = (SHORT)LOWORD(lp);
        g_ctx_pt.y = (SHORT)HIWORD(lp);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK pass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void mainCRTStartup(void)
{
    HINSTANCE inst = GetModuleHandleW(0);
    WNDCLASSW wc = {0};
    wc.hInstance = inst;
    wc.lpfnWndProc = top_proc;
    wc.lpszClassName = L"MimeRButtonCtxTop";
    RegisterClassW(&wc);

    wc.lpfnWndProc = pass_proc;
    wc.lpszClassName = L"MimeRButtonCtxChild";
    RegisterClassW(&wc);

    HWND top = CreateWindowExW(0, L"MimeRButtonCtxTop", L"CtxTop", WS_OVERLAPPEDWINDOW,
                               100, 120, 300, 240, 0, 0, inst, 0);
    HWND child = CreateWindowExW(0, L"MimeRButtonCtxChild", L"", WS_CHILD | WS_VISIBLE,
                                 20, 30, 200, 140, top, 0, inst, 0);
    HWND grand = CreateWindowExW(0, L"MimeRButtonCtxChild", L"", WS_CHILD | WS_VISIBLE,
                                 15, 25, 100, 80, child, 0, inst, 0);
    report(top && child && grand, "created top/child/grandchild windows");

    /* 1. Direct top-level WM_RBUTTONUP -> DefWindowProcW -> WM_CONTEXTMENU */
    g_ctx_count = 0;
    g_eat_rbuttonup = FALSE;
    POINT expected = {42, 53};
    ClientToScreen(top, &expected);
    SendMessageW(top, WM_RBUTTONUP, 0, MAKELPARAM(42, 53));
    report(g_ctx_count == 1 && g_ctx_receiver == top && g_ctx_target == top &&
               g_ctx_pt.x == expected.x && g_ctx_pt.y == expected.y,
           "top-level DefWindowProcW(WM_RBUTTONUP) sends WM_CONTEXTMENU (count=%d pt=%d,%d exp=%d,%d)",
           g_ctx_count, (int)g_ctx_pt.x, (int)g_ctx_pt.y, (int)expected.x, (int)expected.y);

    /* 2. Nested grandchild WM_RBUTTONUP bubbles to top preserving grandchild HWND in wParam */
    g_ctx_count = 0;
    POINT gexp = {11, 17};
    ClientToScreen(grand, &gexp);
    SendMessageW(grand, WM_RBUTTONUP, 0, MAKELPARAM(11, 17));
    report(g_ctx_count == 1 && g_ctx_receiver == top && g_ctx_target == grand &&
               g_ctx_pt.x == gexp.x && g_ctx_pt.y == gexp.y,
           "grandchild WM_RBUTTONUP bubbles WM_CONTEXTMENU preserving target HWND (count=%d match=%d pt=%d,%d exp=%d,%d)",
           g_ctx_count, g_ctx_target == grand ? 1 : 0, (int)g_ctx_pt.x, (int)g_ctx_pt.y, (int)gexp.x, (int)gexp.y);

    /* 3. Consumed WM_RBUTTONUP does not synthesize WM_CONTEXTMENU */
    g_ctx_count = 0;
    g_eat_rbuttonup = TRUE;
    SendMessageW(top, WM_RBUTTONUP, 0, MAKELPARAM(10, 10));
    report(g_ctx_count == 0, "consumed WM_RBUTTONUP does not trigger WM_CONTEXTMENU (count=%d)", g_ctx_count);

    DestroyWindow(top);
    if (failures) {
        report(FALSE, "REGRESSION FAIL (%u failures)", failures);
        ExitProcess(1);
    }
    DWORD written = 0;
    WriteFile(GetStdHandle((DWORD)-11), "REGRESSION PASS\r\n", 17, &written, 0);
    ExitProcess(0);
}
