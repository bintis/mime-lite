/*
 * DirectComposition regressions for a window that shows one composition swap chain alone: the swap chain then
 * presents its own images on the window and dcomp.dll draws nothing. a tree that changes away from that is
 * composed again, and a tree that changes back shows the images again. each step reads the pixels the host shows.
 * 1. one visual with the swap chain, full client, identity: several Presents each show their frame.
 * 2. a second visual on top: both are composed, and new frames of the first still show under it.
 * 3. the second visual removed: the frames show again.
 * 4. an offset on the visual: the frame shows shifted; the offset removed: the frames show again.
 * 5. ResizeBuffers at the same size.
 * 6. a larger window: the old frame, then a frame of the old size unscaled at the top left, then ResizeBuffers to
 *    the new size. a smaller window: a frame of the larger size cut at the window, then ResizeBuffers.
 * the host buffers show the path: the swap chain's images are R8G8B8A8 (AB24), the composed output B8G8R8A8 (AR24).
 */
#include <mime/win32/d3d11.h>
#include <mime/win32/dcomp.h>
#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>

int _fltused;
static unsigned failures;

static ID3D11Device *g_dev;
static ID3D11DeviceContext1 *g_ctx;
static HWND g_hwnd;

static void report(BOOL ok, const char *fmt, ...)
{
    char buf[768];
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

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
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

static COLORREF screen_px(int x, int y)
{
    POINT pt = {x, y};
    ClientToScreen(g_hwnd, &pt);
    HDC sdc = GetDC(0);
    COLORREF c = GetPixel(sdc, pt.x, pt.y);
    ReleaseDC(0, sdc);
    return c;
}

static BOOL near_color(COLORREF a, COLORREF b)
{
    for (int shift = 0; shift < 24; shift += 8) {
        int d = (int)(a >> shift & 0xff) - (int)(b >> shift & 0xff);
        if (d > 2 || d < -2)
            return FALSE;
    }
    return TRUE;
}

typedef struct Probe {
    int x, y;
    COLORREF want;
    BOOL differ; /* the pixel must be anything but want. */
} Probe;

/* waits up to two seconds until every probe holds, then reports the pixels seen last. */
static void expect(const char *what, const Probe *probes, UINT count)
{
    COLORREF seen[8] = {0};
    BOOL ok = FALSE;
    for (int i = 0; i < 100 && !ok; i++) {
        pump_messages();
        ok = TRUE;
        for (UINT k = 0; k < count; k++) {
            seen[k] = screen_px(probes[k].x, probes[k].y);
            if (near_color(seen[k], probes[k].want) == probes[k].differ)
                ok = FALSE;
        }
        if (!ok)
            MsgWaitForMultipleObjects(0, 0, FALSE, 20, QS_ALLINPUT);
    }
    char detail[512];
    int n = 0;
    for (UINT k = 0; k < count && n < 440; k++)
        n += wsprintfA(detail + n, " (%d,%d)=%06x%s%06x", probes[k].x, probes[k].y, (unsigned)seen[k],
                       probes[k].differ ? "!=" : "/", (unsigned)probes[k].want);
    detail[n] = 0;
    report(ok, "%s%s", what, detail);
}

/* the pixels of a frame drawn by draw_frame at width x height, from the top left of the client area. */
static void expect_frame(const char *what, UINT width, UINT height, COLORREF body, COLORREF marker)
{
    Probe probes[] = {
        {(int)width / 4, (int)height / 4, marker},
        {(int)width * 3 / 4, (int)height / 4, body},
        {(int)width / 4, (int)height * 3 / 4, body},
        {(int)width * 3 / 4, (int)height * 3 / 4, body},
    };
    expect(what, probes, RTL_NUMBER_OF(probes));
}

static void to_float(COLORREF c, FLOAT out[4])
{
    out[0] = GetRValue(c) / 255.0f;
    out[1] = GetGValue(c) / 255.0f;
    out[2] = GetBValue(c) / 255.0f;
    out[3] = 1.0f;
}

/* a frame of the body color with the marker color in its top left quarter, presented. */
static HRESULT draw_frame(IDXGISwapChain1 *sc, UINT width, UINT height, COLORREF body, COLORREF marker)
{
    ID3D11Texture2D *back = 0;
    HRESULT hr = sc->lpVtbl->GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&back);
    if (FAILED(hr))
        return hr;
    ID3D11RenderTargetView *rtv = 0;
    hr = g_dev->lpVtbl->CreateRenderTargetView(g_dev, (ID3D11Resource *)back, 0, &rtv);
    back->lpVtbl->Release(back);
    if (FAILED(hr))
        return hr;
    FLOAT color[4];
    to_float(body, color);
    g_ctx->lpVtbl->ClearRenderTargetView(g_ctx, rtv, color);
    if (marker != body) {
        D3D11_RECT quarter = {0, 0, (LONG)width / 2, (LONG)height / 2};
        to_float(marker, color);
        g_ctx->lpVtbl->ClearView(g_ctx, (ID3D11View *)rtv, color, &quarter, 1);
    }
    rtv->lpVtbl->Release(rtv);
    return sc->lpVtbl->Present(sc, 1, 0);
}

