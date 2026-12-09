#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>

#ifndef SPI_SETNONCLIENTMETRICS
#define SPI_SETNONCLIENTMETRICS 0x002A
#endif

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

typedef BOOL(NTAPI *PFN_NtUserSetImeHotKey)(ULONG, UINT, UINT, HKL, ULONG);
typedef BOOL(NTAPI *PFN_NtUserGetImeHotKey)(ULONG, UINT *, UINT *, HKL *);
typedef BOOL(NTAPI *PFN_NtGdiGetMonitorID)(HDC, DWORD, LPWSTR);
typedef BOOL(NTAPI *PFN_NtGdiSetIcmMode)(HDC, ULONG, ULONG);
typedef BOOL(NTAPI *PFN_NtUserGetPointerDeviceRects)(HANDLE, RECT *, RECT *);

static int g_ncact_count;
static int g_child_moved;
static int g_wh_shell_redraw;
static int g_wh_shell_lit;

static LRESULT CALLBACK flash_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCACTIVATE)
        g_ncact_count++;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK scroll_child_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_MOVE)
        g_child_moved++;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK wh_shell_proc(int code, WPARAM wp, LPARAM lp)
{
    if (code == 6 /* HSHELL_REDRAW */) {
        g_wh_shell_redraw++;
        if (lp)
            g_wh_shell_lit++;
    }
    return CallNextHookEx(NULL, code, wp, lp);
}

static void test_7cbd051f_nonclientmetrics(void)
{
    NONCLIENTMETRICSW orig = {};
    orig.cbSize = sizeof(orig);
    check(SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(orig), &orig, 0) != FALSE,
          "7cbd051f: SPI_GETNONCLIENTMETRICS initial");
    NONCLIENTMETRICSW mod = orig;
    mod.iMenuHeight = 30;
    mod.iMenuWidth = 30;
    check(SystemParametersInfoW(SPI_SETNONCLIENTMETRICS, sizeof(mod), &mod, 0) != FALSE,
          "7cbd051f: SPI_SETNONCLIENTMETRICS succeeds");
    NONCLIENTMETRICSW got = {};
    got.cbSize = sizeof(got);
    check(SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(got), &got, 0) != FALSE && got.iMenuHeight == 30,
          "7cbd051f: SPI_GETNONCLIENTMETRICS reflects updated menu height");
    check(GetSystemMetrics(SM_CYMENUSIZE) == 30 && GetSystemMetrics(SM_CYMENU) == 31,
          "7cbd051f: GetSystemMetrics SM_CYMENUSIZE/SM_CYMENU updated");
    /* Restore original metrics. */
    SystemParametersInfoW(SPI_SETNONCLIENTMETRICS, sizeof(orig), &orig, 0);
}

static void test_flash_and_wh_shell(void)
{
    WNDCLASSW wc = {};
    wc.lpfnWndProc = flash_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"B9W3Flash";
    RegisterClassW(&wc);

    HHOOK hh = SetWindowsHookExW(WH_SHELL, wh_shell_proc, NULL, GetCurrentThreadId());
    check(hh != NULL, "40d683d0: SetWindowsHookExW(WH_SHELL)");

    HWND w = CreateWindowExW(0, L"B9W3Flash", L"FlashMe", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                             40, 40, 220, 140, NULL, NULL, wc.hInstance, NULL);
    check(w != NULL, "d5af044c: flash window created");

    FLASHWINFO bad = {};
    bad.cbSize = sizeof(bad);
    bad.hwnd = (HWND)(ULONG_PTR)0xDEAD;
    bad.dwFlags = FLASHW_CAPTION;
    SetLastError(0);
    check(FlashWindowEx(&bad) == FALSE && GetLastError() == ERROR_INVALID_WINDOW_HANDLE,
          "d5af044c: FlashWindowEx invalid hwnd sets ERROR_INVALID_WINDOW_HANDLE");

    g_ncact_count = 0;
    g_wh_shell_redraw = g_wh_shell_lit = 0;
    FLASHWINFO fi = {sizeof(fi), w, FLASHW_ALL, 1, 20};
    BOOL prev = FlashWindowEx(&fi);
    check(prev != FALSE, "40d683d0: FlashWindowEx returns active state (0x8000)");
    check(g_ncact_count >= 1, "d5af044c: FlashWindowEx triggers WM_NCACTIVATE immediately");

    /* Pump messages until flash timer completes (2 steps * 20ms). */
    DWORD start = GetTickCount();
    while (GetTickCount() - start < 150) {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Sleep(10);
    }
    check(g_ncact_count >= 2, "40d683d0: FlashWindowEx timer advances flash steps");
    check(g_wh_shell_redraw >= 1 && g_wh_shell_lit >= 1,
          "40d683d0: WH_SHELL receives HSHELL_REDRAW with lit flag");

    FLASHWINFO stop = {sizeof(stop), w, FLASHW_STOP, 0, 0};
    FlashWindowEx(&stop);

    /* df8d8fd5: DefWindowProc WM_SETCURSOR sets cursor via CursorSet. */
    SetCursor(NULL);
    SendMessageW(w, WM_SETCURSOR, (WPARAM)w, MAKELPARAM(HTLEFT, WM_MOUSEMOVE));
    check(GetCursor() != NULL, "df8d8fd5: DefWindowProc WM_SETCURSOR(HTLEFT) updates thread cursor");

    UnhookWindowsHookEx(hh);
    DestroyWindow(w);
}

