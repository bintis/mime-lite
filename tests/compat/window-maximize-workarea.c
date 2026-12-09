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
    failures += !ok;
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void pump_ms(DWORD ms)
{
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < ms) {
        MSG msg;
        while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(20);
    }
}

static int abs_i(int v)
{
    return v < 0 ? -v : v;
}

void mainCRTStartup(void)
{
    HMODULE user = GetModuleHandleW(L"user32.dll");
    typedef BOOL(WINAPI * PFN_SPDAC)(void *);
    PFN_SPDAC spdac = (PFN_SPDAC)GetProcAddress(user, "SetProcessDpiAwarenessContext");
    if (spdac)
        spdac((void *)(intptr_t)-4); /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */

    WNDCLASSW wc = {0};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleW(0);
    wc.lpszClassName = L"MimeMaxWorkareaTest";
    RegisterClassW(&wc);

    RECT wa = {0};
    BOOL got_wa = SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    report(got_wa && wa.right > wa.left && wa.bottom > wa.top,
           "SPI_GETWORKAREA non-empty: [%d,%d,%d,%d]", (int)wa.left, (int)wa.top, (int)wa.right, (int)wa.bottom);

    /* 1. Standard WS_OVERLAPPEDWINDOW maximized */
    HWND h_std = CreateWindowExW(0, wc.lpszClassName, L"MaxWorkStd", WS_OVERLAPPEDWINDOW, 40, 40, 800, 600, 0, 0,
                                 wc.hInstance, 0);
    ShowWindow(h_std, SW_SHOWMAXIMIZED);
    UpdateWindow(h_std);
    pump_ms(900);

    HMONITOR mon = MonitorFromWindow(h_std, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {.cbSize = sizeof(mi)};
    BOOL got_mi = GetMonitorInfoW(mon, &mi);
    int work_w = (int)(mi.rcWork.right - mi.rcWork.left);
    int work_h = (int)(mi.rcWork.bottom - mi.rcWork.top);
    report(got_mi && EqualRect(&wa, &mi.rcWork),
           "rcWork equals SPI_GETWORKAREA: rcWork=[%d,%d,%d,%d] rcMon=[%d,%d,%d,%d]",
           (int)mi.rcWork.left, (int)mi.rcWork.top, (int)mi.rcWork.right, (int)mi.rcWork.bottom,
           (int)mi.rcMonitor.left, (int)mi.rcMonitor.top, (int)mi.rcMonitor.right, (int)mi.rcMonitor.bottom);

    RECT wr_std = {0}, cr_std = {0};
    GetWindowRect(h_std, &wr_std);
    GetClientRect(h_std, &cr_std);
    int std_w = (int)(cr_std.right - cr_std.left);
    int std_h = (int)(wr_std.bottom - wr_std.top);
    int pad_x = (int)((wr_std.right - wr_std.left) - std_w);
    report(abs_i(std_w - work_w) <= 4 && abs_i((std_h - pad_x) - work_h) <= 4,
           "WS_OVERLAPPEDWINDOW maximized fits work area: cr=%dx%d wr=%dx%d work=%dx%d pad=%d",
           std_w, (int)cr_std.bottom, (int)(wr_std.right - wr_std.left), std_h, work_w, work_h, pad_x);
    DestroyWindow(h_std);
    pump_ms(100);

    /* 2. Non-WS_THICKFRAME overlapped window with WS_MAXIMIZEBOX */
    HWND h_nothick = CreateWindowExW(0, wc.lpszClassName, L"MaxWorkNoThick",
                                     WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX,
                                     40, 40, 800, 600, 0, 0, wc.hInstance, 0);
    ShowWindow(h_nothick, SW_SHOWMAXIMIZED);
    UpdateWindow(h_nothick);
    pump_ms(900);

    RECT wr_nt = {0}, cr_nt = {0};
    GetWindowRect(h_nothick, &wr_nt);
    GetClientRect(h_nothick, &cr_nt);
    int nt_h = (int)(wr_nt.bottom - wr_nt.top);
    report(abs_i(nt_h - std_h) <= 4 && abs_i((int)cr_nt.bottom - (int)cr_std.bottom) <= 4,
           "non-WS_THICKFRAME maximized matches WS_OVERLAPPEDWINDOW: cr=%dx%d wr=%dx%d (expected h~%d)",
           (int)cr_nt.right, (int)cr_nt.bottom, (int)(wr_nt.right - wr_nt.left), nt_h, std_h);
    DestroyWindow(h_nothick);
    pump_ms(100);

    /* 3. Borderless custom-chrome overlapped window (style 0x150b8000 pattern: no WS_CAPTION, no WS_THICKFRAME, no WS_POPUP) */
    HWND h_custom = CreateWindowExW(0, wc.lpszClassName, L"MaxWorkCustom", WS_OVERLAPPEDWINDOW,
                                    40, 40, 800, 600, 0, 0, wc.hInstance, 0);
    SetWindowLongW(h_custom, GWL_STYLE,
                   (LONG)(WS_CLIPSIBLINGS | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX));
    SetWindowPos(h_custom, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    ShowWindow(h_custom, SW_SHOWMAXIMIZED);
    UpdateWindow(h_custom);
    pump_ms(900);

    RECT wr_custom = {0}, cr_custom = {0};
    GetWindowRect(h_custom, &wr_custom);
    GetClientRect(h_custom, &cr_custom);
    int cust_w = (int)(wr_custom.right - wr_custom.left);
    int cust_h = (int)(wr_custom.bottom - wr_custom.top);
    report(abs_i(cust_w - work_w) <= 4 && abs_i(cust_h - work_h) <= 4 &&
               abs_i((int)cr_custom.bottom - work_h) <= 4,
           "custom-chrome (no WS_CAPTION/WS_THICKFRAME) maximized fits work area: wr=%dx%d cr=%dx%d work=%dx%d",
           cust_w, cust_h, (int)cr_custom.right, (int)cr_custom.bottom, work_w, work_h);
    DestroyWindow(h_custom);

    report(failures == 0, "window-maximize-workarea summary: failures=%u", failures);
    ExitProcess(failures ? 1u : 0u);
}
