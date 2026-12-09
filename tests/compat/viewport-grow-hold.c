/*
 * Batch 2 (SYS-54 / CAD-18 / BI) viewport layer regressions:
 * 1. CAD-18: A child D3D11 swapchain growing from 4x4 to 200x140 inside a WS_CLIPCHILDREN
 *    parent that never repaints must expire hold_area within ~50ms and re-present on the host.
 * 2. Child GDI control inside a GPU viewport must be cut out of the layer hole (stay red).
 * 3. BI: Static swapchain window hidden (SW_HIDE) and re-shown (SW_SHOW) without calling
 *    IDXGISwapChain::Present must automatically re-present the retained frame on the host.
 */
#include <mime/ntuser.h>
#include <mime/win32/d3d11.h>
#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>

int _fltused;
static unsigned failures;

#define STATUS_TIMEOUT_NT ((LONG)0x00000102)
#define STATUS_BUFFER_TOO_SMALL_NT ((LONG)0xC0000023)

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

static LRESULT CALLBACK solid_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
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

static LRESULT CALLBACK vp_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_ERASEBKGND)
        return 1;
    if (msg == WM_PAINT) {
        ValidateRect(hwnd, 0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void pump_messages(void)
{
    MSG msg;
    while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static COLORREF screen_px(HWND hwnd, int x, int y)
{
    POINT pt = {x, y};
    ClientToScreen(hwnd, &pt);
    HDC sdc = GetDC(0);
    COLORREF c = GetPixel(sdc, pt.x, pt.y);
    ReleaseDC(0, sdc);
    return c;
}

static void latch_capture_serials(ULONG handle, MIME_CAPTURE_FRAME *frame, PUCHAR buf, ULONG bytes)
{
    /*
     * First call sets Delivered=TRUE and GuestSerial=ScreenSerial (leaving HostSerial=0);
     * second call with unchanged GuestSerial queries ScreenHostSerial() and latches HostSerial.
     */
    NtUserMimeCapture(MIME_CAPOP_FRAME, handle, (PUCHAR)frame, buf, bytes);
    NtUserMimeCapture(MIME_CAPOP_FRAME, handle, (PUCHAR)frame, buf, bytes);
}

static HRESULT present_green(ID3D11Device *dev, ID3D11DeviceContext *ctx, IDXGISwapChain *sc, UINT w, UINT h)
{
    HRESULT hr = sc->lpVtbl->ResizeBuffers(sc, 0, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
    if (FAILED(hr))
        return hr;
    ID3D11Texture2D *back = 0;
    hr = sc->lpVtbl->GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&back);
    if (FAILED(hr))
        return hr;
    ID3D11RenderTargetView *rtv = 0;
    hr = dev->lpVtbl->CreateRenderTargetView(dev, (ID3D11Resource *)back, 0, &rtv);
    back->lpVtbl->Release(back);
    if (FAILED(hr))
        return hr;
    const FLOAT green[4] = {0.0f, 1.0f, 0.0f, 1.0f};
    ctx->lpVtbl->ClearRenderTargetView(ctx, rtv, green);
    rtv->lpVtbl->Release(rtv);
    return sc->lpVtbl->Present(sc, 0, 0);
}

static DWORD WINAPI watchdog(void *unused)
{
    Sleep(15000);
    report(FALSE, "watchdog timeout");
    ExitProcess(1);
    return 0;
}

void mainCRTStartup(void)
{
    CreateThread(0, 0, watchdog, 0, 0, 0);
    SetProcessDPIAware();

    HINSTANCE inst = GetModuleHandleW(0);
    WNDCLASSW wc_solid = {.lpfnWndProc = solid_proc, .hInstance = inst, .lpszClassName = L"MimeHoldParent"};
    WNDCLASSW wc_vp = {.lpfnWndProc = vp_proc, .hInstance = inst, .lpszClassName = L"MimeHoldViewport"};
    RegisterClassW(&wc_solid);
    RegisterClassW(&wc_vp);

    const COLORREF c_blue = RGB(0x10, 0x30, 0xd0);
    const COLORREF c_red = RGB(0xe0, 0x20, 0x20);
    const COLORREF c_green = RGB(0x00, 0xff, 0x00);

    HWND top = CreateWindowExW(WS_EX_TOPMOST, wc_solid.lpszClassName, L"HoldTop",
                               WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
                               50, 50, 240, 180, 0, 0, inst, (void *)(ULONG_PTR)c_blue);
    HWND vp = CreateWindowExW(0, wc_vp.lpszClassName, L"",
                              WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                              0, 0, 4, 4, top, 0, inst, 0);
    UpdateWindow(top);
    for (int i = 0; i < 6; i++) {
        pump_messages();
        Sleep(15);
    }

    DXGI_SWAP_CHAIN_DESC scd = {
        .BufferDesc = {4, 4, {60, 1}, DXGI_FORMAT_B8G8R8A8_UNORM, 0, 0},
        .SampleDesc = {1, 0},
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
        .BufferCount = 2,
        .OutputWindow = vp,
        .Windowed = TRUE,
        .SwapEffect = DXGI_SWAP_EFFECT_DISCARD,
    };
    IDXGISwapChain *sc = 0;
    ID3D11Device *dev = 0;
    ID3D11DeviceContext *ctx = 0;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(0, D3D_DRIVER_TYPE_HARDWARE, 0, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                               0, 0, D3D11_SDK_VERSION, &scd, &sc, &dev, 0, &ctx);
    report(SUCCEEDED(hr) && sc && dev && ctx, "D3D11CreateDeviceAndSwapChain 4x4 (hr=0x%08x)", (unsigned)hr);
    if (FAILED(hr) || !sc)
        ExitProcess(1);

    present_green(dev, ctx, sc, 4, 4);
    BOOL init_ok = FALSE;
    for (int i = 0; i < 60; i++) {
        pump_messages();
        if (screen_px(vp, 1, 1) == c_green) {
            init_ok = TRUE;
            break;
        }
        Sleep(20);
    }
    report(init_ok, "initial 4x4 swapchain frame presented");

    /*
     * Case 1 (CAD-18): Grow vp from 4x4 to 200x140 and Present ONCE immediately (< 10ms)
     * without invalidating or repainting the WS_CLIPCHILDREN parent (zero GDI draws).
     */
    SetWindowPos(vp, 0, 0, 0, 200, 140, SWP_NOZORDER | SWP_NOACTIVATE);
    hr = present_green(dev, ctx, sc, 200, 140);
    report(SUCCEEDED(hr), "ResizeBuffers + single Present at 200x140");

    /* Wait 20ms so present_one finishes while hold_area (50ms) still holds the old 4x4 Visible rect. */
    Sleep(20);
    pump_messages();

    ULONG cap_bytes = 240 * 180 * 4;
    PUCHAR cap_buf = VirtualAlloc(0, cap_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    MIME_CAPTURE_OPEN open1 = {.Monitor = (ULONG)(ULONG_PTR)top,
                               .Flags = MIME_CAPTURE_WINDOW_TARGET | MIME_CAPTURE_TARGET_CLIENT};
    LONG st = NtUserMimeCapture(MIME_CAPOP_OPEN, 0, (PUCHAR)&open1, 0, 0);
    MIME_CAPTURE_FRAME frame = {0};
    if (st == 0)
        latch_capture_serials(open1.Handle, &frame, cap_buf, cap_bytes);

    BOOL host_reshown_after_hold = FALSE;
    for (int i = 0; i < 20; i++) {
        MsgWaitForMultipleObjects(0, 0, FALSE, 20, QS_ALLINPUT);
        pump_messages();
        LONG probe = NtUserMimeCapture(MIME_CAPOP_FRAME, open1.Handle, (PUCHAR)&frame, 0, 0);
        if (probe == STATUS_BUFFER_TOO_SMALL_NT) {
            host_reshown_after_hold = TRUE;
            break;
        }
    }
    if (open1.Handle)
        NtUserMimeCapture(MIME_CAPOP_CLOSE, open1.Handle, 0, 0, 0);
    report(host_reshown_after_hold, "CAD-18 hold_area expires after 50ms and triggers host reshow without parent paint");

    /*
     * Case 1b: Add a red GDI child control inside vp at (20, 20, 70, 50) and Present green again;
     * layer_area(..., TRUE) must cut the child GDI control out of the GPU viewport hole.
     */
    HWND btn = CreateWindowExW(0, wc_solid.lpszClassName, L"Btn",
                               WS_CHILD | WS_VISIBLE,
                               20, 20, 50, 30, vp, 0, inst, (void *)(ULONG_PTR)c_red);
    UpdateWindow(btn);
    sc->lpVtbl->Present(sc, 0, 0);
    for (int i = 0; i < 4; i++) {
        pump_messages();
        Sleep(15);
    }
    COLORREF px_vp = screen_px(vp, 120, 90);
    COLORREF px_btn = screen_px(vp, 35, 35);
    report(px_vp == c_green && px_btn == c_red,
           "expanded viewport is green and child GDI control stays red (vp=%06x btn=%06x)",
           (unsigned)px_vp, (unsigned)px_btn);

    /*
     * Case 2 (BI): Hide top-level window and re-show it without calling IDXGISwapChain::Present.
     * The host presenter must automatically re-present its retained image (incrementing HostSerial).
     */
    MIME_CAPTURE_OPEN open2 = {.Monitor = (ULONG)(ULONG_PTR)top,
                               .Flags = MIME_CAPTURE_WINDOW_TARGET | MIME_CAPTURE_TARGET_CLIENT};
    st = NtUserMimeCapture(MIME_CAPOP_OPEN, 0, (PUCHAR)&open2, 0, 0);
    if (st == 0)
        latch_capture_serials(open2.Handle, &frame, cap_buf, cap_bytes);

    ShowWindow(top, SW_HIDE);
    for (int i = 0; i < 3; i++) {
        pump_messages();
        Sleep(15);
    }
    ShowWindow(top, SW_SHOW);

    BOOL bi_reshown = FALSE;
    for (int i = 0; i < 25; i++) {
        pump_messages();
        Sleep(20);
        /* Drain GuestSerial when pixels match (returns STATUS_TIMEOUT while keeping pre-hide HostSerial),
         * then zero-size probe checks ScreenHostSerial() != pre-hide HostSerial. */
        NtUserMimeCapture(MIME_CAPOP_FRAME, open2.Handle, (PUCHAR)&frame, cap_buf, cap_bytes);
        LONG probe = NtUserMimeCapture(MIME_CAPOP_FRAME, open2.Handle, (PUCHAR)&frame, 0, 0);
        if (probe == STATUS_BUFFER_TOO_SMALL_NT) {
            bi_reshown = TRUE;
            break;
        }
    }
    if (open2.Handle)
        NtUserMimeCapture(MIME_CAPOP_CLOSE, open2.Handle, 0, 0, 0);

    COLORREF px_after_show = screen_px(vp, 120, 90);
    report(bi_reshown && px_after_show == c_green,
           "BI static swapchain SW_HIDE -> SW_SHOW re-presents retained frame on host (px=%06x)",
           (unsigned)px_after_show);

    /*
     * Case 3: Shrink vp from 200x140 to 100x80 with SWP_NOREDRAW (no parent GDI paint).
     * hold_area must expire shrank within ~50ms and vkwsi mime_vk_layer must trigger host reshow.
     */
    DestroyWindow(btn);
    UpdateWindow(top);
    for (int i = 0; i < 3; i++) {
        pump_messages();
        Sleep(15);
    }
    MIME_CAPTURE_OPEN open3 = {.Monitor = (ULONG)(ULONG_PTR)top,
                               .Flags = MIME_CAPTURE_WINDOW_TARGET | MIME_CAPTURE_TARGET_CLIENT};
    st = NtUserMimeCapture(MIME_CAPOP_OPEN, 0, (PUCHAR)&open3, 0, 0);
    if (st == 0)
        latch_capture_serials(open3.Handle, &frame, cap_buf, cap_bytes);

    SetWindowPos(vp, 0, 0, 0, 100, 80, SWP_NOREDRAW | SWP_NOZORDER | SWP_NOACTIVATE);

    BOOL shrink_reshown = FALSE;
    for (int i = 0; i < 20; i++) {
        MsgWaitForMultipleObjects(0, 0, FALSE, 20, QS_ALLINPUT);
        pump_messages();
        NtUserMimeCapture(MIME_CAPOP_FRAME, open3.Handle, (PUCHAR)&frame, cap_buf, cap_bytes);
        LONG probe = NtUserMimeCapture(MIME_CAPOP_FRAME, open3.Handle, (PUCHAR)&frame, 0, 0);
        if (probe == STATUS_BUFFER_TOO_SMALL_NT) {
            shrink_reshown = TRUE;
            break;
        }
    }
    if (open3.Handle)
        NtUserMimeCapture(MIME_CAPOP_CLOSE, open3.Handle, 0, 0, 0);
    COLORREF px_uncovered = screen_px(top, 150, 90);
    COLORREF px_shrunk = screen_px(vp, 50, 40);
    report(shrink_reshown && px_uncovered == c_blue && px_shrunk == c_green,
           "shrunk vulkan child layer expires hold_area and triggers host reshow (px150=%06x px50=%06x)",
           (unsigned)px_uncovered, (unsigned)px_shrunk);

    if (cap_buf)
        VirtualFree(cap_buf, 0, MEM_RELEASE);
    sc->lpVtbl->Release(sc);
    ctx->lpVtbl->Release(ctx);
    dev->lpVtbl->Release(dev);
    DestroyWindow(top);

    DWORD written = 0;
    const char *tail = failures ? "REGRESSION FAIL\r\n" : "REGRESSION PASS\r\n";
    DWORD len = 0;
    while (tail[len])
        len++;
    WriteFile(GetStdHandle((DWORD)-11), tail, len, &written, 0);
    ExitProcess(!!failures);
}