static void test_b576962d_scroll(void)
{
    /* ScrollDC on memory DC shifts pixels and produces exact update rect. */
    HDC dc = CreateCompatibleDC(NULL);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = 32;
    bi.bmiHeader.biHeight = -32;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    ULONG *bits = NULL;
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
    HGDIOBJ old = SelectObject(dc, bm);
    for (int i = 0; i < 32 * 32; i++)
        bits[i] = 0x00112233;
    bits[4 * 32 + 4] = 0x00FF0000;
    RECT sr = {0, 0, 32, 32};
    RECT upd = {};
    HRGN rgn = CreateRectRgn(0, 0, 0, 0);
    check(ScrollDC(dc, 6, 4, &sr, &sr, rgn, &upd) != FALSE, "b576962d: ScrollDC succeeds");
    check((bits[8 * 32 + 10] & 0xFFFFFF) == 0x00FF0000, "b576962d: ScrollDC blitted pixel to shifted pos");
    check(upd.left == 0 && upd.top == 0 && upd.right == 32 && upd.bottom == 32,
          "b576962d: ScrollDC update bounding box covers exposed L-region");
    DeleteObject(rgn);
    SelectObject(dc, old);
    DeleteObject(bm);
    DeleteDC(dc);

    /* ScrollWindowEx moves child and sends WM_MOVE when scroll rect is NULL. */
    WNDCLASSW wc = {};
    wc.lpfnWndProc = scroll_child_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"B9W3Scroll";
    RegisterClassW(&wc);

    HWND p = CreateWindowExW(0, L"B9W3Scroll", L"SP", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                             50, 50, 200, 160, NULL, NULL, wc.hInstance, NULL);
    HWND c = CreateWindowExW(0, L"B9W3Scroll", L"SC", WS_CHILD | WS_VISIBLE,
                             10, 12, 40, 30, p, NULL, wc.hInstance, NULL);
    ValidateRect(p, NULL);
    g_child_moved = 0;
    RECT wupd = {};
    int kind = ScrollWindowEx(p, 5, 7, NULL, NULL, NULL, &wupd, SW_SCROLLCHILDREN | SW_INVALIDATE);
    check(kind != ERROR && kind != NULLREGION, "b576962d: ScrollWindowEx succeeds");
    RECT cr = {};
    GetWindowRect(c, &cr);
    POINT tl = {cr.left, cr.top};
    ScreenToClient(p, &tl);
    check(tl.x == 15 && tl.y == 19 && g_child_moved >= 1,
          "b576962d: ScrollWindowEx SW_SCROLLCHILDREN shifts child and sends WM_MOVE");
    DestroyWindow(p);
}

static void test_be5c09a6_ime_hotkeys(void)
{
    HMODULE w32u = GetModuleHandleW(L"win32u.dll");
    PFN_NtUserSetImeHotKey pSet = (PFN_NtUserSetImeHotKey)GetProcAddress(w32u, "NtUserSetImeHotKey");
    PFN_NtUserGetImeHotKey pGet = (PFN_NtUserGetImeHotKey)GetProcAddress(w32u, "NtUserGetImeHotKey");
    check(pSet && pGet, "be5c09a6: NtUserSetImeHotKey/GetImeHotKey exports present");
    if (!pSet || !pGet)
        return;

    check(pSet(0x10, 0xC002, VK_SPACE, NULL, 2 /* ISHK_ADD */) != FALSE, "be5c09a6: add IME hotkey 0x10");
    UINT mod = 0, vk = 0;
    HKL hkl = (HKL)1;
    check(pGet(0x10, &mod, &vk, &hkl) != FALSE && mod == 0xC002 && vk == VK_SPACE && hkl == NULL,
          "be5c09a6: get IME hotkey 0x10 matches");
    /* Duplicate key in same language (0x10..0x2F = zh-CN) is refused. */
    SetLastError(0);
    check(pSet(0x11, 0xC002, VK_SPACE, NULL, 2) == FALSE && GetLastError() == 1409,
          "be5c09a6: duplicate IME hotkey in same language rejected ERROR_HOTKEY_ALREADY_REGISTERED");
    /* Same key in different language (0x70 = zh-TW) succeeds. */
    check(pSet(0x70, 0xC002, VK_SPACE, NULL, 2) != FALSE,
          "be5c09a6: same key in different language succeeds");
    check(pSet(0x10, 0, 0, NULL, 1 /* ISHK_REMOVE */) != FALSE, "be5c09a6: remove IME hotkey 0x10");
    SetLastError(0);
    check(pGet(0x10, &mod, &vk, NULL) == FALSE && GetLastError() == 1419,
          "be5c09a6: removed IME hotkey returns ERROR_HOTKEY_NOT_REGISTERED");
    check(pSet(0, 0, 0, NULL, 3 /* ISHK_CLEAR */) != FALSE, "be5c09a6: clear IME hotkeys");
}

