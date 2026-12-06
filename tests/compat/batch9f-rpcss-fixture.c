/* the in process server a surrogate loads. it answers any class with a factory, and records the host that ran it. */
#include <mime/win32/objbase.h>
#include <mime/win32/winbase.h>
#include <rtl.h>

static LONG g_refs = 1;

static void write_marker(void)
{
    HKEY key = nullptr;
    RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MimeBatch9Rpcss", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                    nullptr);
    if (key)
        RegCloseKey(key);
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MimeBatch9Rpcss\\Host", 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                        &key, nullptr))
        return;
    WCHAR path[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    DWORD pid = GetCurrentProcessId(), bits = sizeof(void *) * 8, session = 0;
    ProcessIdToSessionId(pid, &session);
    RegSetValueExW(key, L"Path", 0, REG_SZ, (const BYTE *)path, (length + 1) * sizeof(WCHAR));
    RegSetValueExW(key, L"Pid", 0, REG_DWORD, (const BYTE *)&pid, sizeof(pid));
    RegSetValueExW(key, L"Bits", 0, REG_DWORD, (const BYTE *)&bits, sizeof(bits));
    RegSetValueExW(key, L"Session", 0, REG_DWORD, (const BYTE *)&session, sizeof(session));
    RegCloseKey(key);
}

static HRESULT STDMETHODCALLTYPE obj_query(IUnknown *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    if (!IsEqualIID(riid, &IID_IUnknown)) {
        *object = nullptr;
        return E_NOINTERFACE;
    }
    *object = This;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE obj_add_ref(IUnknown *This)
{
    return InterlockedIncrement(&g_refs);
}

static ULONG STDMETHODCALLTYPE obj_release(IUnknown *This)
{
    return InterlockedDecrement(&g_refs);
}

static const IUnknownVtbl g_object_vtbl = {obj_query, obj_add_ref, obj_release};
static IUnknown g_object = {&g_object_vtbl};

static HRESULT STDMETHODCALLTYPE factory_query(IClassFactory *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IClassFactory)) {
        *object = nullptr;
        return E_NOINTERFACE;
    }
    *object = This;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE factory_add_ref(IClassFactory *This)
{
    return InterlockedIncrement(&g_refs);
}

static ULONG STDMETHODCALLTYPE factory_release(IClassFactory *This)
{
    return InterlockedDecrement(&g_refs);
}

static HRESULT STDMETHODCALLTYPE factory_create(IClassFactory *This, IUnknown *outer, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    write_marker();
    if (!IsEqualIID(riid, &IID_IUnknown))
        return E_NOINTERFACE;
    *object = &g_object;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE factory_lock(IClassFactory *This, BOOL lock)
{
    return S_OK;
}

static const IClassFactoryVtbl g_factory_vtbl = {factory_query, factory_add_ref, factory_release, factory_create,
                                                 factory_lock};
static IClassFactory g_factory = {&g_factory_vtbl};

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!IsEqualIID(riid, &IID_IClassFactory) && !IsEqualIID(riid, &IID_IUnknown))
        return E_NOINTERFACE;
    *object = &g_factory;
    return S_OK;
}

HRESULT WINAPI DllCanUnloadNow(void)
{
    return S_FALSE;
}
