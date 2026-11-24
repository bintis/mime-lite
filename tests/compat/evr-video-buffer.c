#include <mime/win32/evr.h>
#include <mime/win32/mfapi.h>
#include <mime/win32/objbase.h>
#include <mime/win32/winuser.h>

DECLSPEC_IMPORT HRESULT WINAPI MFCreateVideoSampleAllocator(REFIID iid, void **allocator);
DECLSPEC_IMPORT HRESULT WINAPI MFCreateVideoMixer(IUnknown *owner, REFIID device, REFIID iid, void **mixer);
DECLSPEC_IMPORT HRESULT WINAPI MFCreateVideoPresenter(IUnknown *owner, REFIID device, REFIID iid, void **presenter);

static unsigned failures;

static void check(BOOL passed, PCSTR message)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, passed ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, message, lstrlenA(message), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !passed;
}

static void test_dxva2(void)
{
    HWND window = CreateWindowExW(0, L"Static", L"", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, nullptr, nullptr);
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    check(window && d3d, "create a window and Direct3D 9 interface for DXVA2");
    if (window && d3d) {
        D3DPRESENT_PARAMETERS params = {
            .BackBufferWidth = 16, .BackBufferHeight = 16, .BackBufferFormat = D3DFMT_X8R8G8B8,
            .SwapEffect = D3DSWAPEFFECT_DISCARD, .hDeviceWindow = window, .Windowed = TRUE,
        };
        IDirect3DDevice9 *device = nullptr;
        check(SUCCEEDED(d3d->lpVtbl->CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                                                  D3DCREATE_SOFTWARE_VERTEXPROCESSING, &params, &device)) && device,
              "create a Direct3D 9 device");
        if (device) {
            IDirectXVideoProcessorService *service = nullptr;
            check(SUCCEEDED(DXVA2CreateVideoService(device, &IID_IDirectXVideoProcessorService, (void **)&service)) &&
                      service, "DXVA2 creates a video processor service");
            if (service) {
                const DXVA2_VideoDesc desc = {.SampleWidth = 16, .SampleHeight = 8, .Format = D3DFMT_X8R8G8B8};
                UINT count = 0;
                GUID *processors = nullptr;
                check(SUCCEEDED(service->lpVtbl->GetVideoProcessorDeviceGuids(service, &desc, &count, &processors)) &&
                          count == 1 && processors && IsEqualGUID(processors, &DXVA2_VideoProcSoftwareDevice),
                      "DXVA2 enumerates the RGB software processor");
                CoTaskMemFree(processors);
                service->lpVtbl->Release(service);
            }
            device->lpVtbl->Release(device);
        }
    }
    if (d3d)
        d3d->lpVtbl->Release(d3d);
    if (window)
        DestroyWindow(window);
}

void mainCRTStartup(void)
{
    HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT mf = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    check(SUCCEEDED(com) && SUCCEEDED(mf), "COM and Media Foundation start");
    IMFMediaBuffer *buffer = nullptr;
    check(SUCCEEDED(MFCreate2DMediaBuffer(16, 8, D3DFMT_X8R8G8B8, FALSE, &buffer)) && buffer,
          "MFPlat creates a 2D RGB video buffer");
    if (buffer) {
        IMF2DBuffer *plane = nullptr;
        check(SUCCEEDED(buffer->lpVtbl->QueryInterface(buffer, &IID_IMF2DBuffer, (void **)&plane)) && plane,
              "buffer exposes IMF2DBuffer");
        if (plane) {
            BYTE *pixels = nullptr;
            LONG pitch = 0;
            HRESULT lock = plane->lpVtbl->Lock2D(plane, &pixels, &pitch);
            check(SUCCEEDED(lock) && pixels && pitch >= 64, "video buffer locks with a valid stride");
            if (SUCCEEDED(lock))
                check(SUCCEEDED(plane->lpVtbl->Unlock2D(plane)), "video buffer unlocks");
            plane->lpVtbl->Release(plane);
        }
        buffer->lpVtbl->Release(buffer);
    }
    IMFVideoSampleAllocator *allocator = nullptr;
    check(SUCCEEDED(MFCreateVideoSampleAllocator(&IID_IMFVideoSampleAllocator, (void **)&allocator)) && allocator,
          "EVR creates a video sample allocator");
    if (allocator)
        allocator->lpVtbl->Release(allocator);
    IUnknown *mixer = nullptr, *presenter = nullptr;
    check(SUCCEEDED(MFCreateVideoMixer(nullptr, &IID_IDirect3DDevice9, &IID_IUnknown, (void **)&mixer)) && mixer,
          "EVR mixer is registered and activatable");
    check(SUCCEEDED(MFCreateVideoPresenter(nullptr, &IID_IDirect3DDevice9, &IID_IUnknown, (void **)&presenter)) &&
              presenter, "EVR presenter is registered and activatable");
    if (presenter)
        presenter->lpVtbl->Release(presenter);
    if (mixer)
        mixer->lpVtbl->Release(mixer);
    test_dxva2();
    if (SUCCEEDED(mf)) {
        DWORD queue = 0;
        HRESULT serial = MFAllocateSerialWorkQueue(MFASYNC_CALLBACK_QUEUE_STANDARD, &queue);
        check(SUCCEEDED(serial), "existing MFPlat serial work queue still works");
        if (SUCCEEDED(serial))
            MFUnlockWorkQueue(queue);
        MFShutdown();
    }
    if (SUCCEEDED(com))
        CoUninitialize();
    if (!failures)
        check(TRUE, "REGRESSION PASS evr-video-buffer");
    ExitProcess(failures != 0);
}