static void test_dc019b19_points_gesture_monitor_icm(void)
{
    WNDCLASSW wc = {};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"B9W3Misc";
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(0, L"B9W3Misc", L"M", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                             60, 60, 180, 140, NULL, NULL, wc.hInstance, NULL);
    RECT wr = {};
    GetWindowRect(w, &wr);
    POINT pt = {wr.left + 10, wr.top + 10};
    check(LogicalToPhysicalPoint(w, &pt) != FALSE, "dc019b19: LogicalToPhysicalPoint inside succeeds");
    check(PhysicalToLogicalPoint(w, &pt) != FALSE, "dc019b19: PhysicalToLogicalPoint inside succeeds");
    POINT out = {wr.right + 100, wr.bottom + 100};
    check(LogicalToPhysicalPoint(w, &out) == FALSE, "dc019b19: LogicalToPhysicalPoint outside returns FALSE");

    GESTURECONFIG gc_ok = {0, 1, 0};
    check(SetGestureConfig(w, 0, 1, &gc_ok, sizeof(gc_ok)) != FALSE, "dc019b19: SetGestureConfig valid succeeds");
    GESTURECONFIG gc_clash = {0, 1, 1};
    SetLastError(0);
    check(SetGestureConfig(w, 0, 1, &gc_clash, sizeof(gc_clash)) == FALSE && GetLastError() == ERROR_INVALID_PARAMETER,
          "dc019b19: SetGestureConfig want&block overlap fails ERROR_INVALID_PARAMETER");
    GESTURECONFIG gc_zero = {0, 0, 0};
    SetLastError(0);
    check(SetGestureConfig(w, 0, 1, &gc_zero, sizeof(gc_zero)) == FALSE && GetLastError() == ERROR_INVALID_PARAMETER,
          "dc019b19: SetGestureConfig all-zero fails ERROR_INVALID_PARAMETER");

    HMODULE w32u = GetModuleHandleW(L"win32u.dll");
    PFN_NtGdiGetMonitorID pMon = (PFN_NtGdiGetMonitorID)GetProcAddress(w32u, "NtGdiGetMonitorID");
    PFN_NtGdiSetIcmMode pIcm = (PFN_NtGdiSetIcmMode)GetProcAddress(w32u, "NtGdiSetIcmMode");
    PFN_NtUserGetPointerDeviceRects pPtr = (PFN_NtUserGetPointerDeviceRects)GetProcAddress(w32u, "NtUserGetPointerDeviceRects");
    check(pMon && pIcm && pPtr, "dc019b19: win32u exports present");
    if (pMon && pIcm && pPtr) {
        HDC dc = CreateCompatibleDC(NULL);
        WCHAR id[128] = {};
        check(pMon(dc, sizeof(id), id) != FALSE && id[0] == L'M', "dc019b19: NtGdiGetMonitorID returns monitor ID");
        check(pMon(dc, 4, id) == FALSE, "dc019b19: NtGdiGetMonitorID rejects too-small buffer");
        check(pIcm(dc, 1, 2) != FALSE && pIcm(NULL, 1, 2) == FALSE, "dc019b19: NtGdiSetIcmMode validates DC");
        RECT r1 = {}, r2 = {};
        SetLastError(0);
        check(pPtr((HANDLE)1, &r1, &r2) == FALSE && GetLastError() == ERROR_INVALID_HANDLE,
              "dc019b19: NtUserGetPointerDeviceRects sets ERROR_INVALID_HANDLE");
        DeleteDC(dc);
    }
    DestroyWindow(w);
}

void mainCRTStartup(void)
{
    test_7cbd051f_nonclientmetrics();
    test_flash_and_wh_shell();
    test_b576962d_scroll();
    test_be5c09a6_ime_hotkeys();
    test_dc019b19_points_gesture_monitor_icm();
    if (g_failures == 0)
        log_line("BATCH9 WAVE3 ", "REGRESSION PASS");
    else
        log_line("BATCH9 WAVE3 ", "REGRESSION FAIL");
    ExitProcess(g_failures ? 1 : 0);
}
