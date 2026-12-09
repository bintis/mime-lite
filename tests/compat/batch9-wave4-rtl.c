#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>

static unsigned g_failures;

static void log_line(const char *prefix, const char *msg)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD w;
    WriteFile(out, prefix, (DWORD)lstrlenA(prefix), &w, nullptr);
    WriteFile(out, msg, (DWORD)lstrlenA(msg), &w, nullptr);
    WriteFile(out, "\r\n", 2, &w, nullptr);
}

static void check(BOOL ok, const char *name)
{
    if (ok) {
        log_line("PASS ", name);
    } else {
        log_line("FAIL ", name);
        g_failures++;
    }
}

typedef DWORD(NTAPI *PFN_NtGdiSetLayout)(HDC, LONG, DWORD);

static LRESULT CALLBACK rtl_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void mainCRTStartup(void)
{
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = rtl_wnd_proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"Batch9Wave4RtlClass";
    check(RegisterClassW(&wc) != 0, "register RTL test class");

    /* 1. e16ce04a: ProcessDefaultLayout & inheritance */
    DWORD layout = 99;
    check(GetProcessDefaultLayout(&layout) && layout == 0, "e16ce04a: initial process default layout is 0");
    SetLastError(0);
    check(!SetProcessDefaultLayout(8) && GetLastError() == ERROR_INVALID_PARAMETER,
          "e16ce04a: invalid layout bit 8 rejected with ERROR_INVALID_PARAMETER");
    check(SetProcessDefaultLayout(LAYOUT_RTL), "e16ce04a: SetProcessDefaultLayout(LAYOUT_RTL) succeeds");
    check(GetProcessDefaultLayout(&layout) && layout == LAYOUT_RTL, "e16ce04a: GetProcessDefaultLayout returns LAYOUT_RTL");

    HWND top_rtl = CreateWindowExW(0, wc.lpszClassName, L"RTL Top",
                                   WS_OVERLAPPEDWINDOW | WS_VSCROLL,
                                   100, 100, 320, 220, nullptr, nullptr, inst, nullptr);
    check(top_rtl != nullptr, "e16ce04a: top-level RTL window created");
    check((GetWindowLongW(top_rtl, GWL_EXSTYLE) & WS_EX_LAYOUTRTL) != 0,
          "e16ce04a: top-level window inherits WS_EX_LAYOUTRTL from process default");

    check(SetProcessDefaultLayout(0), "e16ce04a: restore process default layout to 0");

    HWND child_inherit = CreateWindowExW(0, wc.lpszClassName, L"Child", WS_CHILD,
                                         10, 20, 40, 30, top_rtl, nullptr, inst, nullptr);
    check(child_inherit != nullptr && (GetWindowLongW(child_inherit, GWL_EXSTYLE) & WS_EX_LAYOUTRTL) != 0,
          "e16ce04a: child inherits WS_EX_LAYOUTRTL from RTL parent");

    HWND no_inherit_parent = CreateWindowExW(WS_EX_LAYOUTRTL | WS_EX_NOINHERITLAYOUT, wc.lpszClassName, L"NoInh",
                                             WS_OVERLAPPEDWINDOW, 120, 120, 240, 180, nullptr, nullptr, inst, nullptr);
    HWND child_no_inherit = CreateWindowExW(0, wc.lpszClassName, L"ChildNoInh", WS_CHILD,
                                            10, 10, 40, 30, no_inherit_parent, nullptr, inst, nullptr);
    check(child_no_inherit != nullptr && (GetWindowLongW(child_no_inherit, GWL_EXSTYLE) & WS_EX_LAYOUTRTL) == 0,
          "e16ce04a: WS_EX_NOINHERITLAYOUT stops child from inheriting WS_EX_LAYOUTRTL");

    /* 2. cad9c105: RTL child placement from right edge & mirrored window DC */
    RECT p_client, c_rect;
    GetClientRect(top_rtl, &p_client);
    MapWindowPoints(top_rtl, nullptr, (POINT *)&p_client, 2);
    GetWindowRect(child_inherit, &c_rect);
    check(c_rect.right == p_client.right - 10 && c_rect.left == p_client.right - 50 &&
              c_rect.top == p_client.top + 20 && c_rect.bottom == p_client.top + 50,
          "cad9c105: RTL child placed relative to parent right edge");

    LONG old_right = p_client.right;
    SetWindowPos(top_rtl, nullptr, 100, 100, 380, 220, SWP_NOZORDER | SWP_NOACTIVATE);
    GetClientRect(top_rtl, &p_client);
    MapWindowPoints(top_rtl, nullptr, (POINT *)&p_client, 2);
    GetWindowRect(child_inherit, &c_rect);
    check(p_client.right == old_right + 60 && c_rect.right == p_client.right - 10,
          "cad9c105: resizing RTL parent keeps child anchored to right edge");

    HDC wdc = GetDC(top_rtl);
    check(wdc != nullptr && GetLayout(wdc) == LAYOUT_RTL, "cad9c105: GetDC on RTL window returns mirrored DC");
    check((GetTextAlign(wdc) & (TA_LEFT | TA_RIGHT | TA_CENTER)) == TA_LEFT,
          "fe202c9e: mirrored window DC reports TA_LEFT via GetTextAlign");
    HDC compat = CreateCompatibleDC(wdc);
    check(compat != nullptr && GetLayout(compat) == LAYOUT_RTL,
          "1bed5b78: CreateCompatibleDC inherits LAYOUT_RTL from mirrored DC");
    DeleteDC(compat);
    ReleaseDC(top_rtl, wdc);

    /* 3. fe202c9e + 1bed5b78: mirrored DC drawing, blits, NOMIRRORBITMAP, SetLayoutWidth, clip box */
    HDC src_dc = CreateCompatibleDC(nullptr);
    HDC dst_dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bmi = {0};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = 32;
    bmi.bmiHeader.biHeight = -16;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    DWORD *src_bits = nullptr, *dst_bits = nullptr;
    HBITMAP src_bmp = CreateDIBSection(src_dc, &bmi, DIB_RGB_COLORS, (void **)&src_bits, nullptr, 0);
    HBITMAP dst_bmp = CreateDIBSection(dst_dc, &bmi, DIB_RGB_COLORS, (void **)&dst_bits, nullptr, 0);
    check(src_bmp != nullptr && dst_bmp != nullptr && src_bits != nullptr && dst_bits != nullptr,
          "fe202c9e: create 32x16 DIB sections");
    HBITMAP old_src = (HBITMAP)SelectObject(src_dc, src_bmp);
    HBITMAP old_dst = (HBITMAP)SelectObject(dst_dc, dst_bmp);

    /* Paint distinct left (red) and right (blue) halves in src_bmp (width 8 at x=0..7) */
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 4; x++)
            src_bits[y * 32 + x] = 0x00FF0000u; /* red in BGRX = R=255 */
        for (int x = 4; x < 8; x++)
            src_bits[y * 32 + x] = 0x000000FFu; /* blue */
    }

    check(SetLayout(dst_dc, LAYOUT_RTL) == 0 && GetLayout(dst_dc) == LAYOUT_RTL,
          "fe202c9e: SetLayout(LAYOUT_RTL) on memory DC");

    POINT pt = {2, 3};
    check(LPtoDP(dst_dc, &pt, 1) && pt.x == 29 && pt.y == 3,
          "fe202c9e: LPtoDP mirrors x to width-1-x");
    check(DPtoLP(dst_dc, &pt, 1) && pt.x == 2 && pt.y == 3,
          "fe202c9e: DPtoLP round-trips mirrored x");

    /* PatBlt logical [2, 2) to [6, 6) -> physical [26, 2) to [30, 6) */
    HBRUSH green = CreateSolidBrush(RGB(0, 255, 0));
    HBRUSH old_br = (HBRUSH)SelectObject(dst_dc, green);
    check(PatBlt(dst_dc, 2, 2, 4, 4, PATCOPY), "fe202c9e: PatBlt on mirrored DC");
    check((dst_bits[3 * 32 + 26] & 0xFFFFFFu) == 0x0000FF00u &&
              (dst_bits[3 * 32 + 29] & 0xFFFFFFu) == 0x0000FF00u &&
              (dst_bits[3 * 32 + 3] & 0xFFFFFFu) == 0x00000000u,
          "fe202c9e: PatBlt lands at mirrored physical pixels [26..29]");
    SelectObject(dst_dc, old_br);
    DeleteObject(green);

    /* BitBlt mirrored: logical x=0..7 -> physical x=24..31, with red (src 0..3) at physical 28..31 and blue (src 4..7) at 24..27 */
    for (int i = 0; i < 32 * 16; i++)
        dst_bits[i] = 0;
    check(BitBlt(dst_dc, 0, 0, 8, 8, src_dc, 0, 0, SRCCOPY), "fe202c9e: mirrored BitBlt succeeds");
    check((dst_bits[1 * 32 + 31] & 0xFFFFFFu) == 0x00FF0000u &&
              (dst_bits[1 * 32 + 24] & 0xFFFFFFu) == 0x000000FFu,
          "fe202c9e: mirrored BitBlt flips horizontal pixel order");

    /* BitBlt with NOMIRRORBITMAP: orientation preserved (red on left of dest rect, blue on right) */
    for (int i = 0; i < 32 * 16; i++)
        dst_bits[i] = 0;
    check(BitBlt(dst_dc, 2, 0, 8, 8, src_dc, 0, 0, SRCCOPY | NOMIRRORBITMAP),
          "1bed5b78: BitBlt with NOMIRRORBITMAP succeeds");
    /* Logical x=2..10 mirrors to x0=29, x1=21; NOMIRRORBITMAP swaps -> 21..29 (red at 21..24, blue at 25..28) */
    check((dst_bits[1 * 32 + 22] & 0xFFFFFFu) == 0x00FF0000u &&
              (dst_bits[1 * 32 + 27] & 0xFFFFFFu) == 0x000000FFu,
          "1bed5b78: NOMIRRORBITMAP preserves bitmap orientation");

    /* Clip rect on mirrored DC */
    check(IntersectClipRect(dst_dc, 2, 1, 10, 7) != ERROR, "fe202c9e: IntersectClipRect on mirrored DC");
    RECT cbox = {0};
    check(GetClipBox(dst_dc, &cbox) != ERROR && cbox.left == 2 && cbox.top == 1 && cbox.right == 10 && cbox.bottom == 7,
          "fe202c9e: GetClipBox round-trips logical rect on mirrored DC");

    /* NtGdiSetLayout width parameter (SetLayoutWidth) */
    HMODULE w32u = GetModuleHandleW(L"win32u.dll");
    if (!w32u)
        w32u = LoadLibraryW(L"win32u.dll");
    PFN_NtGdiSetLayout pSetLayout = w32u ? (PFN_NtGdiSetLayout)GetProcAddress(w32u, "NtGdiSetLayout") : nullptr;
    check(pSetLayout != nullptr, "1bed5b78: NtGdiSetLayout exported by win32u");
    if (pSetLayout) {
        pSetLayout(dst_dc, 19, LAYOUT_RTL);
        POINT lp = {3, 4};
        check(LPtoDP(dst_dc, &lp, 1) && lp.x == 16 && lp.y == 4,
              "1bed5b78: NtGdiSetLayout width=19 mirrors x=3 to 16");
    }

    SelectObject(src_dc, old_src);
    SelectObject(dst_dc, old_dst);
    DeleteObject(src_bmp);
    DeleteObject(dst_bmp);
    DeleteDC(src_dc);
    DeleteDC(dst_dc);

    /* 4. 240540cb: RTL vertical scrollbar sits on the left; WS_EX_LEFTSCROLLBAR cancels it back to right */
    RECT wr;
    GetWindowRect(top_rtl, &wr);
    GetClientRect(top_rtl, &p_client);
    MapWindowPoints(top_rtl, nullptr, (POINT *)&p_client, 2);
    SCROLLBARINFO sbi = {0};
    sbi.cbSize = sizeof(sbi);
    check(GetScrollBarInfo(top_rtl, OBJID_VSCROLL, &sbi) &&
              sbi.rcScrollBar.right == p_client.left && sbi.rcScrollBar.left < sbi.rcScrollBar.right,
          "240540cb: RTL window vertical scrollbar sits on left of client area");
    LONG vx = (sbi.rcScrollBar.left + sbi.rcScrollBar.right) / 2;
    LONG vy = (sbi.rcScrollBar.top + sbi.rcScrollBar.bottom) / 2;
    LRESULT ht_v = SendMessageW(top_rtl, WM_NCHITTEST, 0, MAKELPARAM(vx, vy));
    check(ht_v == HTVSCROLL, "240540cb: WM_NCHITTEST hits HTVSCROLL on left of RTL window");

    HWND rtl_both = CreateWindowExW(WS_EX_LAYOUTRTL | WS_EX_LEFTSCROLLBAR, wc.lpszClassName, L"Both",
                                    WS_OVERLAPPEDWINDOW | WS_VSCROLL, 150, 150, 300, 200,
                                    nullptr, nullptr, inst, nullptr);
    RECT bc;
    GetClientRect(rtl_both, &bc);
    MapWindowPoints(rtl_both, nullptr, (POINT *)&bc, 2);
    SCROLLBARINFO sbi2 = {0};
    sbi2.cbSize = sizeof(sbi2);
    check(GetScrollBarInfo(rtl_both, OBJID_VSCROLL, &sbi2) && sbi2.rcScrollBar.left == bc.right,
          "240540cb: WS_EX_LAYOUTRTL | WS_EX_LEFTSCROLLBAR puts scrollbar back on right");

    /* 5. 9d3b042b: RTL mirrored caption buttons on the left */
    TITLEBARINFOEX tbi = {0};
    tbi.cbSize = sizeof(tbi);
    SendMessageW(top_rtl, WM_GETTITLEBARINFOEX, 0, (LPARAM)&tbi);
    LONG mid_x = (wr.left + wr.right) / 2;
    check(tbi.rgrect[5].right > tbi.rgrect[5].left && tbi.rgrect[5].right < mid_x,
          "9d3b042b: RTL caption close button is on the left side of title bar");
    LONG cx = (tbi.rgrect[5].left + tbi.rgrect[5].right) / 2;
    LONG cy = (tbi.rgrect[5].top + tbi.rgrect[5].bottom) / 2;
    LRESULT ht_close = SendMessageW(top_rtl, WM_NCHITTEST, 0, MAKELPARAM(cx, cy));
    check(ht_close == HTCLOSE, "9d3b042b: WM_NCHITTEST hits HTCLOSE on left-side RTL close button");

    DestroyWindow(rtl_both);
    DestroyWindow(no_inherit_parent);
    DestroyWindow(top_rtl);

    if (g_failures == 0)
        log_line("", "BATCH9 WAVE4 RTL REGRESSION PASS");
    else
        log_line("FAIL ", "batch9-wave4-rtl had failures");
    ExitProcess(g_failures ? 1 : 0);
}
