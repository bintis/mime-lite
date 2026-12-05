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

#ifndef TWF_FINETOUCH
#define TWF_FINETOUCH 0x00000001
#define TWF_WANTPALM 0x00000002
#endif
#ifndef HSHELL_WINDOWCREATED
#define HSHELL_WINDOWCREATED 1
#define HSHELL_WINDOWDESTROYED 2
#define HSHELL_WINDOWACTIVATED 4
#define HSHELL_REDRAW 6
#endif

typedef struct {
    WORD wFirst;
    WORD wSecond;
    int iKernAmount;
} MY_KERNINGPAIR;

typedef BOOL(WINAPI *PFN_RegisterTouchWindow)(HWND, ULONG);
typedef BOOL(WINAPI *PFN_UnregisterTouchWindow)(HWND);
typedef BOOL(WINAPI *PFN_RegisterShellHookWindow)(HWND);
typedef BOOL(WINAPI *PFN_DeregisterShellHookWindow)(HWND);
typedef DWORD(WINAPI *PFN_GetKerningPairsW)(HDC, DWORD, MY_KERNINGPAIR *);
typedef DWORD(WINAPI *PFN_GetKerningPairsA)(HDC, DWORD, MY_KERNINGPAIR *);
typedef BOOL(WINAPI *PFN_PlgBlt)(HDC, const POINT *, HDC, int, int, int, int, HBITMAP, int, int);

static int g_ncpaint_partial;
static int g_ncpaint_whole;
static int g_owned_wpchanging;
static int g_owned_wpchanged;
static int g_print_erase;
static int g_print_client;
static int g_child_print;
static UINT g_shell_msg;
static int g_shell_created;
static int g_shell_redraw;
static int g_shell_destroyed;
static HWND g_shell_target;

