/*
 * what a program with its own runtime classes asks of the runtime: registered factories, apartment shutdown, apartment
 * ids and error transforms.
 */
#include "combase_private.h"

typedef struct REGISTRATION {
    struct REGISTRATION *Next;
    UINT32 Count;
    struct {
        HSTRING Name;
        PFNGETACTIVATIONFACTORY Factory;
        IClassFactory *Remote;
        DWORD Cookie;
    } Classes[1];
} REGISTRATION;

/*
 * the class factory a remote registration leaves in the machine's class table. its CreateInstance calls the program's
 * activation factory, whose object is marshaled back to the caller, so RoGetActivationFactory in another process gets
 * an activation factory proxy rather than a local call.
 */
typedef struct CB_REMOTE_FACTORY {
    IClassFactory Interface;
    LONG Refs;
    HSTRING Name;
    PFNGETACTIVATIONFACTORY Get;
} CB_REMOTE_FACTORY;

static SRWLOCK g_lock = SRWLOCK_INIT;
static REGISTRATION *g_registrations;

static HRESULT STDMETHODCALLTYPE remote_query(IClassFactory *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IClassFactory)) {
        *object = nullptr;
        return E_NOINTERFACE;
    }
    *object = This;
    InterlockedIncrement(&((CB_REMOTE_FACTORY *)This)->Refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE remote_add_ref(IClassFactory *This)
{
    return InterlockedIncrement(&((CB_REMOTE_FACTORY *)This)->Refs);
}

static ULONG STDMETHODCALLTYPE remote_release(IClassFactory *This)
{
    CB_REMOTE_FACTORY *factory = (CB_REMOTE_FACTORY *)This;
    LONG refs = InterlockedDecrement(&factory->Refs);
    if (!refs) {
        WindowsDeleteString(factory->Name);
        CbFree(factory);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE remote_create(IClassFactory *This, IUnknown *outer, REFIID riid, void **object)
{
    CB_REMOTE_FACTORY *self = (CB_REMOTE_FACTORY *)This;
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    IActivationFactory *factory = nullptr;
    HRESULT hr = self->Get(self->Name, &factory);
    if (FAILED(hr))
        return hr;
    if (!factory)
        return E_POINTER;
    hr = factory->lpVtbl->QueryInterface(factory, riid, object);
    factory->lpVtbl->Release(factory);
    return hr;
}

static HRESULT STDMETHODCALLTYPE remote_lock(IClassFactory *This, BOOL lock)
{
    return S_OK;
}

static const IClassFactoryVtbl g_remote_vtbl = {remote_query, remote_add_ref, remote_release, remote_create,
                                                remote_lock};

static HRESULT remote_register(REFCLSID clsid, IUnknown *object, DWORD *cookie)
{
    typedef HRESULT(WINAPI * REGISTER)(REFCLSID, IUnknown *, DWORD, DWORD, DWORD *);
    REGISTER register_object = (REGISTER)(void *)CbOleProc("CoRegisterClassObject");
    if (!register_object)
        return E_NOTIMPL;
    return register_object(clsid, object, CLSCTX_LOCAL_SERVER, REGCLS_MULTIPLEUSE, cookie);
}

static void remote_revoke(DWORD cookie)
{
    typedef HRESULT(WINAPI * REVOKE)(DWORD);
    REVOKE revoke = (REVOKE)(void *)CbOleProc("CoRevokeClassObject");
    if (revoke)
        revoke(cookie);
}

static HRESULT remote_class_id(HSTRING name, CLSID *clsid)
{
    typedef void(WINAPI * CLSID_OF)(const WCHAR *, CLSID *);
    CLSID_OF of = (CLSID_OF)(void *)CbOleProc("OrpcRuntimeClassClsid");
    if (!of)
        return E_NOTIMPL;
    of(WindowsGetStringRawBuffer(name, nullptr), clsid);
    return S_OK;
}

/* the activation property of combase 26300 that names the class of an out of process activation. */
static HRESULT activation_properties(HSTRING name, BYTE *data, ULONG capacity, ULONG *size)
{
    UINT32 length;
    const WCHAR *text = WindowsGetStringRawBuffer(name, &length);
    ULONG bytes = length * sizeof(WCHAR);
    if (!length || length >= 256 || bytes > capacity - 72)
        return E_INVALIDARG;
    memset(data, 0, 72 + bytes);
    ULONG marker = 0x72657355, magic = 0x50746457;
    memcpy(data, &marker, sizeof(marker));
    memcpy(data + 64, &magic, sizeof(magic));
    memcpy(data + 68, &bytes, sizeof(bytes));
    memcpy(data + 72, text, bytes);
    *size = 72 + bytes;
    return S_OK;
}

HRESULT CbRegisteredFactory(HSTRING class_id, REFIID riid, void **factory)
{
    UINT32 length;
    LPCWSTR name = WindowsGetStringRawBuffer(class_id, &length);
    PFNGETACTIVATIONFACTORY found = nullptr;
    AcquireSRWLockShared(&g_lock);
    for (REGISTRATION *r = g_registrations; r && !found; r = r->Next) {
        for (UINT32 i = 0; i < r->Count && !found; i++) {
            UINT32 other_length;
            LPCWSTR other = WindowsGetStringRawBuffer(r->Classes[i].Name, &other_length);
            if (other_length == length && !memcmp(name, other, length * sizeof(WCHAR)))
                found = r->Classes[i].Factory;
        }
    }
    ReleaseSRWLockShared(&g_lock);
    if (!found)
        return REGDB_E_CLASSNOTREG;
    IActivationFactory *object = nullptr;
    HRESULT hr = found(class_id, &object);
    if (FAILED(hr))
        return hr;
    if (!object)
        return E_POINTER;
    hr = object->lpVtbl->QueryInterface(object, riid, factory);
    object->lpVtbl->Release(object);
    return hr;
}

typedef HRESULT(WINAPI *DLL_GET_ACTIVATION_FACTORY)(HSTRING, IActivationFactory **);

/*
 * an in process class of HKLM\SOFTWARE\Microsoft\WindowsRuntime\ActivatableClassId: the dll named by DllPath gives the
 * factory and stays loaded. its Threading is not checked, the factory serves every apartment.
 */
HRESULT CbRegistryFactory(HSTRING class_id, REFIID riid, void **factory)
{
    static const WCHAR root[] = L"SOFTWARE\\Microsoft\\WindowsRuntime\\ActivatableClassId\\";
    UINT32 length;
    LPCWSTR name = WindowsGetStringRawBuffer(class_id, &length);
    WCHAR path[RTL_NUMBER_OF(root) + 256];
    if (!length || length >= RTL_NUMBER_OF(path) - RTL_NUMBER_OF(root))
        return REGDB_E_CLASSNOTREG;
    for (UINT32 i = 0; i < length; i++)
        if (name[i] == L'\\' || !name[i])
            return REGDB_E_CLASSNOTREG;
    memcpy(path, root, sizeof(root));
    memcpy(path + RTL_NUMBER_OF(root) - 1, name, length * sizeof(WCHAR));
    path[RTL_NUMBER_OF(root) - 1 + length] = 0;
    HKEY key;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_QUERY_VALUE, &key))
        return REGDB_E_CLASSNOTREG;
    DWORD type, kind = 0, size = sizeof(kind);
    if (RegQueryValueExW(key, L"ActivationType", nullptr, &type, (BYTE *)&kind, &size) || type != REG_DWORD)
        kind = 0;
    WCHAR raw[MAX_PATH], dll[MAX_PATH];
    size = sizeof(raw) - sizeof(WCHAR);
    LSTATUS status = RegQueryValueExW(key, L"DllPath", nullptr, &type, (BYTE *)raw, &size);
    RegCloseKey(key);
    /* out of process servers are not hosted. */
    if (kind != 0 || status || (type != REG_SZ && type != REG_EXPAND_SZ))
        return REGDB_E_CLASSNOTREG;
    raw[size / sizeof(WCHAR)] = 0;
    if (!ExpandEnvironmentStringsW(raw, dll, RTL_NUMBER_OF(dll)))
        return REGDB_E_CLASSNOTREG;
    HMODULE module = LoadLibraryExW(dll, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module)
        return HRESULT_FROM_WIN32(GetLastError());
    DLL_GET_ACTIVATION_FACTORY get = (DLL_GET_ACTIVATION_FACTORY)(void *)GetProcAddress(module, "DllGetActivationFactory");
    IActivationFactory *object = nullptr;
    HRESULT hr = get ? get(class_id, &object) : REGDB_E_CLASSNOTREG;
    if (SUCCEEDED(hr) && !object)
        hr = E_POINTER;
    if (FAILED(hr)) {
        FreeLibrary(module);
        return hr;
    }
    hr = object->lpVtbl->QueryInterface(object, riid, factory);
    object->lpVtbl->Release(object);
    return hr;
}

/*
 * a runtime class a server process registered here. the class table entry is the class factory the server published;
 * the call to CreateInstance travels to that process and its activation factory comes back as a proxy.
 */
HRESULT CbRemoteFactory(HSTRING class_id, REFIID riid, void **factory)
{
    if (!factory)
        return E_POINTER;
    *factory = nullptr;
    UINT32 length;
    WindowsGetStringRawBuffer(class_id, &length);
    if (!length || length >= 256)
        return REGDB_E_CLASSNOTREG;
    BYTE properties[72 + 512];
    ULONG size;
    HRESULT hr = activation_properties(class_id, properties, sizeof(properties), &size);
    if (FAILED(hr))
        return REGDB_E_CLASSNOTREG;
    typedef HRESULT(WINAPI * FROM_PROPERTIES)(const BYTE *, ULONG, CLSID *);
    FROM_PROPERTIES from = (FROM_PROPERTIES)(void *)CbOleProc("OrpcRuntimeClassFromProperties");
    if (!from)
        return REGDB_E_CLASSNOTREG;
    CLSID clsid;
    if (FAILED(from(properties, size, &clsid)))
        return REGDB_E_CLASSNOTREG;
    typedef HRESULT(WINAPI * GET_CLASS)(REFCLSID, DWORD, void *, REFIID, void **);
    GET_CLASS get = (GET_CLASS)(void *)CbOleProc("CoGetClassObject");
    if (!get)
        return REGDB_E_CLASSNOTREG;
    IClassFactory *remote = nullptr;
    hr = get(&clsid, CLSCTX_LOCAL_SERVER, nullptr, &IID_IClassFactory, (void **)&remote);
    if (FAILED(hr) || !remote)
        return REGDB_E_CLASSNOTREG;
    hr = remote->lpVtbl->CreateInstance(remote, nullptr, riid, factory);
    remote->lpVtbl->Release(remote);
    if (FAILED(hr))
        *factory = nullptr;
    return hr;
}

ROAPI HRESULT WINAPI RoRegisterActivationFactories(HSTRING *class_ids, PFNGETACTIVATIONFACTORY *factories, UINT32 count,
                                                   RO_REGISTRATION_COOKIE *cookie)
{
    if (!cookie)
        return E_INVALIDARG;
    *cookie = nullptr;
    if (!count || !class_ids || !factories)
        return E_INVALIDARG;
    for (UINT32 i = 0; i < count; i++)
        if (!class_ids[i] || !factories[i])
            return E_INVALIDARG;
    REGISTRATION *r = CbAlloc(sizeof(*r) + (SIZE_T)(count - 1) * sizeof(r->Classes[0]));
    if (!r)
        return E_OUTOFMEMORY;
    r->Count = count;
    for (UINT32 i = 0; i < count; i++) {
        HRESULT hr = WindowsDuplicateString(class_ids[i], &r->Classes[i].Name);
        if (FAILED(hr)) {
            while (i--)
                WindowsDeleteString(r->Classes[i].Name);
            CbFree(r);
            return hr;
        }
        r->Classes[i].Factory = factories[i];
        CLSID clsid;
        hr = remote_class_id(r->Classes[i].Name, &clsid);
        if (FAILED(hr)) {
            for (UINT32 j = 0; j < i; j++) {
                remote_revoke(r->Classes[j].Cookie);
                r->Classes[j].Remote->lpVtbl->Release(r->Classes[j].Remote);
                WindowsDeleteString(r->Classes[j].Name);
            }
            WindowsDeleteString(r->Classes[i].Name);
            CbFree(r);
            return hr;
        }
        CB_REMOTE_FACTORY *remote = CbAlloc(sizeof(*remote));
        if (remote)
            memset(remote, 0, sizeof(*remote));
        if (!remote || FAILED(WindowsDuplicateString(r->Classes[i].Name, &remote->Name))) {
            CbFree(remote);
            for (UINT32 j = 0; j < i; j++) {
                remote_revoke(r->Classes[j].Cookie);
                r->Classes[j].Remote->lpVtbl->Release(r->Classes[j].Remote);
                WindowsDeleteString(r->Classes[j].Name);
            }
            WindowsDeleteString(r->Classes[i].Name);
            CbFree(r);
            return E_OUTOFMEMORY;
        }
        remote->Interface.lpVtbl = &g_remote_vtbl;
        remote->Refs = 1;
        remote->Get = factories[i];
        hr = remote_register(&clsid, (IUnknown *)&remote->Interface, &r->Classes[i].Cookie);
        if (FAILED(hr)) {
            remote->Interface.lpVtbl->Release(&remote->Interface);
            for (UINT32 j = 0; j < i; j++) {
                remote_revoke(r->Classes[j].Cookie);
                r->Classes[j].Remote->lpVtbl->Release(r->Classes[j].Remote);
                WindowsDeleteString(r->Classes[j].Name);
            }
            WindowsDeleteString(r->Classes[i].Name);
            CbFree(r);
            return hr;
        }
        r->Classes[i].Remote = &remote->Interface;
    }
    AcquireSRWLockExclusive(&g_lock);
    r->Next = g_registrations;
    g_registrations = r;
    ReleaseSRWLockExclusive(&g_lock);
    *cookie = r;
    return S_OK;
}

ROAPI void WINAPI RoRevokeActivationFactories(RO_REGISTRATION_COOKIE cookie)
{
    AcquireSRWLockExclusive(&g_lock);
    for (REGISTRATION **link = &g_registrations; *link; link = &(*link)->Next) {
        if (*link == cookie) {
            *link = (*link)->Next;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    REGISTRATION *r = cookie;
    if (r && r->Count) {
        for (UINT32 i = 0; i < r->Count; i++) {
            if (r->Classes[i].Remote) {
                remote_revoke(r->Classes[i].Cookie);
                r->Classes[i].Remote->lpVtbl->Release(r->Classes[i].Remote);
            }
            WindowsDeleteString(r->Classes[i].Name);
        }
        CbFree(r);
    }
}

/*
 * the thread id for a single threaded apartment, one fixed value for the process's multithreaded apartment.
 */
ROAPI HRESULT WINAPI RoGetApartmentIdentifier(UINT64 *identifier)
{
    if (!identifier)
        return E_INVALIDARG;
    *identifier = 0;
    typedef HRESULT(WINAPI * GET_TYPE)(APTTYPE *, APTTYPEQUALIFIER *);
    HMODULE ole32 = LoadLibraryW(L"ole32.dll");
    GET_TYPE get_type = ole32 ? (GET_TYPE)(void *)GetProcAddress(ole32, "CoGetApartmentType") : nullptr;
    APTTYPE type;
    APTTYPEQUALIFIER qualifier;
    if (!get_type)
        return E_UNEXPECTED;
    HRESULT hr = get_type(&type, &qualifier);
    if (FAILED(hr))
        return CO_E_NOTINITIALIZED;
    *identifier = type == APTTYPE_MTA || type == APTTYPE_NA ? 0x100000000ull : (UINT64)GetCurrentThreadId();
    return S_OK;
}

/* callbacks are kept but never called: an apartment here ends with its thread or its process. */
ROAPI HRESULT WINAPI RoRegisterForApartmentShutdown(IApartmentShutdown *callback, UINT64 *identifier,
                                                    APARTMENT_SHUTDOWN_REGISTRATION_COOKIE *cookie)
{
    if (!callback || !identifier || !cookie)
        return E_INVALIDARG;
    *cookie = nullptr;
    HRESULT hr = RoGetApartmentIdentifier(identifier);
    if (FAILED(hr))
        return hr;
    callback->lpVtbl->AddRef(callback);
    *cookie = callback;
    return S_OK;
}

ROAPI HRESULT WINAPI RoUnregisterForApartmentShutdown(APARTMENT_SHUTDOWN_REGISTRATION_COOKIE cookie)
{
    IApartmentShutdown *callback = cookie;
    if (!callback)
        return E_INVALIDARG;
    callback->lpVtbl->Release(callback);
    return S_OK;
}

/* an error without restricted error information has nothing to transform. */
ROAPI BOOL WINAPI RoTransformError(HRESULT old_error, HRESULT new_error, HSTRING message)
{
    return FALSE;
}
