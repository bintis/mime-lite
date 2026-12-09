#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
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

static LRESULT CALLBACK color_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_CREATE) {
        const CREATESTRUCTW *cs = (const CREATESTRUCTW *)lp;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return 0;
    }
    if (msg == WM_ERASEBKGND)
        return 1;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT cr = {0};
        GetClientRect(hwnd, &cr);
        COLORREF color = (COLORREF)(ULONG_PTR)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        HBRUSH br = CreateSolidBrush(color);
        FillRect(hdc, &cr, br);
        DeleteObject(br);
        EndPaint(hwnd, &ps);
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
        Sleep(15);
    }
}

static HRGN make_l_shape(int w1, int h1, int w2, int h2)
{
    HRGN r1 = CreateRectRgn(0, 0, w1, h1);
    HRGN r2 = CreateRectRgn(0, 0, w2, h2);
    CombineRgn(r1, r1, r2, RGN_OR);
    DeleteObject(r2);
    return r1;
}

static COLORREF screen_px(HWND ref, int x, int y)
{
    POINT pt = {x, y};
    ClientToScreen(ref, &pt);
    HDC sdc = GetDC(0);
    COLORREF c = GetPixel(sdc, pt.x, pt.y);
    ReleaseDC(0, sdc);
    return c;
}

