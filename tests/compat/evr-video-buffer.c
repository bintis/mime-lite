#include <mime/win32/evr.h>
#include <mime/win32/mfapi.h>
#include <mime/win32/objbase.h>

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
    if (SUCCEEDED(mf))
        MFShutdown();
    if (SUCCEEDED(com))
        CoUninitialize();
    if (!failures)
        check(TRUE, "REGRESSION PASS evr-video-buffer");
    ExitProcess(failures != 0);
}