static LRESULT CALLBACK nc_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCPAINT) {
        if (wp == 1) {
            g_ncpaint_whole++;
        } else if (wp) {
            RECT box = {};
            if (GetRgnBox((HRGN)wp, &box) != ERROR && box.right > box.left && box.bottom > box.top)
                g_ncpaint_partial++;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (msg == WM_ERASEBKGND) {
        g_print_erase++;
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH br = CreateSolidBrush(RGB(0x10, 0x20, 0x30));
        FillRect((HDC)wp, &rc, br);
        DeleteObject(br);
        return 1;
    }
    if (msg == WM_PRINTCLIENT) {
        g_print_client++;
        RECT rc = {4, 4, 24, 24};
        HBRUSH br = CreateSolidBrush(RGB(0xCC, 0x22, 0x11));
        FillRect((HDC)wp, &rc, br);
        DeleteObject(br);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK child_print_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_PRINTCLIENT) {
        g_child_print++;
        RECT rc = {0, 0, 20, 20};
        HBRUSH br = CreateSolidBrush(RGB(0x11, 0xDD, 0x33));
        FillRect((HDC)wp, &rc, br);
        DeleteObject(br);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK owned_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_WINDOWPOSCHANGING)
        g_owned_wpchanging++;
    else if (msg == WM_WINDOWPOSCHANGED)
        g_owned_wpchanged++;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK shell_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (g_shell_msg && msg == g_shell_msg && (HWND)lp == g_shell_target) {
        if (wp == HSHELL_WINDOWCREATED)
            g_shell_created++;
        else if (wp == HSHELL_REDRAW)
            g_shell_redraw++;
        else if (wp == HSHELL_WINDOWDESTROYED)
            g_shell_destroyed++;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI block_thread(LPVOID param)
{
    (void)param;
    return BlockInput(TRUE) ? 1 : 0;
}

static void test_40c47ac2_gdi_bitmap_palette(void)
{
    HDC dc = CreateCompatibleDC(NULL);
    check(dc != NULL, "40c47ac2: CreateCompatibleDC");

    HBITMAP bm32 = CreateBitmap(4, 4, 2, 16, NULL);
    check(bm32 != NULL, "40c47ac2: CreateBitmap planes*bpp=32 succeeds");
    HBITMAP bm_over = CreateBitmap(4, 4, 2, 24, NULL);
    check(bm_over == NULL && GetLastError() == ERROR_INVALID_PARAMETER,
          "40c47ac2: CreateBitmap planes*bpp>32 fails ERROR_INVALID_PARAMETER");
    HBITMAP bm0 = CreateBitmap(4, 4, 1, 0, NULL);
    check(bm0 != NULL, "40c47ac2: CreateBitmap bpp=0 creates 1bpp");
    HBITMAP bm8 = CreateBitmap(4, 4, 1, 8, NULL);
    check(bm8 != NULL, "40c47ac2: CreateBitmap 8bpp creates");
    check(SelectObject(dc, bm8) == NULL, "40c47ac2: SelectObject rejects non-section 8bpp bitmap");
    HGDIOBJ old = SelectObject(dc, bm0);
    check(old != NULL, "40c47ac2: SelectObject accepts 1bpp bitmap");

    /* Monochrome GetDIBColorTable reads black/white, SetDIBColorTable fails ERROR_INVALID_HANDLE. */
    RGBQUAD mono[2] = {};
    UINT got = GetDIBColorTable(dc, 0, 2, mono);
    check(got == 2 && mono[0].rgbRed == 0 && mono[1].rgbRed == 0xFF && mono[1].rgbBlue == 0xFF,
          "40c47ac2: monochrome GetDIBColorTable returns black & white");
    SetLastError(0);
    check(SetDIBColorTable(dc, 0, 2, mono) == 0 && GetLastError() == ERROR_INVALID_HANDLE,
          "40c47ac2: monochrome SetDIBColorTable sets ERROR_INVALID_HANDLE");
    SelectObject(dc, old);

    /* 8bpp DIB section with biClrUsed=2 has full 256-entry table with black tail and rgbReserved cleared. */
    struct {
        BITMAPINFOHEADER h;
        RGBQUAD c[2];
    } bi = {};
    bi.h.biSize = sizeof(BITMAPINFOHEADER);
    bi.h.biWidth = 4;
    bi.h.biHeight = -4;
    bi.h.biPlanes = 1;
    bi.h.biBitCount = 8;
    bi.h.biCompression = BI_RGB;
    bi.h.biClrUsed = 2;
    bi.c[0] = (RGBQUAD){0x11, 0x22, 0x33, 0xAA};
    bi.c[1] = (RGBQUAD){0x44, 0x55, 0x66, 0xBB};
    void *bits = NULL;
    HBITMAP dib8 = CreateDIBSection(dc, (BITMAPINFO *)&bi, DIB_RGB_COLORS, &bits, NULL, 0);
    check(dib8 != NULL, "40c47ac2: CreateDIBSection 8bpp");
    old = SelectObject(dc, dib8);
    RGBQUAD out[256] = {};
    got = GetDIBColorTable(dc, 0, 256, out);
    check(got == 256 && out[0].rgbRed == 0x33 && out[0].rgbReserved == 0 && out[10].rgbRed == 0,
          "40c47ac2: 8bpp DIB section table is full 256 with rgbReserved=0");
    RGBQUAD setq = {0x77, 0x88, 0x99, 0xFF};
    check(SetDIBColorTable(dc, 5, 1, &setq) == 1, "40c47ac2: SetDIBColorTable 8bpp");
    RGBQUAD chk = {1, 1, 1, 1};
    check(GetDIBColorTable(dc, 5, 1, &chk) == 1 && chk.rgbRed == 0x99 && chk.rgbReserved == 0,
          "40c47ac2: SetDIBColorTable clears rgbReserved");
    SelectObject(dc, old);

    /* 32bpp DIB section has no color table -> ERROR_INVALID_HANDLE. */
    BITMAPINFO bi32 = {};
    bi32.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi32.bmiHeader.biWidth = 4;
    bi32.bmiHeader.biHeight = -4;
    bi32.bmiHeader.biPlanes = 1;
    bi32.bmiHeader.biBitCount = 32;
    HBITMAP dib32 = CreateDIBSection(dc, &bi32, DIB_RGB_COLORS, &bits, NULL, 0);
    old = SelectObject(dc, dib32);
    SetLastError(0);
    check(GetDIBColorTable(dc, 0, 2, mono) == 0 && GetLastError() == ERROR_INVALID_HANDLE,
          "40c47ac2: 32bpp GetDIBColorTable sets ERROR_INVALID_HANDLE");
    SelectObject(dc, old);

    /* Palette semantics: AnimatePalette returns FALSE when no PC_RESERVED changed, TRUE when changed. */
    struct {
        WORD ver, cnt;
        PALETTEENTRY e[2];
    } lp = {0x300, 2, {{1, 2, 3, 0}, {4, 5, 6, PC_RESERVED}}};
    HPALETTE pal = CreatePalette((LOGPALETTE *)&lp);
    check(pal != NULL, "40c47ac2: CreatePalette");
    PALETTEENTRY pe = {9, 8, 7, 0};
    check(AnimatePalette(pal, 0, 1, &pe) == FALSE, "40c47ac2: AnimatePalette non-reserved returns FALSE");
    check(AnimatePalette(pal, 1, 1, &pe) == TRUE, "40c47ac2: AnimatePalette PC_RESERVED returns TRUE");
    SetLastError(1234);
    check(SetPaletteEntries((HPALETTE)(ULONG_PTR)0x12345, 0, 1, &pe) == 0 && GetLastError() == 1234,
          "40c47ac2: SetPaletteEntries invalid handle preserves last error");
    SetLastError(1234);
    check(GetPaletteEntries((HPALETTE)(ULONG_PTR)0x12345, 0, 1, &pe) == 0 && GetLastError() == ERROR_INVALID_HANDLE,
          "40c47ac2: GetPaletteEntries invalid handle sets ERROR_INVALID_HANDLE");

    DeleteObject(pal);
    DeleteObject(dib32);
    DeleteObject(dib8);
    DeleteObject(bm8);
    DeleteObject(bm0);
    DeleteObject(bm32);
    DeleteDC(dc);
}

static void test_9ffbfd0f_plgblt(void)
{
    HDC sdc = CreateCompatibleDC(NULL);
    HDC ddc = CreateCompatibleDC(NULL);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = 16;
    bi.bmiHeader.biHeight = -16;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    ULONG *sbits = NULL, *dbits = NULL;
    HBITMAP sbm = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, (void **)&sbits, NULL, 0);
    HBITMAP dbm = CreateDIBSection(ddc, &bi, DIB_RGB_COLORS, (void **)&dbits, NULL, 0);
    HGDIOBJ os = SelectObject(sdc, sbm);
    HGDIOBJ od = SelectObject(ddc, dbm);
    for (int i = 0; i < 16 * 16; i++) {
        sbits[i] = 0x00FF2010; /* R=0xFF, G=0x20, B=0x10 */
        dbits[i] = 0x00000000;
    }
    PFN_PlgBlt pPlgBlt = (PFN_PlgBlt)GetProcAddress(GetModuleHandleW(L"gdi32.dll"), "PlgBlt");
    check(pPlgBlt != NULL, "9ffbfd0f: PlgBlt export present");
    if (!pPlgBlt)
        return;
    /* 90-degree clockwise rotation of 8x8 block into [4..12) x [4..12). */
    POINT pts[3] = {{12, 4}, {12, 12}, {4, 4}};
    BOOL ok = pPlgBlt(ddc, pts, sdc, 0, 0, 8, 8, NULL, 0, 0);
    check(ok != FALSE, "9ffbfd0f: PlgBlt succeeds");
    check((dbits[6 * 16 + 6] & 0xFFFFFF) == 0x00FF2010, "9ffbfd0f: PlgBlt writes inside parallelogram");
    check((dbits[1 * 16 + 1] & 0xFFFFFF) == 0x00000000, "9ffbfd0f: PlgBlt leaves outside untouched");

    /* Degenerate parallelogram returns FALSE. */
    POINT deg[3] = {{2, 2}, {6, 2}, {8, 2}};
    check(pPlgBlt(ddc, deg, sdc, 0, 0, 4, 4, NULL, 0, 0) == FALSE, "9ffbfd0f: PlgBlt degenerate returns FALSE");

    SelectObject(sdc, os);
    SelectObject(ddc, od);
    DeleteObject(sbm);
    DeleteObject(dbm);
    DeleteDC(sdc);
    DeleteDC(ddc);
}

static void test_39c5626b_kerning(void)
{
    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    PFN_GetKerningPairsW pGetW = (PFN_GetKerningPairsW)GetProcAddress(gdi, "GetKerningPairsW");
    PFN_GetKerningPairsA pGetA = (PFN_GetKerningPairsA)GetProcAddress(gdi, "GetKerningPairsA");
    check(pGetW && pGetA, "39c5626b: GetKerningPairs exports present");
    if (!pGetW || !pGetA)
        return;

    HDC dc = CreateCompatibleDC(NULL);
    HFONT f = CreateFontW(-24, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, L"Arial");
    HGDIOBJ old = SelectObject(dc, f);
    DWORD total = pGetW(dc, 0, NULL);
    check(total > 0, "39c5626b: GetKerningPairsW count > 0 for Arial");
    if (total > 0) {
        MY_KERNINGPAIR small_buf[4] = {};
        DWORD got = pGetW(dc, 4, small_buf);
        check(got == (total < 4 ? total : 4), "39c5626b: GetKerningPairsW partial buffer returns min(count,total)");
        int bad_char = 0;
        for (DWORD i = 0; i < got; i++) {
            if (small_buf[i].wFirst == 0xA0 || small_buf[i].wFirst == 0xAD ||
                small_buf[i].wSecond == 0xA0 || small_buf[i].wSecond == 0xAD)
                bad_char = 1;
        }
        check(!bad_char, "39c5626b: GetKerningPairsW never names glyphs as 0xA0 or 0xAD");
        DWORD acnt = pGetA(dc, 0, NULL);
        check(acnt > 0, "39c5626b: GetKerningPairsA count > 0");
    }
    SelectObject(dc, old);
    DeleteObject(f);
    DeleteDC(dc);
}

static void test_10a61208_touch_owned_dpi(void)
{
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    PFN_RegisterTouchWindow pRegTouch = (PFN_RegisterTouchWindow)GetProcAddress(u32, "RegisterTouchWindow");
    PFN_UnregisterTouchWindow pUnregTouch = (PFN_UnregisterTouchWindow)GetProcAddress(u32, "UnregisterTouchWindow");
    check(pRegTouch && pUnregTouch, "10a61208: touch exports present");

    WNDCLASSW wc = {};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"B9W2Touch";
    RegisterClassW(&wc);

    HWND owner = CreateWindowExW(0, L"B9W2Touch", L"Owner", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                 40, 40, 200, 150, NULL, NULL, wc.hInstance, NULL);
    HWND popup = CreateWindowExW(0, L"B9W2Touch", L"Popup", WS_POPUP | WS_VISIBLE,
                                 60, 60, 100, 80, owner, NULL, wc.hInstance, NULL);
    check(owner && popup, "10a61208: owner and popup created");

    /* Touch capability + IsTouchWindow flags behavior. */
    ULONG flags = 0xDEADBEEF;
    check(IsTouchWindow(owner, &flags) == FALSE && flags == 0xDEADBEEF,
          "10a61208: IsTouchWindow unregistered leaves flags untouched");
    SetLastError(0);
    check(IsTouchWindow((HWND)(ULONG_PTR)0xDEAD, &flags) == FALSE && GetLastError() == ERROR_INVALID_WINDOW_HANDLE,
          "10a61208: IsTouchWindow invalid hwnd sets ERROR_INVALID_WINDOW_HANDLE");
    SetLastError(0);
    check(pRegTouch(owner, 0x8000) == FALSE && GetLastError() == ERROR_INVALID_FLAGS,
          "10a61208: RegisterTouchWindow bad flags sets ERROR_INVALID_FLAGS");
    check(pRegTouch(owner, TWF_FINETOUCH) == TRUE, "10a61208: RegisterTouchWindow succeeds");
    check(IsTouchWindow(owner, &flags) == TRUE && flags == TWF_FINETOUCH,
          "10a61208: IsTouchWindow returns registered flags");
    check(pUnregTouch(owner) == TRUE && IsTouchWindow(owner, NULL) == FALSE,
          "10a61208: UnregisterTouchWindow clears touch");

    /* ShowOwnedPopups. */
    check(IsWindowVisible(popup) != FALSE, "10a61208: popup initially visible");
    check(ShowOwnedPopups(owner, FALSE) != FALSE && IsWindowVisible(popup) == FALSE,
          "10a61208: ShowOwnedPopups(FALSE) hides popup");
    check(ShowOwnedPopups(owner, TRUE) != FALSE && IsWindowVisible(popup) != FALSE,
          "10a61208: ShowOwnedPopups(TRUE) restores popup");
    SetLastError(0);
    check(ShowOwnedPopups((HWND)(ULONG_PTR)0xDEAD, TRUE) == FALSE && GetLastError() == ERROR_INVALID_WINDOW_HANDLE,
          "10a61208: ShowOwnedPopups invalid hwnd sets ERROR_INVALID_WINDOW_HANDLE");

    /* PerMonitorDPI point conversion. */
    RECT wr = {};
    GetWindowRect(owner, &wr);
    POINT inside = {wr.left + 10, wr.top + 10};
    check(LogicalToPhysicalPointForPerMonitorDPI(owner, &inside) != FALSE,
          "10a61208: LogicalToPhysicalPointForPerMonitorDPI inside succeeds");
    check(PhysicalToLogicalPointForPerMonitorDPI(owner, &inside) != FALSE,
          "10a61208: PhysicalToLogicalPointForPerMonitorDPI inside succeeds");
    POINT outside = {wr.right + 500, wr.bottom + 500};
    check(LogicalToPhysicalPointForPerMonitorDPI(owner, &outside) == FALSE,
          "10a61208: LogicalToPhysicalPointForPerMonitorDPI outside returns FALSE");

    DestroyWindow(popup);
    DestroyWindow(owner);
}

static void test_bbfb0f76_blockinput(void)
{
    SetLastError(0);
    BOOL ok = BlockInput(TRUE);
    if (!ok && GetLastError() == ERROR_ACCESS_DENIED) {
        check(TRUE, "bbfb0f76: medium integrity BlockInput(TRUE) refused ERROR_ACCESS_DENIED");
        return;
    }
    check(ok == TRUE, "bbfb0f76: high integrity BlockInput(TRUE) succeeds");
    check(BlockInput(TRUE) == FALSE, "bbfb0f76: second BlockInput(TRUE) returns FALSE");
    check(BlockInput(FALSE) == TRUE, "bbfb0f76: BlockInput(FALSE) releases");
    check(BlockInput(FALSE) == FALSE, "bbfb0f76: second BlockInput(FALSE) returns FALSE");

    HANDLE th = CreateThread(NULL, 0, block_thread, NULL, 0, NULL);
    check(th != NULL, "bbfb0f76: CreateThread");
    WaitForSingleObject(th, 5000);
    DWORD code = 0;
    GetExitCodeThread(th, &code);
    CloseHandle(th);
    check(code == 1, "bbfb0f76: worker thread blocked input");
    check(BlockInput(TRUE) == TRUE, "bbfb0f76: input unblocked after worker thread exited");
    BlockInput(FALSE);
}

static void test_6b9bc38a_19f96388_e91d5a05_4e4291bb(void)
{
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    PFN_RegisterShellHookWindow pRegShell = (PFN_RegisterShellHookWindow)GetProcAddress(u32, "RegisterShellHookWindow");
    PFN_DeregisterShellHookWindow pDeregShell = (PFN_DeregisterShellHookWindow)GetProcAddress(u32, "DeregisterShellHookWindow");
    check(pRegShell && pDeregShell, "e91d5a05: shell hook exports present");

    WNDCLASSW wc1 = {}, wc2 = {}, wc3 = {}, wc4 = {};
    wc1.lpfnWndProc = nc_proc;
    wc1.hInstance = GetModuleHandleW(NULL);
    wc1.lpszClassName = L"B9W2Nc";
    wc2.lpfnWndProc = owned_proc;
    wc2.hInstance = wc1.hInstance;
    wc2.lpszClassName = L"B9W2Owned";
    wc3.lpfnWndProc = shell_proc;
    wc3.hInstance = wc1.hInstance;
    wc3.lpszClassName = L"B9W2Shell";
    wc4.lpfnWndProc = child_print_proc;
    wc4.hInstance = wc1.hInstance;
    wc4.lpszClassName = L"B9W2ChildPrint";
    RegisterClassW(&wc1);
    RegisterClassW(&wc2);
    RegisterClassW(&wc3);
    RegisterClassW(&wc4);

    /* Shell hook window registration. */
    g_shell_msg = RegisterWindowMessageW(L"SHELLHOOK");
    HWND hook_w = CreateWindowExW(WS_EX_TOOLWINDOW, L"B9W2Shell", L"Hook", WS_POPUP,
                                  0, 0, 20, 20, NULL, NULL, wc1.hInstance, NULL);
    check(pRegShell(hook_w) == TRUE, "e91d5a05: RegisterShellHookWindow succeeds");
    check(pRegShell(hook_w) == FALSE, "e91d5a05: duplicate RegisterShellHookWindow returns FALSE");

    HWND w = CreateWindowExW(0, L"B9W2Nc", L"Main", WS_OVERLAPPEDWINDOW,
                             50, 50, 220, 160, NULL, NULL, wc1.hInstance, NULL);
    g_shell_target = w;
    ShowWindow(w, SW_SHOW);
    UpdateWindow(w);
    SetWindowTextW(w, L"MainRenamed");
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    check(g_shell_created >= 1, "e91d5a05: SHELLHOOK HSHELL_WINDOWCREATED received");
    check(g_shell_redraw >= 1, "e91d5a05: SHELLHOOK HSHELL_REDRAW received on rename");

    /* 6b9bc38a: partial WM_NCPAINT region vs whole. */
    g_ncpaint_partial = 0;
    g_ncpaint_whole = 0;
    RECT sub = {10, 10, 40, 40};
    RedrawWindow(w, &sub, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_UPDATENOW);
    check(g_ncpaint_partial >= 1, "6b9bc38a: partial RDW_FRAME delivers HRGN to WM_NCPAINT");
    RedrawWindow(w, NULL, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_UPDATENOW);
    check(g_ncpaint_whole >= 1, "6b9bc38a: full RDW_FRAME delivers HRGN=1 to WM_NCPAINT");

    /* e91d5a05: ExcludeUpdateRgn. */
    RECT inv = {0, 0, 50, 50};
    InvalidateRect(w, &inv, FALSE);
    HDC wdc = GetDC(w);
    int kind = ExcludeUpdateRgn(wdc, w);
    check(kind != ERROR && kind != NULLREGION, "e91d5a05: ExcludeUpdateRgn returns non-error clip kind");
    ReleaseDC(w, wdc);
    ValidateRect(w, NULL);

    /* 4e4291bb: WM_PRINT frame + client + child. */
    HWND child = CreateWindowExW(0, L"B9W2ChildPrint", L"C", WS_CHILD | WS_VISIBLE,
                                 30, 30, 30, 30, w, NULL, wc1.hInstance, NULL);
    g_print_erase = g_print_client = g_child_print = 0;
    HDC mdc = CreateCompatibleDC(NULL);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = 220;
    bi.bmiHeader.biHeight = -160;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    ULONG *pbits = NULL;
    HBITMAP pbm = CreateDIBSection(mdc, &bi, DIB_RGB_COLORS, (void **)&pbits, NULL, 0);
    HGDIOBJ oldbm = SelectObject(mdc, pbm);
    for (int i = 0; i < 220 * 160; i++)
        pbits[i] = 0;
    LRESULT pr = SendMessageW(w, WM_PRINT, (WPARAM)mdc, PRF_NONCLIENT | PRF_CLIENT | PRF_ERASEBKGND | PRF_CHILDREN);
    check(pr == 1 && g_print_erase >= 1 && g_print_client >= 1 && g_child_print >= 1,
          "4e4291bb: DefWindowProc WM_PRINT dispatches erase, printclient, children");
    int nz = 0;
    for (int i = 0; i < 220 * 160; i++)
        if (pbits[i] & 0xFFFFFF)
            nz++;
    check(nz > 500, "4e4291bb: WM_PRINT rendered non-blank pixels");
    SelectObject(mdc, oldbm);
    DeleteObject(pbm);
    DeleteDC(mdc);
    DestroyWindow(child);

    /* 19f96388: owned window z-order notifications + SetWindowPos vs ShowWindow focus on hide. */
    HWND other = CreateWindowExW(0, L"B9W2Owned", L"Other", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                 80, 80, 150, 120, NULL, NULL, wc1.hInstance, NULL);
    HWND owned = CreateWindowExW(0, L"B9W2Owned", L"Owned", WS_POPUP | WS_VISIBLE,
                                 100, 100, 100, 80, w, NULL, wc1.hInstance, NULL);
    SetWindowPos(other, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    g_owned_wpchanging = g_owned_wpchanged = 0;
    SetWindowPos(w, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    check(g_owned_wpchanging >= 1 && g_owned_wpchanged >= 1,
          "19f96388: owned window receives WM_WINDOWPOSCHANGING/CHANGED when owner moves in z-order");

    DestroyWindow(owned);
    DestroyWindow(other);
    SetFocus(w);
    check(GetFocus() == w, "19f96388: SetFocus(w)");
    SetWindowPos(w, NULL, 0, 0, 0, 0, SWP_HIDEWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    check(GetFocus() == w, "19f96388: SetWindowPos SWP_HIDEWINDOW leaves focus on top-level window");
    ShowWindow(w, SW_SHOW);
    SetFocus(w);
    ShowWindow(w, SW_HIDE);
    check(GetFocus() == NULL, "19f96388: ShowWindow SW_HIDE clears focus on top-level window");

    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    check(g_shell_destroyed >= 1, "e91d5a05: SHELLHOOK HSHELL_WINDOWDESTROYED received on hide");
    check(pDeregShell(hook_w) == TRUE, "e91d5a05: DeregisterShellHookWindow succeeds");

    DestroyWindow(w);
    DestroyWindow(hook_w);
}

void mainCRTStartup(void)
{
    test_40c47ac2_gdi_bitmap_palette();
    test_9ffbfd0f_plgblt();
    test_39c5626b_kerning();
    test_10a61208_touch_owned_dpi();
    test_bbfb0f76_blockinput();
    test_6b9bc38a_19f96388_e91d5a05_4e4291bb();
    if (g_failures == 0)
        log_line("BATCH9 WAVE2 ", "REGRESSION PASS");
    else
        log_line("BATCH9 WAVE2 ", "REGRESSION FAIL");
    ExitProcess(g_failures ? 1 : 0);
}