static IDXGISwapChain1 *create_chain(IDXGIFactory2 *factory, UINT width, UINT height)
{
    DXGI_SWAP_CHAIN_DESC1 desc = {
        .Width = width,
        .Height = height,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .SampleDesc = {1, 0},
        .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
        .BufferCount = 2,
        .Scaling = DXGI_SCALING_STRETCH,
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,
        .AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED,
    };
    IDXGISwapChain1 *sc = 0;
    HRESULT hr = factory->lpVtbl->CreateSwapChainForComposition(factory, (IUnknown *)g_dev, &desc, 0, &sc);
    report(SUCCEEDED(hr) && sc, "CreateSwapChainForComposition %ux%u (hr=0x%08x)", width, height, (unsigned)hr);
    return SUCCEEDED(hr) ? sc : 0;
}

/* several frames of different colors, each presented and checked. */
static void present_frames(const char *what, IDXGISwapChain1 *sc, UINT width, UINT height, const COLORREF *bodies,
                           UINT count, COLORREF marker)
{
    char label[160];
    for (UINT i = 0; i < count; i++) {
        HRESULT hr = draw_frame(sc, width, height, bodies[i], marker);
        if (FAILED(hr))
            report(FALSE, "%s: Present %u (hr=0x%08x)", what, i + 1, (unsigned)hr);
        wsprintfA(label, "%s: frame %u of %u shows", what, i + 1, count);
        expect_frame(label, width, height, bodies[i], marker);
    }
}

