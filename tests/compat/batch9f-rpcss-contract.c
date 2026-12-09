/*
 * the contracts of the rpcss items of batch 9: a dllhost of the class's view for a DllSurrogate AppID, the classes of
 * one AppID in one host, a custom surrogate, the interactive user's session, the hint table rpcss owns, and the
 * out of process runtime class registrations and activation properties of combase.
 */
#include <mime/win32/objbase.h>
#include <mime/win32/objidl.h>
#include <mime/win32/roapi.h>
#include <mime/win32/winbase.h>
#include <mime/ntapi.h>
#include <rtl.h>

#define EVENT_MODIFY_STATE_ 0x0002

static unsigned failures;

static void check(BOOL passed, const char *text)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, passed ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(output, text, lstrlenA(text), nullptr, nullptr);
    WriteFile(output, "\r\n", 2, nullptr, nullptr);
    failures += !passed;
}

static void note(const char *text, LONG value)
{
    char line[128];
    int length = _snprintf(line, sizeof(line), "%s: %ld (0x%08lX)\r\n", text, value, (ULONG)value);
    if (length > 0)
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, length, nullptr, nullptr);
}

static BOOL contains_ci(const WCHAR *text, const WCHAR *part)
{
    SIZE_T length = wcslen(part);
    for (; *text; text++) {
        SIZE_T i = 0;
        while (i < length && text[i] && towlower(text[i]) == towlower(part[i]))
            i++;
        if (i == length)
            return TRUE;
    }
    return FALSE;
}

static void module_path(WCHAR *out)
{
    GetModuleFileNameW(nullptr, out, MAX_PATH);
}

static void fixture_path(WCHAR *out)
{
    module_path(out);
    WCHAR *slash = wcsrchr(out, L'\\');
    if (slash)
        slash++;
    else
        slash = out;
    wcscpy(slash, sizeof(void *) == 8 ? L"batch9f-rpcss-fixture-x64.dll" : L"batch9f-rpcss-fixture-x86.dll");
}

static BOOL set_value(HKEY root, LPCWSTR path, LPCWSTR name, LPCWSTR value)
{
    HKEY key;
    if (RegCreateKeyExW(root, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr))
        return FALSE;
    LSTATUS status = RegSetValueExW(key, name, 0, REG_SZ, (const BYTE *)value,
                                   (wcslen(value) + 1) * sizeof(WCHAR));
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

static BOOL get_value(HKEY root, LPCWSTR path, LPCWSTR name, WCHAR *out, DWORD chars)
{
    HKEY key;
    if (RegOpenKeyExW(root, path, 0, KEY_QUERY_VALUE, &key))
        return FALSE;
    DWORD type, bytes = (chars - 1) * sizeof(WCHAR);
    LSTATUS status = RegQueryValueExW(key, name, nullptr, &type, (BYTE *)out, &bytes);
    RegCloseKey(key);
    if (status || (type != REG_SZ && type != REG_EXPAND_SZ) || bytes >= chars * sizeof(WCHAR))
        return FALSE;
    out[bytes / sizeof(WCHAR)] = 0;
    return TRUE;
}

static BOOL get_dword(HKEY root, LPCWSTR path, LPCWSTR name, DWORD *value)
{
    HKEY key;
    if (RegOpenKeyExW(root, path, 0, KEY_QUERY_VALUE, &key))
        return FALSE;
    DWORD type, bytes = sizeof(*value);
    LSTATUS status = RegQueryValueExW(key, name, nullptr, &type, (BYTE *)value, &bytes);
    RegCloseKey(key);
    return !status && type == REG_DWORD && bytes == sizeof(*value);
}

static void remove_tree(HKEY root, LPCWSTR path)
{
    HKEY key;
    if (RegOpenKeyExW(root, path, 0, KEY_READ | KEY_WRITE, &key))
        return;
    WCHAR name[128];
    for (;;) {
        DWORD chars = RTL_NUMBER_OF(name);
        if (RegEnumKeyExW(key, 0, name, &chars, nullptr, nullptr, nullptr, nullptr))
            break;
        RegDeleteKeyW(key, name);
    }
    RegCloseKey(key);
    RegDeleteKeyW(root, path);
}

static void clsid_path(REFCLSID clsid, WCHAR *out, LPCWSTR suffix)
{
    WCHAR text[64];
    StringFromGUID2(clsid, text, RTL_NUMBER_OF(text));
    _snwprintf(out, 256, L"Software\\Classes\\CLSID\\%ls%ls", text, suffix ? suffix : L"");
}

static void appid_path(REFCLSID clsid, WCHAR *out)
{
    WCHAR class_path[256], appid[64];
    clsid_path(clsid, class_path, nullptr);
    if (!get_value(HKEY_CURRENT_USER, class_path, L"AppID", appid, RTL_NUMBER_OF(appid)))
        appid[0] = 0;
    _snwprintf(out, 256, L"Software\\Classes\\AppID\\%ls", appid);
}

static BOOL register_surrogate(REFCLSID clsid, LPCWSTR appid, LPCWSTR dll, LPCWSTR surrogate, BOOL interactive)
{
    WCHAR path[256];
    clsid_path(clsid, path, nullptr);
    BOOL ok = set_value(HKEY_CURRENT_USER, path, L"AppID", appid);
    clsid_path(clsid, path, L"\\InprocServer32");
    ok = set_value(HKEY_CURRENT_USER, path, nullptr, dll) && ok;
    _snwprintf(path, RTL_NUMBER_OF(path), L"Software\\Classes\\AppID\\%ls", appid);
    ok = set_value(HKEY_CURRENT_USER, path, L"DllSurrogate", surrogate) && ok;
    if (interactive)
        ok = set_value(HKEY_CURRENT_USER, path, L"RunAs", L"Interactive User") && ok;
    return ok;
}

static void unregister_class(REFCLSID clsid)
{
    WCHAR path[256], app[256];
    appid_path(clsid, app);
    clsid_path(clsid, path, nullptr);
    remove_tree(HKEY_CURRENT_USER, path);
    if (app[0] && wcslen(app) > 18)
        remove_tree(HKEY_CURRENT_USER, app);
}

/* ------------------------------------------------------------------ the host marker */

static void clear_marker(void)
{
    remove_tree(HKEY_CURRENT_USER, L"Software\\MimeBatch9Rpcss\\Host");
}

typedef struct HOST_MARK {
    DWORD Pid, Bits, Session;
    WCHAR Path[MAX_PATH];
} HOST_MARK;

static BOOL read_marker(HOST_MARK *mark)
{
    memset(mark, 0, sizeof(*mark));
    const WCHAR *path = L"Software\\MimeBatch9Rpcss\\Host";
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, path, 0, KEY_QUERY_VALUE, &key))
        return FALSE;
    RegCloseKey(key);
    if (!get_dword(HKEY_CURRENT_USER, path, L"Pid", &mark->Pid) ||
        !get_dword(HKEY_CURRENT_USER, path, L"Bits", &mark->Bits) ||
        !get_dword(HKEY_CURRENT_USER, path, L"Session", &mark->Session) ||
        !get_value(HKEY_CURRENT_USER, path, L"Path", mark->Path, RTL_NUMBER_OF(mark->Path)))
        return FALSE;
    return TRUE;
}

