#include <mime/winrt_object.h>

MIME_DEFINE_GUID(IID_DesignMode, 0x2c3893cc, 0xf81a, 0x4e7a, 0xb8, 0x57, 0x76, 0xa8, 0x08, 0x87, 0xe1, 0x85);
MIME_DEFINE_GUID(IID_DesignMode2, 0x80cf8137, 0xb064, 0x4858, 0xbe, 0xc8, 0x3e, 0xba, 0x22, 0x35, 0x75, 0x35);
typedef struct IDesignProbe IDesignProbe;
#define IDesignProbe_METHODS(T)                                                                                        \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *GetEnabled)(T *This, BOOLEAN *value);
MIME_COM_INTERFACE(IDesignProbe)

static unsigned failures;
static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

void mainCRTStartup(void)
{
    static const WCHAR name[] = L"Windows.ApplicationModel.DesignMode";
    HSTRING cls = nullptr;
    if (FAILED(WindowsCreateString(name, lstrlenW(name), &cls)))
        ExitProcess(2);
    const GUID *const iids[] = {&IID_DesignMode, &IID_DesignMode2};
    for (unsigned i = 0; i < 2; ++i) {
        IDesignProbe *iface = nullptr;
        HRESULT hr = RoGetActivationFactory(cls, iids[i], (void **)&iface);
        check(hr == S_OK && iface, i ? "IDesignModeStatics2" : "IDesignModeStatics");
        if (!iface)
            continue;
        struct { BOOLEAN value, guard; } output = {TRUE, 0x7a};
        check(iface->lpVtbl->GetEnabled(iface, &output.value) == S_OK && !output.value && output.guard == 0x7a,
              "runtime host is not in design mode; writes one byte");
        check(iface->lpVtbl->GetEnabled(iface, nullptr) == E_POINTER, "missing output is rejected");
        IDesignProbe *other = nullptr;
        check(iface->lpVtbl->QueryInterface(iface, iids[1 - i], (void **)&other) == S_OK && other,
              "both interfaces belong to the same factory");
        if (other)
            other->lpVtbl->Release(other);
        iface->lpVtbl->Release(iface);
    }
    IInspectable *instance = (IInspectable *)1;
    check(RoActivateInstance(cls, &instance) == E_NOTIMPL && !instance, "static class has no instances");
    WindowsDeleteString(cls);
    check(!failures, "DESIGN MODE REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
