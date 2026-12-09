#include <mime/win32/d3d11.h>
#include <mime/win32/dcomp.h>
#include <mime/win32/dwmapi.h>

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

static void test_clock(void)
{
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    check(event != nullptr, "create compositor-clock event");
    if (!event)
        return;
    check(DCompositionWaitForCompositorClock(1, &event, 0) == WAIT_TIMEOUT, "timeout before compositor tick");
    check(DCompositionWaitForCompositorClock(1, &event, INFINITE) == WAIT_OBJECT_0 + 1,
          "compositor clock wakes an otherwise blocked wait");
    SetEvent(event);
    check(DCompositionWaitForCompositorClock(1, &event, INFINITE) == WAIT_OBJECT_0, "signaled handle wins the wait");
    CloseHandle(event);
    check(DCompositionWaitForCompositorClock(0, nullptr, INFINITE) == WAIT_OBJECT_0, "clock alone wakes the wait");
    check(SUCCEEDED(DwmFlush()), "DwmFlush returns after a compositor tick");
}

static void test_fences(void)
{
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                   &device, nullptr, &context);
    check(SUCCEEDED(hr) && device && context, "create D3D11 device");
    if (FAILED(hr) || !device || !context)
        return;
    ID3D11Device5 *dev5 = nullptr;
    ID3D11DeviceContext4 *ctx4 = nullptr;
    check(SUCCEEDED(device->lpVtbl->QueryInterface(device, &IID_ID3D11Device5, (void **)&dev5)) && dev5,
          "device exposes fence creation");
    check(SUCCEEDED(context->lpVtbl->QueryInterface(context, &IID_ID3D11DeviceContext4, (void **)&ctx4)) && ctx4,
          "context exposes fence wait and signal");
    ID3D11Fence *gate = nullptr, *done = nullptr;
    if (dev5 && ctx4) {
        check(SUCCEEDED(dev5->lpVtbl->CreateFence(dev5, 1, D3D11_FENCE_FLAG_SHARED, &IID_ID3D11Fence,
                                                  (void **)&gate)) && gate,
              "create a shared fence");
        check(SUCCEEDED(dev5->lpVtbl->CreateFence(dev5, 0, D3D11_FENCE_FLAG_NONE, &IID_ID3D11Fence,
                                                  (void **)&done)) && done,
              "create a completion fence");
        if (gate && done) {
            check(SUCCEEDED(ctx4->lpVtbl->Wait(ctx4, gate, 1)), "queue shared fence wait");
            gate->lpVtbl->Release(gate);
            gate = nullptr;
            check(SUCCEEDED(ctx4->lpVtbl->Signal(ctx4, done, 1)), "submit work after releasing the waiting fence");
            HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            check(event != nullptr, "create fence completion event");
            if (event) {
                check(SUCCEEDED(done->lpVtbl->SetEventOnCompletion(done, 1, event)) &&
                          WaitForSingleObject(event, 5000) == WAIT_OBJECT_0,
                      "work finishes after deferred shared-fence release");
                CloseHandle(event);
            }
        }
    }
    if (done)
        done->lpVtbl->Release(done);
    if (gate)
        gate->lpVtbl->Release(gate);
    if (ctx4)
        ctx4->lpVtbl->Release(ctx4);
    if (dev5)
        dev5->lpVtbl->Release(dev5);
    context->lpVtbl->Release(context);
    device->lpVtbl->Release(device);
}

void mainCRTStartup(void)
{
    test_clock();
    test_fences();
    if (!failures)
        check(TRUE, "REGRESSION PASS d3d11-fence-vblank");
    ExitProcess(failures != 0);
}