static HRESULT resize_window(UINT width, UINT height)
{
    BOOL ok = SetWindowPos(g_hwnd, 0, 0, 0, (int)width, (int)height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    pump_messages();
    RECT client = {0};
    GetClientRect(g_hwnd, &client);
    BOOL sized = client.right == (LONG)width && client.bottom == (LONG)height;
    report(ok && sized, "window client is %ux%u (got %dx%d)", width, height, (int)client.right, (int)client.bottom);
    return ok && sized ? S_OK : E_FAIL;
}

static DWORD WINAPI watchdog(void *unused)
{
    Sleep(90000);
    report(FALSE, "watchdog timeout");
    ExitProcess(1);
    return 0;
}

static void finish(void)
{
    DWORD written = 0;
    const char *tail = failures ? "REGRESSION FAIL\r\n" : "REGRESSION PASS\r\n";
    DWORD len = 0;
    while (tail[len])
        len++;
    WriteFile(GetStdHandle((DWORD)-11), tail, len, &written, 0);
    ExitProcess(!!failures);
}

void mainCRTStartup(void)
{
    CreateThread(0, 0, watchdog, 0, 0, 0);
    SetProcessDPIAware();

    const UINT w0 = 320, h0 = 240, w1 = 400, h1 = 300;
    const COLORREF marker = RGB(0xf0, 0xd0, 0x20);
    const COLORREF child_color = RGB(0x20, 0xe0, 0xe0);

    HINSTANCE inst = GetModuleHandleW(0);
    WNDCLASSW wc = {.lpfnWndProc = window_proc, .hInstance = inst, .lpszClassName = L"MimeDcompDirectFlip"};
    RegisterClassW(&wc);
    g_hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP, wc.lpszClassName, L"DcompDirectFlip",
                             WS_POPUP | WS_VISIBLE, 64, 64, (int)w0, (int)h0, 0, 0, inst, 0);
    report(g_hwnd != 0, "CreateWindowExW WS_EX_NOREDIRECTIONBITMAP popup");
    if (!g_hwnd)
        finish();
    UpdateWindow(g_hwnd);
    pump_messages();

    ID3D11DeviceContext *ctx0 = 0;
    D3D_FEATURE_LEVEL level = 0;
    HRESULT hr = D3D11CreateDevice(0, D3D_DRIVER_TYPE_HARDWARE, 0, D3D11_CREATE_DEVICE_BGRA_SUPPORT, 0, 0,
                                   D3D11_SDK_VERSION, &g_dev, &level, &ctx0);
    report(SUCCEEDED(hr) && g_dev && ctx0, "D3D11CreateDevice (hr=0x%08x)", (unsigned)hr);
    if (FAILED(hr))
        finish();
    hr = ctx0->lpVtbl->QueryInterface(ctx0, &IID_ID3D11DeviceContext1, (void **)&g_ctx);
    ctx0->lpVtbl->Release(ctx0);
    report(SUCCEEDED(hr) && g_ctx, "ID3D11DeviceContext1 (hr=0x%08x)", (unsigned)hr);
    IDXGIDevice *dxgi = 0;
    IDXGIAdapter *adapter = 0;
    IDXGIFactory2 *factory = 0;
    hr = g_dev->lpVtbl->QueryInterface(g_dev, &IID_IDXGIDevice, (void **)&dxgi);
    if (SUCCEEDED(hr))
        hr = dxgi->lpVtbl->GetAdapter(dxgi, &adapter);
    if (SUCCEEDED(hr))
        hr = adapter->lpVtbl->GetParent(adapter, &IID_IDXGIFactory2, (void **)&factory);
    report(SUCCEEDED(hr) && factory, "IDXGIFactory2 of the device (hr=0x%08x)", (unsigned)hr);
    if (FAILED(hr) || !g_ctx)
        finish();

    IDXGISwapChain1 *sc = create_chain(factory, w0, h0);
    if (!sc)
        finish();
    const COLORREF body0 = RGB(0x80, 0x10, 0x10);
    hr = draw_frame(sc, w0, h0, body0, marker);
    report(SUCCEEDED(hr), "first Present before the tree (hr=0x%08x)", (unsigned)hr);

    IDCompositionDevice *dcomp = 0;
    IDCompositionTarget *target = 0;
    IDCompositionVisual *root = 0;
    hr = DCompositionCreateDevice(dxgi, &IID_IDCompositionDevice, (void **)&dcomp);
    if (SUCCEEDED(hr))
        hr = dcomp->lpVtbl->CreateTargetForHwnd(dcomp, g_hwnd, TRUE, &target);
    if (SUCCEEDED(hr))
        hr = dcomp->lpVtbl->CreateVisual(dcomp, &root);
    if (SUCCEEDED(hr))
        hr = root->lpVtbl->SetContent(root, (IUnknown *)sc);
    if (SUCCEEDED(hr))
        hr = target->lpVtbl->SetRoot(target, root);
    if (SUCCEEDED(hr))
        hr = dcomp->lpVtbl->Commit(dcomp);
    report(SUCCEEDED(hr), "DirectComposition tree of one swap chain visual (hr=0x%08x)", (unsigned)hr);
    if (FAILED(hr))
        finish();
    expect_frame("1 identity tree: first frame composed at Commit", w0, h0, body0, marker);

    const COLORREF identity_bodies[] = {RGB(0x10, 0x30, 0xd0), RGB(0xd0, 0x30, 0x10), RGB(0x10, 0xb0, 0x30),
                                        RGB(0x90, 0x20, 0xa0), RGB(0x30, 0x60, 0x90), RGB(0xc0, 0x80, 0x40)};
    present_frames("1 identity tree", sc, w0, h0, identity_bodies, RTL_NUMBER_OF(identity_bodies), marker);
    COLORREF last = identity_bodies[RTL_NUMBER_OF(identity_bodies) - 1];

    /* 2: a second visual with a second swap chain on top. */
    Sleep(300);
    IDXGISwapChain1 *child_sc = create_chain(factory, 64, 64);
    IDCompositionVisual *child = 0;
    if (child_sc) {
        hr = draw_frame(child_sc, 64, 64, child_color, child_color);
        if (SUCCEEDED(hr))
            hr = dcomp->lpVtbl->CreateVisual(dcomp, &child);
        if (SUCCEEDED(hr))
            hr = child->lpVtbl->SetContent(child, (IUnknown *)child_sc);
        if (SUCCEEDED(hr))
            hr = child->lpVtbl->SetOffsetX(child, 224.0f);
        if (SUCCEEDED(hr))
            hr = child->lpVtbl->SetOffsetY(child, 144.0f);
        if (SUCCEEDED(hr))
            hr = root->lpVtbl->AddVisual(root, child, TRUE, 0);
        if (SUCCEEDED(hr))
            hr = dcomp->lpVtbl->Commit(dcomp);
        report(SUCCEEDED(hr), "2 second visual added (hr=0x%08x)", (unsigned)hr);
        Probe two[] = {{256, 176, child_color}, {240, 60, last}, {80, 200, last}, {80, 60, marker}};
        expect("2 second visual: composed over the last frame", two, RTL_NUMBER_OF(two));
        const COLORREF composed_bodies[] = {RGB(0x50, 0x90, 0x10), RGB(0x70, 0x20, 0x50), RGB(0x20, 0x70, 0xa0)};
        for (UINT i = 0; i < RTL_NUMBER_OF(composed_bodies); i++) {
            hr = draw_frame(sc, w0, h0, composed_bodies[i], marker);
            if (FAILED(hr))
                report(FALSE, "2 second visual: Present %u (hr=0x%08x)", i + 1, (unsigned)hr);
            two[1].want = two[2].want = composed_bodies[i];
            expect("2 second visual: new frame composed under it", two, RTL_NUMBER_OF(two));
        }
        last = composed_bodies[RTL_NUMBER_OF(composed_bodies) - 1];

        /* 3: back to one visual. */
        Sleep(300);
        hr = root->lpVtbl->RemoveVisual(root, child);
        if (SUCCEEDED(hr))
            hr = dcomp->lpVtbl->Commit(dcomp);
        report(SUCCEEDED(hr), "3 second visual removed (hr=0x%08x)", (unsigned)hr);
        expect_frame("3 one visual again: last frame without the second visual", w0, h0, last, marker);
        child->lpVtbl->Release(child);
        child_sc->lpVtbl->Release(child_sc);
    }
    const COLORREF again_bodies[] = {RGB(0x20, 0x40, 0xc0), RGB(0xc0, 0x40, 0x20), RGB(0x20, 0xa0, 0x40),
                                     RGB(0xa0, 0x30, 0x90)};
    present_frames("3 one visual again", sc, w0, h0, again_bodies, RTL_NUMBER_OF(again_bodies), marker);
    last = again_bodies[RTL_NUMBER_OF(again_bodies) - 1];

    /* 4: an offset moves the frame 40 pixels to the right. */
    Sleep(300);
    hr = root->lpVtbl->SetOffsetX(root, 40.0f);
    if (SUCCEEDED(hr))
        hr = dcomp->lpVtbl->Commit(dcomp);
    report(SUCCEEDED(hr), "4 offset 40 (hr=0x%08x)", (unsigned)hr);
    Probe four[] = {{180, 60, marker}, {220, 60, last}, {120, 200, last}};
    expect("4 offset: last frame shifted", four, RTL_NUMBER_OF(four));
    const COLORREF shifted_bodies[] = {RGB(0x10, 0x70, 0x70), RGB(0x70, 0x10, 0x70)};
    for (UINT i = 0; i < RTL_NUMBER_OF(shifted_bodies); i++) {
        hr = draw_frame(sc, w0, h0, shifted_bodies[i], marker);
        if (FAILED(hr))
            report(FALSE, "4 offset: Present %u (hr=0x%08x)", i + 1, (unsigned)hr);
        four[1].want = four[2].want = shifted_bodies[i];
        expect("4 offset: new frame shifted", four, RTL_NUMBER_OF(four));
    }
    last = shifted_bodies[RTL_NUMBER_OF(shifted_bodies) - 1];
    hr = root->lpVtbl->SetOffsetX(root, 0.0f);
    if (SUCCEEDED(hr))
        hr = dcomp->lpVtbl->Commit(dcomp);
    report(SUCCEEDED(hr), "4 offset 0 (hr=0x%08x)", (unsigned)hr);
    expect_frame("4 no offset: last frame in place", w0, h0, last, marker);
    const COLORREF unshifted_bodies[] = {RGB(0x30, 0x30, 0xb0), RGB(0xb0, 0x30, 0x30), RGB(0x30, 0x90, 0x30)};
    present_frames("4 no offset", sc, w0, h0, unshifted_bodies, RTL_NUMBER_OF(unshifted_bodies), marker);

    /* 5: ResizeBuffers at the same size while the window shows the images. */
    Sleep(300);
    hr = sc->lpVtbl->ResizeBuffers(sc, 0, w0, h0, DXGI_FORMAT_UNKNOWN, 0);
    report(SUCCEEDED(hr), "5 ResizeBuffers %ux%u (hr=0x%08x)", w0, h0, (unsigned)hr);
    const COLORREF resized_bodies[] = {RGB(0x60, 0x20, 0xc0), RGB(0xc0, 0x60, 0x20), RGB(0x20, 0xc0, 0x60),
                                       RGB(0x40, 0x40, 0x80)};
    present_frames("5 after ResizeBuffers", sc, w0, h0, resized_bodies, RTL_NUMBER_OF(resized_bodies), marker);
    last = resized_bodies[RTL_NUMBER_OF(resized_bodies) - 1];

    /* 6: a larger window, first with the old buffers, then with buffers of its size. */
    Sleep(300);
    if (SUCCEEDED(resize_window(w1, h1))) {
        Probe held[] = {{100, 180, last}, {240, 180, last}};
        expect("6 larger window: the last frame still shows", held, RTL_NUMBER_OF(held));
        const COLORREF body6 = RGB(0xa0, 0x10, 0x60);
        hr = draw_frame(sc, w0, h0, body6, marker);
        report(SUCCEEDED(hr), "6 larger window: Present %ux%u (hr=0x%08x)", w0, h0, (unsigned)hr);
        Probe unscaled[] = {{40, 40, marker}, {170, 130, body6}, {300, 220, body6}, {380, 280, body6, TRUE}};
        expect("6 larger window: frame unscaled at the top left", unscaled, RTL_NUMBER_OF(unscaled));
        hr = sc->lpVtbl->ResizeBuffers(sc, 0, w1, h1, DXGI_FORMAT_UNKNOWN, 0);
        report(SUCCEEDED(hr), "6 ResizeBuffers %ux%u (hr=0x%08x)", w1, h1, (unsigned)hr);
        const COLORREF large_bodies[] = {RGB(0x20, 0x50, 0xe0), RGB(0xe0, 0x50, 0x20), RGB(0x20, 0xd0, 0x50),
                                         RGB(0x70, 0x30, 0x30)};
        present_frames("6 larger buffers", sc, w1, h1, large_bodies, RTL_NUMBER_OF(large_bodies), marker);
        Probe corner[] = {{380, 280, large_bodies[RTL_NUMBER_OF(large_bodies) - 1]}};
        expect("6 larger buffers: the new area shows the frame", corner, RTL_NUMBER_OF(corner));

        /* a smaller window, first with the larger buffers, then with buffers of its size. */
        Sleep(300);
        if (SUCCEEDED(resize_window(w0, h0))) {
            const COLORREF body6s = RGB(0x40, 0xa0, 0xa0);
            hr = draw_frame(sc, w1, h1, body6s, marker);
            report(SUCCEEDED(hr), "6 smaller window: Present %ux%u (hr=0x%08x)", w1, h1, (unsigned)hr);
            Probe cut[] = {{180, 140, marker}, {250, 200, body6s}, {100, 200, body6s}};
            expect("6 smaller window: frame cut at the window", cut, RTL_NUMBER_OF(cut));
            hr = sc->lpVtbl->ResizeBuffers(sc, 0, w0, h0, DXGI_FORMAT_UNKNOWN, 0);
            report(SUCCEEDED(hr), "6 ResizeBuffers %ux%u (hr=0x%08x)", w0, h0, (unsigned)hr);
            const COLORREF small_bodies[] = {RGB(0x50, 0x20, 0xd0), RGB(0xd0, 0x20, 0x50), RGB(0x50, 0xd0, 0x20),
                                             RGB(0x90, 0x90, 0x30)};
            present_frames("6 smaller buffers", sc, w0, h0, small_bodies, RTL_NUMBER_OF(small_bodies), marker);
        }
    }

    target->lpVtbl->Release(target);
    root->lpVtbl->Release(root);
    dcomp->lpVtbl->Release(dcomp);
    sc->lpVtbl->Release(sc);
    factory->lpVtbl->Release(factory);
    adapter->lpVtbl->Release(adapter);
    dxgi->lpVtbl->Release(dxgi);
    g_ctx->lpVtbl->Release(g_ctx);
    g_dev->lpVtbl->Release(g_dev);
    DestroyWindow(g_hwnd);
    finish();
}