void mainCRTStartup(void)
{
    HMODULE user = GetModuleHandleW(L"user32.dll");
    typedef BOOL(WINAPI * PFN_SPDAC)(void *);
    PFN_SPDAC spdac = (PFN_SPDAC)GetProcAddress(user, "SetProcessDpiAwarenessContext");
    if (spdac)
        spdac((void *)(intptr_t)-4); /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */

    WNDCLASSW wc = {0};
    wc.lpfnWndProc = color_proc;
    wc.hInstance = GetModuleHandleW(0);
    wc.lpszClassName = L"MimeShapeClipTest";
    RegisterClassW(&wc);

    const COLORREF c_blue = RGB(0x10, 0x30, 0xd0);
    const COLORREF c_green = RGB(0x20, 0xb0, 0x30);
    const COLORREF c_red = RGB(0xe0, 0x20, 0x20);
    const COLORREF c_yellow = RGB(0xe0, 0xd0, 0x10);
    const COLORREF c_magenta = RGB(0xc0, 0x20, 0xc0);

    HWND top = CreateWindowExW(0, wc.lpszClassName, L"ShapeClipTop",
                               WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                               60, 60, 240, 240, 0, 0, wc.hInstance, (void *)(ULONG_PTR)c_blue);
    UpdateWindow(top);
    pump_ms(120);

    /*
     * Case 1: Upper sibling has an L-shaped COMPLEXREGION [0..80, 0..100] U [0..140, 0..40].
     * Lower sibling occupies [0..200, 0..100] with WS_CLIPSIBLINGS.
     * Cutout [80..200, 40..100] and [140..200, 0..40] must NOT be clipped out of lower sibling,
     * and upper sibling drawing across [0..200, 0..100] must be clipped to its own shape.
     */
    HWND lower = CreateWindowExW(0, wc.lpszClassName, L"Lower",
                                 WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                                 0, 0, 200, 100, top, 0, wc.hInstance, (void *)(ULONG_PTR)c_green);
    HWND upper = CreateWindowExW(0, wc.lpszClassName, L"Upper",
                                 WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                                 0, 0, 200, 100, top, 0, wc.hInstance, (void *)(ULONG_PTR)c_red);
    SetWindowPos(upper, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    SetWindowRgn(upper, make_l_shape(80, 100, 140, 40), TRUE);
    RedrawWindow(top, 0, 0, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    pump_ms(120);

    HDC dc_low = GetDC(lower);
    RECT cb_low = {0};
    int t_low = GetClipBox(dc_low, &cb_low);
    ReleaseDC(lower, dc_low);
    report(t_low == COMPLEXREGION && cb_low.left == 80 && cb_low.top == 0 && cb_low.right == 200 && cb_low.bottom == 100,
           "lower sibling ClipBox honors upper COMPLEXREGION: type=%d [%d,%d,%d,%d]",
           t_low, (int)cb_low.left, (int)cb_low.top, (int)cb_low.right, (int)cb_low.bottom);

    HDC dc_up = GetDC(upper);
    RECT cb_up = {0};
    int t_up = GetClipBox(dc_up, &cb_up);
    ReleaseDC(upper, dc_up);
    report(t_up == COMPLEXREGION && cb_up.left == 0 && cb_up.top == 0 && cb_up.right == 140 && cb_up.bottom == 100,
           "upper shaped child ClipBox honors own Shape: type=%d [%d,%d,%d,%d]",
           t_up, (int)cb_up.left, (int)cb_up.top, (int)cb_up.right, (int)cb_up.bottom);

    COLORREF p_in1 = screen_px(top, 40, 70);
    COLORREF p_in2 = screen_px(top, 110, 20);
    COLORREF p_cut1 = screen_px(top, 110, 70);
    COLORREF p_cut2 = screen_px(top, 170, 20);
    report(p_in1 == c_red && p_in2 == c_red && p_cut1 == c_green && p_cut2 == c_green,
           "sibling pixels match shape: in1=0x%06x in2=0x%06x cut1=0x%06x cut2=0x%06x",
           (unsigned)p_in1, (unsigned)p_in2, (unsigned)p_cut1, (unsigned)p_cut2);

    /*
     * Case 2: Dynamic SetWindowRgn(upper, smaller, TRUE) uncovers [40..80, 0..100] and [80..140, 0..40];
     * WM_PAINT must repaint lower green there.
     */
    SetWindowRgn(upper, CreateRectRgn(0, 0, 30, 100), TRUE);
    pump_ms(120);
    COLORREF p_uncovered = screen_px(top, 55, 50);
    COLORREF p_still_red = screen_px(top, 15, 50);
    report(p_uncovered == c_green && p_still_red == c_red,
           "shrinking child region repaints uncovered lower sibling: uncovered=0x%06x red=0x%06x",
           (unsigned)p_uncovered, (unsigned)p_still_red);

    DestroyWindow(upper);
    DestroyWindow(lower);

    /*
     * Case 3: WS_CLIPCHILDREN parent (top, blue) with shaped child (Auto Hider pattern)
     * Child has rect [0, 110, 200, 230] and shape [60..200, 0..120] U [0..60, 30..80].
     * Parent must NOT have [0..60, 0..30] or [0..60, 80..120] clipped out to black!
     */
    HWND hider = CreateWindowExW(0, wc.lpszClassName, L"AutoHider",
                                 WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                 0, 110, 200, 120, top, 0, wc.hInstance, (void *)(ULONG_PTR)c_yellow);
    HRGN hr1 = CreateRectRgn(60, 0, 200, 120);
    HRGN hr2 = CreateRectRgn(0, 30, 60, 80);
    CombineRgn(hr1, hr1, hr2, RGN_OR);
    DeleteObject(hr2);
    SetWindowRgn(hider, hr1, TRUE);

    /*
     * Case 4: Grandchild inside shaped hider has rect [0, 0, 200, 20] (spanning outside hider's [0..60, 0..30] cutout).
     * Ancestor shape on hider must clip grandchild so [0..60, 110..130] stays parent blue, while [60..200, 110..130] is magenta.
     */
    HWND leaf = CreateWindowExW(0, wc.lpszClassName, L"Leaf",
                                WS_CHILD | WS_VISIBLE,
                                0, 0, 200, 20, hider, 0, wc.hInstance, (void *)(ULONG_PTR)c_magenta);
    RedrawWindow(top, 0, 0, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    pump_ms(120);

    COLORREF p_parent_hole_top = screen_px(top, 20, 120);
    COLORREF p_parent_hole_bot = screen_px(top, 20, 210);
    COLORREF p_tab_strip = screen_px(top, 20, 150);
    COLORREF p_leaf_in = screen_px(top, 100, 120);
    COLORREF p_body_in = screen_px(top, 100, 180);
    report(p_parent_hole_top == c_blue && p_parent_hole_bot == c_blue && p_tab_strip == c_yellow &&
               p_leaf_in == c_magenta && p_body_in == c_yellow,
           "WS_CLIPCHILDREN + ancestor shape: holeTop=0x%06x holeBot=0x%06x tab=0x%06x leafIn=0x%06x bodyIn=0x%06x",
           (unsigned)p_parent_hole_top, (unsigned)p_parent_hole_bot, (unsigned)p_tab_strip,
           (unsigned)p_leaf_in, (unsigned)p_body_in);

    (void)leaf;
    DestroyWindow(top);
    pump_ms(50);

    {
        HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
        typedef HRGN(WINAPI * PFN_CreatePolygonRgn)(const POINT *, int, int);
        PFN_CreatePolygonRgn create_poly = (PFN_CreatePolygonRgn)GetProcAddress(gdi, "CreatePolygonRgn");
        POINT tri[4] = {{10, 10}, {90, 10}, {90, 70}, {10, 70}};
        HRGN poly = create_poly ? create_poly(tri, 4, 1 /* ALTERNATE */) : 0;
        BOOL in_ok = poly && PtInRegion(poly, 50, 40) && !PtInRegion(poly, 5, 5);
        if (poly)
            DeleteObject(poly);
        report(in_ok, "CreatePolygonRgn inline-region replacement + DeleteObject");
    }

    report(failures == 0, "WINDOW SHAPE CLIP REGRESSION %s (failures=%u)", failures == 0 ? "PASS" : "FAIL", failures);
    ExitProcess(failures ? 1 : 0);
}
