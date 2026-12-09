/* PasswordVault persistence over the self-contained Vault implementation. */
#include <mime/win32/roapi.h>
#include <mime/win32/winbase.h>
#include <mime/ntapi.h>
#include <mime/ntrtlsec.h>

NTSYSCALLAPI NTSTATUS NTAPI NtDuplicateToken(HANDLE token, ACCESS_MASK access, POBJECT_ATTRIBUTES attributes,
                                             BOOLEAN effective_only, ULONG type, PHANDLE result);

static unsigned failures;
static HRESULT last_credential_create;
static const IID credential_factory = {0x54ef13a1, 0xbf26, 0x47b5, {0x97, 0xdd, 0xde, 0x77, 0x9b, 0x7c, 0xad, 0x58}};
static const IID vault_iid = {0x61fd2c0b, 0xc8d4, 0x48c1, {0xa5, 0x4f, 0xbc, 0x5a, 0x64, 0x20, 0x5a, 0xf2}};
static const IID view_iid = {0x4e6185ad, 0xa6df, 0x5428, {0xaf, 0xf5, 0x17, 0xe4, 0x5f, 0x3f, 0x47, 0x6f}};
static const IID iterable_iid = {0x0d224a66, 0xbad5, 0x5ad5, {0x9a, 0xde, 0x1e, 0x9f, 0x5a, 0x60, 0xfe, 0x73}};
static const IID map_iid = {0x1b0d3570, 0x0877, 0x5ec2, {0x8a, 0x2c, 0x3b, 0x95, 0x39, 0x50, 0x6a, 0xca}};
static const IID property_statics = {0x629bdbc8, 0xd932, 0x4ff4, {0x96, 0xb9, 0x8d, 0x96, 0xc5, 0xc1, 0xe8, 0x58}};
static const GUID ie_app_id = {0x4e3cb6d5, 0x2556, 0x4cd8, {0xa4, 0x8d, 0xc7, 0x55, 0xc7, 0x37, 0xcb, 0xa6}};

typedef HRESULT(STDMETHODCALLTYPE *CREATE)(void *, HSTRING, HSTRING, HSTRING, void **);
typedef HRESULT(STDMETHODCALLTYPE *GET_STRING)(void *, HSTRING *);
typedef HRESULT(STDMETHODCALLTYPE *PUT_STRING)(void *, HSTRING);
typedef HRESULT(STDMETHODCALLTYPE *GET_OBJECT)(void *, void **);
typedef HRESULT(STDMETHODCALLTYPE *GET_LIST)(void *, void **);
typedef HRESULT(STDMETHODCALLTYPE *VAULT_METHOD)(void *, void *);
typedef HRESULT(STDMETHODCALLTYPE *VAULT_RETRIEVE)(void *, HSTRING, HSTRING, void **);
typedef HRESULT(STDMETHODCALLTYPE *VAULT_ONE)(void *, HSTRING, void **);
typedef HRESULT(STDMETHODCALLTYPE *VIEW_GET_AT)(void *, UINT32, void **);
typedef HRESULT(STDMETHODCALLTYPE *VIEW_SIZE)(void *, UINT32 *);
typedef HRESULT(STDMETHODCALLTYPE *ITER_GET)(void *, UINT32, void **, UINT32 *);
typedef HRESULT(STDMETHODCALLTYPE *ITER_NEXT)(void *, BOOLEAN *);
typedef HRESULT(STDMETHODCALLTYPE *ITER_HAS)(void *, BOOLEAN *);
typedef HRESULT(STDMETHODCALLTYPE *RETRIEVE_PASSWORD)(void *);
typedef HRESULT(STDMETHODCALLTYPE *INSERT)(void *, HSTRING, void *, BOOLEAN *);
typedef HRESULT(STDMETHODCALLTYPE *LOOKUP)(void *, HSTRING, void **);
typedef HRESULT(STDMETHODCALLTYPE *BOX_STRING)(void *, HSTRING, void **);
typedef HRESULT(STDMETHODCALLTYPE *BOX_GUID)(void *, GUID, void **);
typedef HRESULT(STDMETHODCALLTYPE *BOX_BOOL)(void *, BOOLEAN, void **);
typedef HRESULT(STDMETHODCALLTYPE *PV_STRING)(void *, HSTRING *);
typedef HRESULT(STDMETHODCALLTYPE *PV_GUID)(void *, GUID *);
typedef HRESULT(STDMETHODCALLTYPE *PV_BOOL)(void *, BOOLEAN *);