static BOOL wait_marker(HOST_MARK *mark, DWORD pid)
{
    for (ULONG i = 0; i < 10000; i++) {
        if (read_marker(mark) && (!pid || mark->Pid == pid))
            return TRUE;
        Sleep(1);
    }
    return FALSE;
}

static void kill_host(DWORD pid)
{
    if (!pid)
        return;
    HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    if (process) {
        TerminateProcess(process, 0);
        WaitForSingleObject(process, 5000);
        CloseHandle(process);
    }
}

static DWORD token_elevation(DWORD pid)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return (DWORD)-1;
    HANDLE token = nullptr;
    DWORD elevated = (DWORD)-1, returned = 0;
    if (NT_SUCCESS(NtOpenProcessToken(process, 0x0008, &token)) &&
        NT_SUCCESS(NtQueryInformationToken(token, 20, &elevated, sizeof(elevated), &returned))) {
        CloseHandle(token);
        CloseHandle(process);
        return elevated;
    }
    if (token)
        CloseHandle(token);
    CloseHandle(process);
    return (DWORD)-1;
}

/* ------------------------------------------------------------------ a local object for the running object table */

static LONG g_object_refs = 1;

static HRESULT STDMETHODCALLTYPE rot_object_query(IUnknown *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    if (!IsEqualIID(riid, &IID_IUnknown)) {
        *object = nullptr;
        return E_NOINTERFACE;
    }
    *object = This;
    InterlockedIncrement(&g_object_refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE rot_object_add_ref(IUnknown *This)
{
    return InterlockedIncrement(&g_object_refs);
}

static ULONG STDMETHODCALLTYPE rot_object_release(IUnknown *This)
{
    return InterlockedDecrement(&g_object_refs);
}

static const IUnknownVtbl g_rot_object_vtbl = {rot_object_query, rot_object_add_ref, rot_object_release};
static IUnknown g_rot_object = {&g_rot_object_vtbl};

/* ------------------------------------------------------------------ the runtime factory of the test */

typedef struct WINRT_INSTANCE {
    IInspectable Interface;
    LONG Refs;
    HSTRING Name;
} WINRT_INSTANCE;

typedef struct WINRT_FACTORY {
    IActivationFactory Interface;
    LONG Refs;
    HSTRING Name;
} WINRT_FACTORY;

static HRESULT STDMETHODCALLTYPE instance_query(IInspectable *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IInspectable)) {
        *object = nullptr;
        return E_NOINTERFACE;
    }
    *object = This;
    InterlockedIncrement(&((WINRT_INSTANCE *)This)->Refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE instance_add_ref(IInspectable *This)
{
    return InterlockedIncrement(&((WINRT_INSTANCE *)This)->Refs);
}

static ULONG STDMETHODCALLTYPE instance_release(IInspectable *This)
{
    WINRT_INSTANCE *instance = (WINRT_INSTANCE *)This;
    LONG refs = InterlockedDecrement(&instance->Refs);
    if (!refs) {
        WindowsDeleteString(instance->Name);
        HeapFree(GetProcessHeap(), 0, instance);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE instance_iids(IInspectable *This, ULONG *count, IID **iids)
{
    if (!count || !iids)
        return E_POINTER;
    *count = 0;
    *iids = nullptr;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE instance_name(IInspectable *This, HSTRING *name)
{
    if (!name)
        return E_POINTER;
    return WindowsDuplicateString(((WINRT_INSTANCE *)This)->Name, name);
}

static HRESULT STDMETHODCALLTYPE instance_trust(IInspectable *This, TrustLevel *level)
{
    if (!level)
        return E_POINTER;
    *level = BaseTrust;
    return S_OK;
}

static const IInspectableVtbl g_instance_vtbl = {instance_query, instance_add_ref, instance_release,
                                                 instance_iids,  instance_name,     instance_trust};

static HRESULT STDMETHODCALLTYPE factory_query(IActivationFactory *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    if (!IsEqualIID(riid, &IID_IUnknown) && !IsEqualIID(riid, &IID_IInspectable) &&
        !IsEqualIID(riid, &IID_IActivationFactory)) {
        *object = nullptr;
        return E_NOINTERFACE;
    }
    *object = This;
    InterlockedIncrement(&((WINRT_FACTORY *)This)->Refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE factory_add_ref(IActivationFactory *This)
{
    return InterlockedIncrement(&((WINRT_FACTORY *)This)->Refs);
}

static ULONG STDMETHODCALLTYPE factory_release(IActivationFactory *This)
{
    WINRT_FACTORY *factory = (WINRT_FACTORY *)This;
    LONG refs = InterlockedDecrement(&factory->Refs);
    if (!refs) {
        WindowsDeleteString(factory->Name);
        HeapFree(GetProcessHeap(), 0, factory);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE factory_iids(IActivationFactory *This, ULONG *count, IID **iids)
{
    if (!count || !iids)
        return E_POINTER;
    *count = 0;
    *iids = nullptr;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE factory_name(IActivationFactory *This, HSTRING *name)
{
    if (!name)
        return E_POINTER;
    return WindowsDuplicateString(((WINRT_FACTORY *)This)->Name, name);
}

static HRESULT STDMETHODCALLTYPE factory_trust(IActivationFactory *This, TrustLevel *level)
{
    if (!level)
        return E_POINTER;
    *level = BaseTrust;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE factory_activate(IActivationFactory *This, IInspectable **instance)
{
    if (!instance)
        return E_POINTER;
    *instance = nullptr;
    WINRT_FACTORY *factory = (WINRT_FACTORY *)This;
    WINRT_INSTANCE *made = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*made));
    if (!made)
        return E_OUTOFMEMORY;
    made->Interface.lpVtbl = &g_instance_vtbl;
    made->Refs = 1;
    UINT32 chars;
    const WCHAR *name = WindowsGetStringRawBuffer(factory->Name, &chars);
    WCHAR text[320];
    _snwprintf(text, RTL_NUMBER_OF(text), L"%ls@%lu", name, GetCurrentProcessId());
    HRESULT hr = WindowsCreateString(text, (UINT32)wcslen(text), &made->Name);
    if (FAILED(hr)) {
        HeapFree(GetProcessHeap(), 0, made);
        return hr;
    }
    *instance = &made->Interface;
    return S_OK;
}

static const IActivationFactoryVtbl g_factory_vtbl = {factory_query, factory_add_ref, factory_release,
                                                      factory_iids,  factory_name,    factory_trust,
                                                      factory_activate};

static HRESULT WINAPI get_factory(HSTRING class_id, IActivationFactory **factory)
{
    if (!factory)
        return E_POINTER;
    *factory = nullptr;
    WINRT_FACTORY *made = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*made));
    if (!made)
        return E_OUTOFMEMORY;
    made->Interface.lpVtbl = &g_factory_vtbl;
    made->Refs = 1;
    HRESULT hr = WindowsDuplicateString(class_id, &made->Name);
    if (FAILED(hr)) {
        HeapFree(GetProcessHeap(), 0, made);
        return hr;
    }
    *factory = &made->Interface;
    return S_OK;
}

/* ------------------------------------------------------------------ modes of the same program */

static void copy_first_arguments(const WCHAR **first, const WCHAR **second, const WCHAR **third, const WCHAR **fourth)
{
    const WCHAR *p = GetCommandLineW();
    const WCHAR *args[4] = {nullptr, nullptr, nullptr, nullptr};
    while (*p == L' ' || *p == L'\t')
        p++;
    if (*p == L'"') {
        p++;
        while (*p && *p != L'"')
            p++;
        if (*p == L'"')
            p++;
    } else {
        while (*p && *p != L' ' && *p != L'\t')
            p++;
    }
    for (ULONG i = 0; i < 4; i++) {
        while (*p == L' ' || *p == L'\t')
            p++;
        if (!*p)
            break;
        WCHAR *buffer = HeapAlloc(GetProcessHeap(), 0, 512 * sizeof(WCHAR));
        ULONG n = 0;
        if (*p == L'"') {
            p++;
            while (*p && *p != L'"' && n < 511)
                buffer[n++] = *p++;
            if (*p == L'"')
                p++;
        } else {
            while (*p && *p != L' ' && *p != L'\t' && n < 511)
                buffer[n++] = *p++;
        }
        buffer[n] = 0;
        args[i] = buffer;
    }
    if (first)
        *first = args[0];
    if (second)
        *second = args[1];
    if (third)
        *third = args[2];
    if (fourth)
        *fourth = args[3];
}

static int custom_surrogate(void)
{
    const WCHAR *clsid_text = nullptr;
    copy_first_arguments(&clsid_text, nullptr, nullptr, nullptr);
    if (!clsid_text)
        return 6;
    CLSID clsid;
    if (FAILED(CLSIDFromString(clsid_text, &clsid)))
        return 6;
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
        return 6;
    WCHAR path[256], dll[MAX_PATH];
    clsid_path(&clsid, path, L"\\InprocServer32");
    if (!get_value(HKEY_CURRENT_USER, path, nullptr, dll, RTL_NUMBER_OF(dll)) &&
        !get_value(HKEY_CLASSES_ROOT, path, nullptr, dll, RTL_NUMBER_OF(dll)))
        return 7;
    HMODULE module = LoadLibraryExW(dll, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module)
        return 7;
    LPFNGETCLASSOBJECT get = (LPFNGETCLASSOBJECT)(void *)GetProcAddress(module, "DllGetClassObject");
    IClassFactory *factory = nullptr;
    if (!get || FAILED(get(&clsid, &IID_IClassFactory, (void **)&factory)))
        return 7;
    DWORD cookie;
    if (FAILED(CoRegisterClassObject(&clsid, (IUnknown *)factory, CLSCTX_LOCAL_SERVER, REGCLS_MULTIPLEUSE, &cookie)))
        return 7;
    factory->lpVtbl->Release(factory);
    Sleep(30000);
    return 0;
}

static int rot_lookup_child(void)
{
    const WCHAR *name = nullptr;
    copy_first_arguments(nullptr, &name, nullptr, nullptr);
    if (!name || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
        return 1;
    IMoniker *moniker = nullptr;
    if (FAILED(CreateItemMoniker(L"!", name, &moniker)))
        return 1;
    IRunningObjectTable *table = nullptr;
    IUnknown *object = nullptr;
    HRESULT hr = GetRunningObjectTable(0, &table);
    if (SUCCEEDED(hr))
        hr = table->lpVtbl->GetObject(table, moniker, &object);
    if (object)
        object->lpVtbl->Release(object);
    if (table)
        table->lpVtbl->Release(table);
    moniker->lpVtbl->Release(moniker);
    return FAILED(hr) ? 1 : 0;
}

static int winrt_server(void)
{
    const WCHAR *class_name = nullptr, *ready_name = nullptr, *stop_name = nullptr;
    copy_first_arguments(nullptr, &class_name, &ready_name, &stop_name);
    if (!class_name || !ready_name || !stop_name || FAILED(RoInitialize(RO_INIT_MULTITHREADED)))
        return 51;
    HSTRING name = nullptr;
    if (FAILED(WindowsCreateString(class_name, (UINT32)wcslen(class_name), &name)))
        return 52;
    HANDLE ready = OpenEventW(EVENT_MODIFY_STATE_, FALSE, ready_name);
    HANDLE stop = OpenEventW(SYNCHRONIZE, FALSE, stop_name);
    if (!ready || !stop)
        return 53;
    RO_REGISTRATION_COOKIE cookie = nullptr;
    PFNGETACTIVATIONFACTORY factories[1] = {get_factory};
    HRESULT hr = RoRegisterActivationFactories(&name, factories, 1, &cookie);
    if (FAILED(hr)) {
        note("runtime registration", (LONG)hr);
        return 54;
    }
    SetEvent(ready);
    WaitForSingleObject(stop, 20000);
    RoRevokeActivationFactories(cookie);
    WindowsDeleteString(name);
    CloseHandle(ready);
    CloseHandle(stop);
    RoUninitialize();
    return 0;
}

/* ------------------------------------------------------------------ parent helpers */

static BOOL spawn_self(LPCWSTR arguments, PROCESS_INFORMATION *info)
{
    WCHAR image[MAX_PATH], line[2048];
    module_path(image);
    _snwprintf(line, RTL_NUMBER_OF(line), L"\"%ls\" %ls", image, arguments);
    STARTUPINFOW startup = {sizeof(startup)};
    return CreateProcessW(nullptr, line, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, info);
}

static int run_child(LPCWSTR arguments)
{
    PROCESS_INFORMATION info;
    if (!spawn_self(arguments, &info))
        return 255;
    WaitForSingleObject(info.hProcess, 20000);
    DWORD code = 255;
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return (int)code;
}

static ULONG hint_index(IMoniker *moniker, WCHAR *key, ULONG chars)
{
    CLSID clsid;
    if (FAILED(moniker->lpVtbl->GetClassID(moniker, &clsid)))
        return 0;
    WCHAR class_text[64];
    StringFromGUID2(&clsid, class_text, RTL_NUMBER_OF(class_text));
    IBindCtx *context = nullptr;
    LPOLESTR name = nullptr;
    if (FAILED(CreateBindCtx(0, &context)) ||
        FAILED(moniker->lpVtbl->GetDisplayName(moniker, context, nullptr, &name)))
        return 0;
    context->lpVtbl->Release(context);
    _snwprintf(key, chars, L"%ls|", class_text);
    ULONG at = (ULONG)wcslen(key);
    for (const WCHAR *p = name; *p && at + 1 < chars; p++)
        key[at++] = (WCHAR)towlower(*p);
    key[at] = 0;
    CoTaskMemFree(name);
    ULONG hash = 0;
    const BYTE *bytes = (const BYTE *)key;
    for (ULONG i = 0; i < at * sizeof(WCHAR); i++)
        hash = (bytes[i] ^ (3 * hash)) % 251;
    return hash;
}

static void build_properties(const WCHAR *name, BYTE *data, ULONG *size)
{
    ULONG bytes = (ULONG)wcslen(name) * sizeof(WCHAR);
    memset(data, 0, 72 + bytes);
    ULONG marker = 0x72657355, magic = 0x50746457;
    memcpy(data, &marker, sizeof(marker));
    memcpy(data + 64, &magic, sizeof(magic));
    memcpy(data + 68, &bytes, sizeof(bytes));
    memcpy(data + 72, name, bytes);
    *size = 72 + bytes;
}

/* ------------------------------------------------------------------ tests */

static const GUID g_app_default = {0x9b1c0001, 0x1000, 0x4000, {0x80, 0x01, 0x11, 0x22, 0x33, 0x44, 0x55, 0x01}};
static const GUID g_class_one = {0x9b1c0002, 0x1000, 0x4000, {0x80, 0x02, 0x11, 0x22, 0x33, 0x44, 0x55, 0x02}};
static const GUID g_class_two = {0x9b1c0003, 0x1000, 0x4000, {0x80, 0x03, 0x11, 0x22, 0x33, 0x44, 0x55, 0x03}};
static const GUID g_app_flag = {0x9b1c0004, 0x1000, 0x4000, {0x80, 0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x04}};
static const GUID g_class_flag = {0x9b1c0005, 0x1000, 0x4000, {0x80, 0x05, 0x11, 0x22, 0x33, 0x44, 0x55, 0x05}};
static const GUID g_app_custom = {0x9b1c0006, 0x1000, 0x4000, {0x80, 0x06, 0x11, 0x22, 0x33, 0x44, 0x55, 0x06}};
static const GUID g_class_custom = {0x9b1c0007, 0x1000, 0x4000, {0x80, 0x07, 0x11, 0x22, 0x33, 0x44, 0x55, 0x07}};
static const GUID g_app_interactive = {0x9b1c0008, 0x1000, 0x4000, {0x80, 0x08, 0x11, 0x22, 0x33, 0x44, 0x55, 0x08}};
static const GUID g_class_interactive = {0x9b1c0009, 0x1000, 0x4000, {0x80, 0x09, 0x11, 0x22, 0x33, 0x44, 0x55, 0x09}};

static void surrogate_tests(void)
{
    WCHAR dll[MAX_PATH], appid[64], key[256];
    fixture_path(dll);
    StringFromGUID2(&g_app_default, appid, RTL_NUMBER_OF(appid));
    BOOL registered = register_surrogate(&g_class_one, appid, dll, L"", FALSE) &&
                      register_surrogate(&g_class_two, appid, dll, L"", FALSE);
    check(registered, "register two classes of one DllSurrogate AppID");
    clear_marker();
    IClassFactory *factory = nullptr;
    HRESULT hr = CoGetClassObject(&g_class_one, CLSCTX_LOCAL_SERVER, nullptr, &IID_IClassFactory, (void **)&factory);
    check(SUCCEEDED(hr) && factory, "CoGetClassObject starts the default surrogate");
    HOST_MARK first = {};
    if (factory) {
        IUnknown *object = nullptr;
        hr = factory->lpVtbl->CreateInstance(factory, nullptr, &IID_IUnknown, (void **)&object);
        check(SUCCEEDED(hr) && object, "the surrogate factory creates an instance");
        if (object)
            object->lpVtbl->Release(object);
        factory->lpVtbl->Release(factory);
        check(wait_marker(&first, 0), "the host wrote its identity");
        check(contains_ci(first.Path, sizeof(void *) == 8 ? L"\\system32\\dllhost.exe" : L"\\syswow64\\dllhost.exe"),
              "the default surrogate is DllHost.exe of the class view");
        check(first.Bits == sizeof(void *) * 8, "DllHost has the caller's width");
        DWORD session = 0, own_session = 0;
        ProcessIdToSessionId(first.Pid, &session);
        ProcessIdToSessionId(GetCurrentProcessId(), &own_session);
        check(session == own_session && session == WTSGetActiveConsoleSessionId(),
              "DllHost runs in the caller's console session");
    }
    clear_marker();
    factory = nullptr;
    hr = CoGetClassObject(&g_class_two, CLSCTX_LOCAL_SERVER, nullptr, &IID_IClassFactory, (void **)&factory);
    check(SUCCEEDED(hr) && factory, "the second class of the AppID finds the running surrogate");
    if (factory) {
        IUnknown *object = nullptr;
        factory->lpVtbl->CreateInstance(factory, nullptr, &IID_IUnknown, (void **)&object);
        if (object)
            object->lpVtbl->Release(object);
        factory->lpVtbl->Release(factory);
        HOST_MARK second = {};
        if (wait_marker(&second, 0)) {
            check(second.Pid == first.Pid, "both classes are served by one surrogate process");
        } else {
            check(FALSE, "the second class host wrote its identity");
        }
    }
    kill_host(first.Pid);
    unregister_class(&g_class_one);
    unregister_class(&g_class_two);

    StringFromGUID2(&g_app_flag, appid, RTL_NUMBER_OF(appid));
    registered = register_surrogate(&g_class_flag, appid, dll, L"", FALSE);
    check(registered, "register a class for the explicit width flag");
    clear_marker();
    factory = nullptr;
    DWORD context = CLSCTX_LOCAL_SERVER | (sizeof(void *) == 8 ? CLSCTX_ACTIVATE_64_BIT_SERVER : CLSCTX_ACTIVATE_32_BIT_SERVER);
    hr = CoGetClassObject(&g_class_flag, context, nullptr, &IID_IClassFactory, (void **)&factory);
    check(SUCCEEDED(hr) && factory, "the explicit width flag starts DllHost");
    HOST_MARK flag = {};
    if (factory)
        factory->lpVtbl->Release(factory);
    check(wait_marker(&flag, 0) && flag.Bits == sizeof(void *) * 8, "the width flag selected the asked DllHost");
    kill_host(flag.Pid);
    unregister_class(&g_class_flag);

    WCHAR image[MAX_PATH];
    module_path(image);
    StringFromGUID2(&g_app_custom, appid, RTL_NUMBER_OF(appid));
    registered = register_surrogate(&g_class_custom, appid, dll, image, FALSE);
    check(registered, "register a class with a custom DllSurrogate");
    clear_marker();
    factory = nullptr;
    hr = CoGetClassObject(&g_class_custom, CLSCTX_LOCAL_SERVER, nullptr, &IID_IClassFactory, (void **)&factory);
    check(SUCCEEDED(hr) && factory, "the custom surrogate receives the activation");
    HOST_MARK custom = {};
    if (factory) {
        IUnknown *object = nullptr;
        factory->lpVtbl->CreateInstance(factory, nullptr, &IID_IUnknown, (void **)&object);
        if (object)
            object->lpVtbl->Release(object);
        factory->lpVtbl->Release(factory);
        check(wait_marker(&custom, 0) && custom.Pid != GetCurrentProcessId(),
              "the custom surrogate ran the class factory");
        check(wcsstr(custom.Path, L"batch9f-rpcss-contract") != nullptr,
              "the custom surrogate is the program DllSurrogate named");
    }
    kill_host(custom.Pid);
    unregister_class(&g_class_custom);

    StringFromGUID2(&g_app_interactive, appid, RTL_NUMBER_OF(appid));
    registered = register_surrogate(&g_class_interactive, appid, dll, L"", TRUE);
    check(registered, "register a DllSurrogate class that runs as Interactive User");
    clear_marker();
    factory = nullptr;
    hr = CoGetClassObject(&g_class_interactive, CLSCTX_LOCAL_SERVER, nullptr, &IID_IClassFactory, (void **)&factory);
    check(SUCCEEDED(hr) && factory, "the Interactive User class starts");
    HOST_MARK interactive = {};
    if (factory) {
        factory->lpVtbl->Release(factory);
        check(wait_marker(&interactive, 0), "the interactive surrogate wrote its identity");
        DWORD session = 0, own_session = 0;
        ProcessIdToSessionId(interactive.Pid, &session);
        ProcessIdToSessionId(GetCurrentProcessId(), &own_session);
        check(session == own_session && session == WTSGetActiveConsoleSessionId(),
              "the interactive surrogate holds the console session");
        DWORD own_elevation = token_elevation(GetCurrentProcessId());
        DWORD host_elevation = token_elevation(interactive.Pid);
        if (own_elevation == 1)
            check(host_elevation == 0, "the elevated caller's interactive surrogate is limited");
        else
            check(host_elevation == 0 && own_elevation == 0,
                  "the unelevated caller's interactive surrogate stays unelevated");
    }
    kill_host(interactive.Pid);
    unregister_class(&g_class_interactive);
}

static void rot_test(void)
{
    WCHAR name[128];
    _snwprintf(name, RTL_NUMBER_OF(name), L"batch9-rpcss-%lu", GetCurrentProcessId());
    IMoniker *moniker = nullptr;
    HRESULT hr = CreateItemMoniker(L"!", name, &moniker);
    check(SUCCEEDED(hr) && moniker, "create the item moniker of the hint test");
    if (!moniker)
        return;
    WCHAR key[512];
    ULONG index = hint_index(moniker, key, RTL_NUMBER_OF(key));
    check(index < 251, "the moniker comparison key hashes into the hint table");
    HANDLE hint_map = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Global\\RotHintTable");
    BYTE *hints = hint_map ? MapViewOfFile(hint_map, FILE_MAP_READ, 0, 0, 251) : nullptr;
    check(hints != nullptr, "rpcss owns the readable 251 byte RotHintTable");
    check(!OpenFileMappingW(FILE_MAP_WRITE, FALSE, L"Global\\RotHintTable"),
          "the RotHintTable is read only to programs");
    WCHAR lookup_args[256];
    _snwprintf(lookup_args, RTL_NUMBER_OF(lookup_args), L"--rot-lookup \"%ls\"", name);
    int before = run_child(lookup_args);
    check(before == 1, "an unregistered moniker is unavailable");
    IRunningObjectTable *table = nullptr;
    hr = GetRunningObjectTable(0, &table);
    DWORD cookie = 0;
    if (SUCCEEDED(hr) && hints) {
        check(hints[index] == 0, "the hint of an unregistered moniker is clear");
        hr = table->lpVtbl->Register(table, ROTFLAGS_REGISTRATIONKEEPSALIVE, &g_rot_object, moniker, &cookie);
        check(SUCCEEDED(hr), "register the object in the running object table");
        BOOL set = FALSE;
        for (ULONG i = 0; i < 2000 && !set; i++) {
            set = hints[index] != 0;
            if (!set)
                Sleep(1);
        }
        check(set, "rpcss set the hint of the registered moniker");
        check(run_child(lookup_args) == 0, "another process finds the registered object");
        if (cookie)
            table->lpVtbl->Revoke(table, cookie);
        check(hints[index] != 0, "revoking an object leaves its hint set");
        check(run_child(lookup_args) == 1,
              "another process cannot find the revoked object");
    }
    if (table)
        table->lpVtbl->Release(table);
    if (hints)
        UnmapViewOfFile(hints);
    if (hint_map)
        CloseHandle(hint_map);
    moniker->lpVtbl->Release(moniker);
}

static BOOL parse_pid_name(HSTRING name, DWORD *pid)
{
    UINT32 chars;
    const WCHAR *text = WindowsGetStringRawBuffer(name, &chars);
    for (UINT32 i = 0; i < chars; i++)
        if (text[i] == L'@') {
            ULONG value = 0;
            for (UINT32 j = i + 1; j < chars && text[j] >= L'0' && text[j] <= L'9'; j++)
                value = value * 10 + (ULONG)(text[j] - L'0');
            *pid = value;
            return value != 0;
        }
    return FALSE;
}

static void winrt_test(void)
{
    WCHAR class_name[128], ready_name[128], stop_name[128], args[512];
    _snwprintf(class_name, RTL_NUMBER_OF(class_name), L"Mime.Batch9.Remote.%lu", GetCurrentProcessId());
    _snwprintf(ready_name, RTL_NUMBER_OF(ready_name), L"Local\\MimeBatch9RpcssReady-%lu", GetCurrentProcessId());
    _snwprintf(stop_name, RTL_NUMBER_OF(stop_name), L"Local\\MimeBatch9RpcssStop-%lu", GetCurrentProcessId());
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, ready_name);
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, stop_name);
    check(ready && stop, "create the runtime activation handshake events");
    if (!ready || !stop)
        return;
    _snwprintf(args, RTL_NUMBER_OF(args), L"--winrt-server \"%ls\" \"%ls\" \"%ls\"", class_name, ready_name, stop_name);
    PROCESS_INFORMATION server;
    check(spawn_self(args, &server), "start the out of process runtime server");
    if (!server.hProcess)
        return;
    check(WaitForSingleObject(ready, 10000) == WAIT_OBJECT_0, "the runtime server registered its class");
    HSTRING name = nullptr;
    WindowsCreateString(class_name, (UINT32)wcslen(class_name), &name);
    IActivationFactory *factory = nullptr;
    HRESULT hr = RoGetActivationFactory(name, &IID_IActivationFactory, (void **)&factory);
    check(SUCCEEDED(hr) && factory, "RoGetActivationFactory reaches the registering process");
    if (factory) {
        IInspectable *instance = nullptr;
        hr = factory->lpVtbl->ActivateInstance(factory, &instance);
        check(SUCCEEDED(hr) && instance, "the remote activation factory creates an instance");
        if (instance) {
            HSTRING runtime_name = nullptr;
            hr = instance->lpVtbl->GetRuntimeClassName(instance, &runtime_name);
            DWORD pid = 0;
            check(SUCCEEDED(hr) && runtime_name && parse_pid_name(runtime_name, &pid) && pid == server.dwProcessId,
                  "the instance names the server process that made it");
            if (runtime_name)
                WindowsDeleteString(runtime_name);
            instance->lpVtbl->Release(instance);
        }
        factory->lpVtbl->Release(factory);
    }

    /* the raw activation property of combase 26300 drives the same class table lookup. */
    typedef HRESULT(WINAPI * FROM_PROPERTIES)(const BYTE *, ULONG, CLSID *);
    HMODULE ole32 = LoadLibraryW(L"ole32.dll");
    FROM_PROPERTIES from = ole32 ? (FROM_PROPERTIES)(void *)GetProcAddress(ole32, "OrpcRuntimeClassFromProperties") : nullptr;
    check(from != nullptr, "the activation property reader is exported");
    BYTE properties[1024];
    ULONG size = 0;
    build_properties(class_name, properties, &size);
    CLSID runtime_clsid = {};
    check(from && SUCCEEDED(from(properties, size, &runtime_clsid)),
          "a well formed activation property names the runtime class");
    IClassFactory *class_factory = nullptr;
    if (from) {
        hr = CoGetClassObject(&runtime_clsid, CLSCTX_LOCAL_SERVER, nullptr, &IID_IClassFactory, (void **)&class_factory);
        check(SUCCEEDED(hr) && class_factory, "the property's class id resolves to the server in the class table");
        if (class_factory)
            class_factory->lpVtbl->Release(class_factory);
    }
    BYTE bad[1024];
    memcpy(bad, properties, size);
    ULONG bad_marker = 0;
    memcpy(bad, &bad_marker, sizeof(bad_marker));
    check(from && from(bad, size, &runtime_clsid) == E_INVALIDARG, "a wrong user marshal marker is refused");
    memcpy(bad, properties, size);
    bad_marker = 0;
    memcpy(bad + 64, &bad_marker, sizeof(bad_marker));
    check(from && from(bad, size, &runtime_clsid) == E_INVALIDARG, "a wrong HSTRING wire magic is refused");
    check(from && from(properties, 71, &runtime_clsid) == E_INVALIDARG, "a short activation property is refused");
    check(from && from(properties, size - 2, &runtime_clsid) == E_INVALIDARG,
          "a truncated class name is refused");
    memcpy(bad, properties, size);
    ULONG odd = size - 72 - 1;
    memcpy(bad + 68, &odd, sizeof(odd));
    check(from && from(bad, size, &runtime_clsid) == E_INVALIDARG, "an odd class name size is refused");
    memcpy(bad, properties, size);
    ULONG none = 0;
    memcpy(bad + 68, &none, sizeof(none));
    check(from && from(bad, size, &runtime_clsid) == E_INVALIDARG, "an empty class name is refused");
    check(from && from(properties, size, nullptr) == E_INVALIDARG, "a missing result is refused");
    check(from && from(nullptr, size, &runtime_clsid) == E_INVALIDARG, "a missing property is refused");

    SetEvent(stop);
    WaitForSingleObject(server.hProcess, 10000);
    CloseHandle(server.hThread);
    CloseHandle(server.hProcess);
    factory = nullptr;
    hr = RoGetActivationFactory(name, &IID_IActivationFactory, (void **)&factory);
    check(hr == REGDB_E_CLASSNOTREG && !factory, "revoking the factories removes the class for other processes");

    /* a server that ends abruptly leaves no class behind. */
    ResetEvent(ready);
    ResetEvent(stop);
    _snwprintf(args, RTL_NUMBER_OF(args), L"--winrt-server \"%ls\" \"%ls\" \"%ls\"", class_name, ready_name, stop_name);
    check(spawn_self(args, &server), "start a second runtime server");
    if (server.hProcess) {
        DWORD ready_wait = WaitForSingleObject(ready, 10000);
        check(ready_wait == WAIT_OBJECT_0, "the second server registered its class");
        if (ready_wait != WAIT_OBJECT_0) {
            DWORD code = 0;
            if (WaitForSingleObject(server.hProcess, 1000) == WAIT_OBJECT_0)
                GetExitCodeProcess(server.hProcess, &code);
            note("second server exit", (LONG)code);
        }
        factory = nullptr;
        hr = RoGetActivationFactory(name, &IID_IActivationFactory, (void **)&factory);
        note("second activation", (LONG)hr);
        check(SUCCEEDED(hr) && factory, "the second registration activates before it ends");
        if (factory)
            factory->lpVtbl->Release(factory);
        TerminateProcess(server.hProcess, 77);
        WaitForSingleObject(server.hProcess, 5000);
        CloseHandle(server.hThread);
        CloseHandle(server.hProcess);
        Sleep(50);
        factory = nullptr;
        hr = RoGetActivationFactory(name, &IID_IActivationFactory, (void **)&factory);
        check(hr == REGDB_E_CLASSNOTREG && !factory, "the class of an ended server is not registered");
    }
    WindowsDeleteString(name);
    CloseHandle(ready);
    CloseHandle(stop);
}

void mainCRTStartup(void)
{
    const WCHAR *command = GetCommandLineW();
    if (contains_ci(command, L"-Embedding"))
        ExitProcess((UINT)custom_surrogate());
    if (contains_ci(command, L"--winrt-server"))
        ExitProcess((UINT)winrt_server());
    if (contains_ci(command, L"--rot-lookup"))
        ExitProcess((UINT)rot_lookup_child());

    HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
    check(SUCCEEDED(hr), "initialize the runtime and COM apartment");
    if (FAILED(hr))
        ExitProcess(1);
    surrogate_tests();
    rot_test();
    winrt_test();
    RoUninitialize();
    check(!failures, "BATCH9F RPCSS REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
