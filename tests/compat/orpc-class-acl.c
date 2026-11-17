/* Independent COM local-server table ACL & ShellWindows ORPC regression. */
#include <mime/win32/winbase.h>
#include <mime/win32/objbase.h>
#include <mime/win32/shldisp.h>

static unsigned failures;

static void out(const char *s)
{
    DWORD n = 0, written;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &written, nullptr);
}

#define CHECK(cond, label)                                                                                             \
    do {                                                                                                               \
        BOOL pass = !!(cond);                                                                                          \
        out(pass ? "PASS " : "FAIL ");                                                                                 \
        out(label);                                                                                                    \
        out("\r\n");                                                                                                   \
        if (!pass)                                                                                                     \
            failures++;                                                                                                \
    } while (0)

typedef struct DummyFactory {
    const IClassFactoryVtbl *lpVtbl;
    LONG Refs;
} DummyFactory;

static BOOL guid_eq(const GUID *a, const GUID *b)
{
    const BYTE *pa = (const BYTE *)a, *pb = (const BYTE *)b;
    for (size_t i = 0; i < sizeof(GUID); i++)
        if (pa[i] != pb[i])
            return FALSE;
    return TRUE;
}

static HRESULT STDMETHODCALLTYPE df_qi(IClassFactory *This, REFIID riid, void **obj)
{
    static const IID iid_unk = {0x00000000, 0x0000, 0x0000, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
    static const IID iid_cf = {0x00000001, 0x0000, 0x0000, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
    if (!obj)
        return E_POINTER;
    *obj = nullptr;
    if (guid_eq(riid, &iid_unk) || guid_eq(riid, &iid_cf)) {
        *obj = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE df_addref(IClassFactory *This)
{
    return (ULONG)InterlockedIncrement(&((DummyFactory *)This)->Refs);
}
static ULONG STDMETHODCALLTYPE df_release(IClassFactory *This)
{
    return (ULONG)InterlockedDecrement(&((DummyFactory *)This)->Refs);
}
static HRESULT STDMETHODCALLTYPE df_create(IClassFactory *This, IUnknown *outer, REFIID riid, void **obj)
{
    (void)This;
    (void)outer;
    (void)riid;
    if (obj)
        *obj = nullptr;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE df_lock(IClassFactory *This, BOOL lock)
{
    (void)This;
    (void)lock;
    return S_OK;
}
static const IClassFactoryVtbl g_df_vtbl = {df_qi, df_addref, df_release, df_create, df_lock};

int mainCRTStartup(void)
{
    static const IID iid_sw = {0x85CB6900, 0x4D95, 0x11CF, {0x96, 0x0C, 0x00, 0x80, 0xC7, 0xF4, 0xEE, 0x85}};
    static const CLSID clsid_test = {0x7A4B1122, 0x3344, 0x4556, {0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF}};

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    CHECK(SUCCEEDED(hr), "CoInitializeEx");

    IShellWindows *sw = nullptr;
    hr = CoCreateInstance(&CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, &iid_sw, (void **)&sw);
    CHECK(SUCCEEDED(hr) && sw != nullptr, "CoCreateInstance CLSID_ShellWindows");

    if (sw) {
        VARIANT missing;
        VariantInit(&missing);
        missing.vt = VT_ERROR;
        missing.scode = DISP_E_PARAMNOTFOUND;
        LONG hwnd = 0;
        IDispatch *disp = nullptr;
        hr = sw->lpVtbl->FindWindowSW(sw, &missing, &missing, SWC_DESKTOP, &hwnd, SWFO_NEEDDISPATCH, &disp);
        CHECK(hr == S_OK && hwnd != 0 && disp != nullptr, "FindWindowSW SWC_DESKTOP");
        if (disp)
            disp->lpVtbl->Release(disp);
        sw->lpVtbl->Release(sw);
    }

    HANDLE mutex = OpenMutexW(0x1F0001, FALSE, L"Global\\ComClassTableLock");
    CHECK(mutex != nullptr, "OpenMutexW Global\\ComClassTableLock");
    if (mutex)
        CloseHandle(mutex);

    HANDLE section = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, L"Global\\ComClassTable");
    CHECK(section != nullptr, "OpenFileMappingW Global\\ComClassTable");
    if (section)
        CloseHandle(section);

    DummyFactory factory = {&g_df_vtbl, 1};
    DWORD cookie = 0;
    hr = CoRegisterClassObject(&clsid_test, (IUnknown *)&factory, CLSCTX_LOCAL_SERVER, REGCLS_MULTIPLEUSE, &cookie);
    CHECK(SUCCEEDED(hr) && cookie != 0, "CoRegisterClassObject local server");
    if (cookie) {
        hr = CoRevokeClassObject(cookie);
        CHECK(SUCCEEDED(hr), "CoRevokeClassObject");
    }

    CoUninitialize();
    out(failures ? "REGRESSION FAIL\r\n" : "REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