#define CALL(object, slot, type) ((type)((*(void ***)(object))[slot]))

static void check(BOOL ok, const char *message)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(output, message, lstrlenA(message), nullptr, nullptr);
    WriteFile(output, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static HSTRING string(LPCWSTR text)
{
    HSTRING value = nullptr;
    WindowsCreateString(text, lstrlenW(text), &value);
    return value;
}

static void release(void *object)
{
    if (object)
        ((IUnknown *)object)->lpVtbl->Release(object);
}

static void *factory(LPCWSTR name, const IID *iid)
{
    HSTRING text = string(name);
    void *result = nullptr;
    HRESULT hr = RoGetActivationFactory(text, iid, &result);
    WindowsDeleteString(text);
    return SUCCEEDED(hr) ? result : nullptr;
}

static void *credential(void *credential_factory, LPCWSTR resource, LPCWSTR user, LPCWSTR password)
{
    HSTRING r = string(resource), u = string(user), p = string(password);
    void *out = nullptr;
    HRESULT hr = CALL(credential_factory, 6, CREATE)(credential_factory, r, u, p, &out);
    last_credential_create = hr;
    WindowsDeleteString(r);
    WindowsDeleteString(u);
    WindowsDeleteString(p);
    return SUCCEEDED(hr) ? out : nullptr;
}

static BOOL text_is(void *object, UINT32 slot, LPCWSTR expected)
{
    HSTRING value = nullptr;
    HRESULT hr = CALL(object, slot, GET_STRING)(object, &value);
    BOOL ok = SUCCEEDED(hr) && value && !lstrcmpW(WindowsGetStringRawBuffer(value, nullptr), expected);
    WindowsDeleteString(value);
    return ok;
}

static void *vault(void **iface)
{
    HSTRING name = string(L"Windows.Security.Credentials.PasswordVault");
    IInspectable *object = nullptr;
    HRESULT hr = RoActivateInstance(name, &object);
    WindowsDeleteString(name);
    if (FAILED(hr) || !object) {
        *iface = nullptr;
        return nullptr;
    }
    void *out = nullptr;
    hr = object->lpVtbl->QueryInterface(object, &vault_iid, &out);
    release(object);
    *iface = out;
    return out;
}

static HRESULT add(void *v, void *f, LPCWSTR resource, LPCWSTR user, LPCWSTR password)
{
    void *c = credential(f, resource, user, password);
    check(c != nullptr, "create credential for add");
    HRESULT hr = c ? CALL(v, 6, VAULT_METHOD)(v, c) : last_credential_create;
    release(c);
    return hr;
}

static void result(const char *name, HRESULT hr)
{
    char text[96];
    lstrcpyA(text, name);
    lstrcatA(text, " hr=0x");
    int length = lstrlenA(text);
    for (int i = 0; i < 8; i++) {
        unsigned value = ((unsigned)hr >> (i * 4)) & 15;
        text[length++] = value < 10 ? (char)('0' + value) : (char)('a' + value - 10);
    }
    text[length] = 0;
    check(SUCCEEDED(hr), text);
}

static void remove_item(void *v, void *f, LPCWSTR resource, LPCWSTR user)
{
    void *c = credential(f, resource, user, L"unused");
    if (c) {
        CALL(v, 7, VAULT_METHOD)(v, c);
        release(c);
    }
}

static BOOL retrieve_has(void *v, LPCWSTR resource, LPCWSTR user, LPCWSTR password)
{
    HSTRING r = string(resource), u = string(user);
    void *c = nullptr;
    BOOL ok = SUCCEEDED(CALL(v, 8, VAULT_RETRIEVE)(v, r, u, &c)) && c && text_is(c, 10, password);
    WindowsDeleteString(r);
    WindowsDeleteString(u);
    release(c);
    return ok;
}

static BOOL view_one(void *view, LPCWSTR user)
{
    UINT32 size = 0;
    void *c = nullptr;
    BOOL ok = SUCCEEDED(CALL(view, 7, VIEW_SIZE)(view, &size)) && size == 1 &&
              SUCCEEDED(CALL(view, 6, VIEW_GET_AT)(view, 0, &c)) && c && text_is(c, 8, user);
    release(c);
    return ok;
}

static BOOL find_one(void *v, LPCWSTR text, BOOL by_resource, LPCWSTR user)
{
    HSTRING value = string(text);
    void *view = nullptr;
    HRESULT hr = by_resource ? CALL(v, 9, VAULT_ONE)(v, value, &view) : CALL(v, 10, VAULT_ONE)(v, value, &view);
    BOOL ok = SUCCEEDED(hr) && view && view_one(view, user);
    WindowsDeleteString(value);
    release(view);
    return ok;
}

static BOOL enumerate_has(void *v, LPCWSTR user)
{
    void *view = nullptr, *iterable = nullptr, *iterator = nullptr, *item = nullptr;
    BOOL found = FALSE;
    HRESULT hr = CALL(v, 11, GET_LIST)(v, &view);
    if (SUCCEEDED(hr) && view)
        hr = ((IUnknown *)view)->lpVtbl->QueryInterface((IUnknown *)view, &iterable_iid, &iterable);
    if (SUCCEEDED(hr) && iterable)
        hr = CALL(iterable, 6, GET_OBJECT)(iterable, &iterator);
    while (SUCCEEDED(hr) && iterator) {
        BOOLEAN has = FALSE;
        if (FAILED(CALL(iterator, 7, ITER_HAS)(iterator, &has)) || !has)
            break;
        if (FAILED(CALL(iterator, 6, GET_OBJECT)(iterator, &item)) || !item)
            break;
        if (text_is(item, 8, user))
            found = TRUE;
        release(item);
        item = nullptr;
        BOOLEAN more = FALSE;
        CALL(iterator, 8, ITER_NEXT)(iterator, &more);
        if (!more)
            break;
    }
    release(item);
    release(iterator);
    release(iterable);
    release(view);
    return found;
}

static BOOL verify_child(LPCWSTR resource, LPCWSTR user, LPCWSTR password)
{
    void *iface = nullptr, *v = vault(&iface), *f = factory(L"Windows.Security.Credentials.PasswordCredential",
                                                            &credential_factory);
    BOOL ok = v && f && retrieve_has(v, resource, user, password);
    release(v);
    release(f);
    return ok;
}

static BOOL spawn_verify(void)
{
    WCHAR path[MAX_PATH], command[MAX_PATH + 260];
    if (!GetModuleFileNameW(nullptr, path, RTL_NUMBER_OF(path)))
        return FALSE;
    lstrcpyW(command, L"\"");
    lstrcatW(command, path);
    lstrcatW(command, L"\" verify");
    STARTUPINFOW startup = {sizeof(startup)};
    PROCESS_INFORMATION process = {};
    if (!CreateProcessW(path, command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
        return FALSE;
    DWORD wait = WaitForSingleObject(process.hProcess, 10000);
    DWORD code = 1;
    if (wait == WAIT_OBJECT_0)
        GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return wait == WAIT_OBJECT_0 && code == 0;
}

static BOOL has_word(LPCWSTR command, LPCWSTR word)
{
    for (LPCWSTR p = command; *p; p++) {
        LPCWSTR a = p, b = word;
        while (*a && *b && *a == *b)
            a++, b++;
        if (!*b)
            return TRUE;
    }
    return FALSE;
}

static void *property_values(void)
{
    return factory(L"Windows.Foundation.PropertyValue", &property_statics);
}

static BOOL set_property(void *credential_object, LPCWSTR key, IInspectable *value)
{
    void *store = nullptr, *map = nullptr;
    HRESULT hr = CALL(credential_object, 13, GET_OBJECT)(credential_object, &store);
    if (SUCCEEDED(hr) && store)
        hr = ((IUnknown *)store)->lpVtbl->QueryInterface((IUnknown *)store, &map_iid, &map);
    HSTRING name = string(key);
    BOOLEAN replaced = FALSE;
    if (SUCCEEDED(hr) && map)
        hr = CALL(map, 10, INSERT)(map, name, value, &replaced);
    WindowsDeleteString(name);
    release(map);
    release(store);
    return SUCCEEDED(hr);
}

static BOOL set_attribute(void *credential_object, LPCWSTR key, LPCWSTR text)
{
    BOOL ok = FALSE;
    void *values = property_values();
    if (values) {
        HSTRING value = string(text);
        void *boxed = nullptr;
        if (SUCCEEDED(CALL(values, 18, BOX_STRING)(values, value, &boxed)) && boxed)
            ok = set_property(credential_object, key, boxed);
        release(boxed);
        WindowsDeleteString(value);
        release(values);
    }
    return ok;
}

static BOOL set_attribute_guid(void *credential_object, LPCWSTR key, const GUID *guid)
{
    BOOL ok = FALSE;
    void *values = property_values();
    if (values) {
        void *boxed = nullptr;
        if (SUCCEEDED(CALL(values, 20, BOX_GUID)(values, *guid, &boxed)) && boxed)
            ok = set_property(credential_object, key, boxed);
        release(boxed);
        release(values);
    }
    return ok;
}

static BOOL set_attribute_bool(void *credential_object, LPCWSTR key, BOOLEAN value)
{
    BOOL ok = FALSE;
    void *values = property_values();
    if (values) {
        void *boxed = nullptr;
        if (SUCCEEDED(CALL(values, 17, BOX_BOOL)(values, value, &boxed)) && boxed)
            ok = set_property(credential_object, key, boxed);
        release(boxed);
        release(values);
    }
    return ok;
}

static void *property_of(void *credential_object, LPCWSTR key)
{
    void *store = nullptr, *map = nullptr, *value = nullptr;
    HRESULT hr = CALL(credential_object, 13, GET_OBJECT)(credential_object, &store);
    if (SUCCEEDED(hr) && store)
        hr = ((IUnknown *)store)->lpVtbl->QueryInterface((IUnknown *)store, &map_iid, &map);
    HSTRING name = string(key);
    if (SUCCEEDED(hr) && map)
        CALL(map, 6, LOOKUP)(map, name, &value);
    WindowsDeleteString(name);
    release(map);
    release(store);
    return value;
}

static BOOL attribute_roundtrip(void *v, void *f)
{
    static const WCHAR resource[] = L"mime-batch9c-attribute-vault";
    static const WCHAR user[] = L"attribute-user";
    static const WCHAR password[] = L"attribute-secret";
    static const WCHAR application[] = L"mime-attribute-app";
    remove_item(v, f, resource, user);
    void *c = credential(f, resource, user, password);
    BOOL ok = c && set_attribute(c, L"application", application) &&
              set_attribute_guid(c, L"applicationid", &ie_app_id) && set_attribute_bool(c, L"hidden", TRUE);
    if (ok)
        ok = SUCCEEDED(CALL(v, 6, VAULT_METHOD)(v, c));
    release(c);
    if (!ok)
        return FALSE;
    HSTRING r = string(resource), u = string(user);
    void *read = nullptr;
    ok = SUCCEEDED(CALL(v, 8, VAULT_RETRIEVE)(v, r, u, &read)) && read && text_is(read, 10, password);
    WindowsDeleteString(r);
    WindowsDeleteString(u);
    if (ok) {
        void *application_value = property_of(read, L"application");
        void *id_value = property_of(read, L"applicationid");
        void *hidden_value = property_of(read, L"hidden");
        HSTRING text = nullptr;
        GUID id = {};
        BOOLEAN hidden = FALSE;
        ok = application_value && SUCCEEDED(CALL(application_value, 19, PV_STRING)(application_value, &text)) &&
             text && !lstrcmpW(WindowsGetStringRawBuffer(text, nullptr), application) &&
             id_value && SUCCEEDED(CALL(id_value, 20, PV_GUID)(id_value, &id)) && IsEqualGUID(&id, &ie_app_id) &&
             hidden_value && SUCCEEDED(CALL(hidden_value, 18, PV_BOOL)(hidden_value, &hidden)) && hidden;
        WindowsDeleteString(text);
        release(application_value);
        release(id_value);
        release(hidden_value);
    }
    release(read);
    remove_item(v, f, resource, user);
    return ok;
}

static BOOL vault_file(WCHAR *path, DWORD capacity)
{
    WCHAR root[MAX_PATH];
    DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", root, RTL_NUMBER_OF(root));
    return length && length < RTL_NUMBER_OF(root) &&
           _snwprintf(path, capacity, L"%ls\\Microsoft\\Vault\\4bf4c442-9b8a-41a0-b380-dd4a704ddb28\\Policy.vpol", root) >= 0;
}

static BOOL corrupt_store_is_rejected(void *v)
{
    static const WCHAR resource[] = L"mime-batch9c-password-vault";
    static const WCHAR user[] = L"fixture@mime.invalid";
    static const WCHAR password[] = L"fixture-secret";
    WCHAR path[MAX_PATH];
    if (!vault_file(path, RTL_NUMBER_OF(path)))
        return FALSE;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return FALSE;
    LARGE_INTEGER length;
    if (!GetFileSizeEx(file, &length) || length.QuadPart < 16 || length.QuadPart > 0x100000) {
        CloseHandle(file);
        return FALSE;
    }
    DWORD size = (DWORD)length.QuadPart;
    BYTE *saved = HeapAlloc(GetProcessHeap(), 0, size);
    DWORD got = 0;
    BOOL ok = saved && ReadFile(file, saved, size, &got, nullptr) && got == size;
    CloseHandle(file);
    if (!ok) {
        HeapFree(GetProcessHeap(), 0, saved);
        return FALSE;
    }
    file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    BYTE corrupt[16];
    memset(corrupt, 0xA5, sizeof(corrupt));
    DWORD written = 0;
    ok = file != INVALID_HANDLE_VALUE && WriteFile(file, corrupt, sizeof(corrupt), &written, nullptr) &&
         written == sizeof(corrupt);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    BOOL rejected = ok && !retrieve_has(v, resource, user, password);
    file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    ok = file != INVALID_HANDLE_VALUE && SetFilePointer(file, 0, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
         WriteFile(file, saved, size, &written, nullptr) && written == size && SetEndOfFile(file);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);
    HeapFree(GetProcessHeap(), 0, saved);
    return rejected && ok && retrieve_has(v, resource, user, password);
}

static BOOL size_limits(void *v, void *f)
{
    static const WCHAR resource[] = L"mime-batch9c-size-vault";
    static const WCHAR user[] = L"size-user";
    WCHAR *huge = HeapAlloc(GetProcessHeap(), 0, (525000 + 1) * sizeof(WCHAR));
    WCHAR *large = HeapAlloc(GetProcessHeap(), 0, (500000 + 1) * sizeof(WCHAR));
    if (!huge || !large)
        return FALSE;
    for (int i = 0; i < 525000; i++)
        huge[i] = L'x';
    huge[525000] = 0;
    for (int i = 0; i < 500000; i++)
        large[i] = L'y';
    large[500000] = 0;
    remove_item(v, f, resource, user);
    HRESULT refused = add(v, f, resource, user, huge);
    BOOL ok = FAILED(refused);
    remove_item(v, f, resource, user);
    ok = ok && SUCCEEDED(add(v, f, resource, user, large)) && retrieve_has(v, resource, user, large);
    remove_item(v, f, resource, user);
    HeapFree(GetProcessHeap(), 0, large);
    HeapFree(GetProcessHeap(), 0, huge);
    return ok;
}

static BOOL service_endpoint(void *v)
{
    HANDLE pipe = CreateFileW(L"\\\\.\\pipe\\lrpc-Vault", 0x12019b, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE)
        return FALSE;
    ULONG pid = 0, authority = 0;
    IO_STATUS_BLOCK io = {};
    static const char attribute[] = "MimeAuthorityId";
    BOOL ok = GetNamedPipeServerProcessId(pipe, &pid) && pid && pid != GetCurrentProcessId() &&
        NtFsControlFile(pipe, nullptr, nullptr, nullptr, &io, 0x00110030, (void *)attribute, sizeof(attribute),
                        &authority, sizeof(authority)) >= 0 && authority == 2;
    CloseHandle(pipe);
    return ok;
}

static void package_sid(BYTE *sid, DWORD seed)
{
    memset(sid, 0, 8 + 8 * 4);
    sid[0] = SID_REVISION;
    sid[1] = 8;
    sid[7] = 15;
    DWORD *sub = (DWORD *)(sid + 8);
    sub[0] = 2;
    for (DWORD i = 1; i < 8; i++)
        sub[i] = seed + i;
}

static HANDLE lowbox_token(BYTE *sid)
{
    HANDLE base = nullptr, token = nullptr, impersonation = nullptr;
    if (!NT_SUCCESS(NtOpenProcessToken(NtCurrentProcess(), 0x000F01FF, &base)))
        return nullptr;
    NTSTATUS status = NtCreateLowBoxToken(&token, base, 0x000F01FF, nullptr, sid, 0, nullptr, 0, nullptr);
    NtClose(base);
    if (NT_SUCCESS(status)) {
        struct {
            ULONG Length;
            ULONG ImpersonationLevel;
            UCHAR ContextTrackingMode;
            UCHAR EffectiveOnly;
        } qos = {12, 2 /* SecurityImpersonation */, 0, FALSE};
        OBJECT_ATTRIBUTES attributes = {sizeof(attributes), nullptr, nullptr, 0, nullptr, (PVOID)&qos};
        status = NtDuplicateToken(token, 0x000F01FF, &attributes, FALSE, 2 /* TokenImpersonation */,
                                  &impersonation);
    }
    if (token)
        NtClose(token);
    return NT_SUCCESS(status) ? impersonation : nullptr;
}

static BOOL impersonate(HANDLE token)
{
    return NT_SUCCESS(NtSetInformationThread(NtCurrentThread(), ThreadImpersonationToken, &token, sizeof(token)));
}

static BOOL revert_identity(void)
{
    HANDLE none = nullptr;
    return NT_SUCCESS(NtSetInformationThread(NtCurrentThread(), ThreadImpersonationToken, &none, sizeof(none)));
}

static BOOL appcontainer_isolation(void *v, void *f)
{
    static const WCHAR desktop[] = L"mime-appcontainer-desktop";
    static const WCHAR package_a[] = L"mime-appcontainer-a";
    static const WCHAR package_b[] = L"mime-appcontainer-b";
    static const WCHAR user[] = L"appcontainer-user";
    static const WCHAR password[] = L"appcontainer-secret";
    remove_item(v, f, desktop, user);
    remove_item(v, f, package_a, user);
    remove_item(v, f, package_b, user);
    BOOL ok = SUCCEEDED(add(v, f, desktop, user, password));
    BYTE sid_a[8 + 8 * 4], sid_b[8 + 8 * 4];
    package_sid(sid_a, 10);
    package_sid(sid_b, 20);
    HANDLE a = lowbox_token(sid_a), b = lowbox_token(sid_b);
    check(a && b, "create two app container tokens");
    ok = ok && a && b;
    if (a) {
        check(impersonate(a), "impersonate package A");
        HSTRING property_set = string(L"Windows.Foundation.Collections.PropertySet");
        IInspectable *activated = nullptr;
        HRESULT activation = RoActivateInstance(property_set, &activated);
        result("package A PropertySet", activation);
        WindowsDeleteString(property_set);
        release(activated);
        HRESULT added = add(v, f, package_a, user, password);
        if (FAILED(added))
            result("package A add", added);
        check(SUCCEEDED(added), "package A adds its own item");
        check(retrieve_has(v, package_a, user, password), "package A reads its own item");
        check(!retrieve_has(v, desktop, user, password), "package A cannot read a desktop item");
        ok = ok && SUCCEEDED(added) && retrieve_has(v, package_a, user, password) &&
             !retrieve_has(v, desktop, user, password);
        revert_identity();
    }
    if (b) {
        check(impersonate(b), "impersonate package B");
        HRESULT added = add(v, f, package_b, user, password);
        if (FAILED(added))
            result("package B add", added);
        check(SUCCEEDED(added), "package B adds its own item");
        check(retrieve_has(v, package_b, user, password), "package B reads its own item");
        check(!retrieve_has(v, package_a, user, password), "package B cannot read package A's item");
        ok = ok && SUCCEEDED(added) && retrieve_has(v, package_b, user, password) &&
             !retrieve_has(v, package_a, user, password);
        revert_identity();
    }
    /* A desktop request without PackageSid addresses the desktop namespace. */
    ok = ok && retrieve_has(v, desktop, user, password) && !retrieve_has(v, package_a, user, password) &&
         !retrieve_has(v, package_b, user, password);
    if (a) {
        void *credential_object = credential(f, package_b, user, L"unused");
        ok = ok && impersonate(a) && credential_object &&
             FAILED(CALL(v, 7, VAULT_METHOD)(v, credential_object));
        release(credential_object);
        revert_identity();
        NtClose(a);
    }
    if (b)
        NtClose(b);
    remove_item(v, f, desktop, user);
    remove_item(v, f, package_a, user);
    remove_item(v, f, package_b, user);
    return ok;
}

void mainCRTStartup(void)
{
    static const WCHAR resource[] = L"mime-batch9c-password-vault";
    static const WCHAR user[] = L"fixture@mime.invalid";
    static const WCHAR password[] = L"fixture-secret";
    if (has_word(GetCommandLineW(), L" verify"))
        ExitProcess(verify_child(resource, user, password) ? 0 : 1);
    check(SUCCEEDED(RoInitialize(RO_INIT_MULTITHREADED)), "initialize WinRT");
    void *iface = nullptr, *v = vault(&iface), *f = factory(L"Windows.Security.Credentials.PasswordCredential",
                                                            &credential_factory);
    check(v && f, "activate PasswordVault and credential factory");
    if (has_word(GetCommandLineW(), L" legacy-seed")) {
        HRESULT hr = v && f ? add(v, f, resource, user, password) : E_FAIL;
        check(SUCCEEDED(hr), "legacy seed write");
        check(!failures, "BATCH9C PASSWORD VAULT REGRESSION PASS");
        ExitProcess(failures ? 1 : 0);
    }
    if (has_word(GetCommandLineW(), L" legacy-read")) {
        check(v && f && retrieve_has(v, resource, user, password), "legacy ciphertext imports into authority vault");
        if (v && f) remove_item(v, f, resource, user);
        check(v && !retrieve_has(v, resource, user, password), "removed migrated item is not resurrected");
        check(!failures, "BATCH9C PASSWORD VAULT REGRESSION PASS");
        ExitProcess(failures ? 1 : 0);
    }
    if (has_word(GetCommandLineW(), L" legacy-removed")) {
        check(v && !retrieve_has(v, resource, user, password), "migration marker prevents revival after restart");
        check(!failures, "BATCH9C PASSWORD VAULT REGRESSION PASS");
        ExitProcess(failures ? 1 : 0);
    }
    if (v && f) {
        remove_item(v, f, resource, user);
        result("add a credential", add(v, f, resource, user, password));
        check(retrieve_has(v, resource, user, password), "retrieve returns the stored password");
        check(find_one(v, resource, TRUE, user), "find by resource");
        check(find_one(v, user, FALSE, user), "find by user");
        check(enumerate_has(v, user), "retrieve all includes the item");
        check(spawn_verify(), "another process retrieves the persisted item");
        check(attribute_roundtrip(v, f), "application, application id and hidden survive a vault round trip");
        check(size_limits(v, f), "the sealed file stays below one MiB and refuses an oversized item");
        check(corrupt_store_is_rejected(v), "a corrupted vault file is rejected and can be restored");
        check(appcontainer_isolation(v, f), "app containers see only their own package items");
        check(service_endpoint(v), "Vault RPC endpoint belongs to the kernel-verified LSASS authority");
        remove_item(v, f, resource, user);
        check(!retrieve_has(v, resource, user, password), "removed item is not found");
    }
    release(v);
    release(f);
    RoUninitialize();
    check(!failures, "BATCH9C PASSWORD VAULT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
