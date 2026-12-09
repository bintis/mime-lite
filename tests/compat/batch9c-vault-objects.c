#include <mime/win32/roapi.h>
#include <mime/win32/winbase.h>

static unsigned failures;
#define CALL(object, slot, type) ((type)(*(void ***)(object))[slot])
typedef HRESULT (STDMETHODCALLTYPE *GET_STRING)(void *, HSTRING *);
typedef HRESULT (STDMETHODCALLTYPE *PUT_STRING)(void *, HSTRING);
typedef HRESULT (STDMETHODCALLTYPE *GET_OBJECT)(void *, void **);
typedef HRESULT (STDMETHODCALLTYPE *GET_STATE)(void *, INT32 *);
typedef HRESULT (STDMETHODCALLTYPE *RETRIEVE)(void *);
typedef HRESULT (STDMETHODCALLTYPE *CREDENTIAL_FACTORY)(void *, HSTRING, HSTRING, HSTRING, void **);
typedef HRESULT (STDMETHODCALLTYPE *PROVIDER_FACTORY)(void *, HSTRING, HSTRING, void *, void **);
typedef HRESULT (STDMETHODCALLTYPE *ACCOUNT_FACTORY)(void *, void *, HSTRING, INT32, void **);

static const IID credential_factory = {0x54ef13a1, 0xbf26, 0x47b5, {0x97,0xdd,0xde,0x77,0x9b,0x7c,0xad,0x58}};
static const IID credential_iid = {0x6ab18989, 0xc720, 0x41a7, {0xa6,0xc1,0xfe,0xad,0xb3,0x63,0x29,0xa0}};
static const IID provider_factory = {0x1d767df1, 0xe1e1, 0x4b9a, {0xa7,0x74,0x5c,0x7c,0x7e,0x3b,0xf3,0x71}};
static const IID account_factory = {0xac9afb39, 0x1de9, 0x4e92, {0xb7,0x8f,0x05,0x81,0xa8,0x7f,0x6e,0x5c}};
static const IID map_iid = {0x1b0d3570, 0x0877, 0x5ec2, {0x8a,0x2c,0x3b,0x95,0x39,0x50,0x6a,0xca}};

static void check(BOOL ok, const char *message)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(output, message, lstrlenA(message), nullptr, nullptr);
    WriteFile(output, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static void release(void *pointer)
{
    IUnknown *object = pointer;
    if (object)
        object->lpVtbl->Release(object);
}

static HSTRING string(LPCWSTR text)
{
    HSTRING value = nullptr;
    WindowsCreateString(text, lstrlenW(text), &value);
    return value;
}

static void *factory(LPCWSTR class_name, const IID *iid, const char *message)
{
    HSTRING name = string(class_name);
    void *result = nullptr;
    check(RoGetActivationFactory(name, iid, &result) == S_OK && result, message);
    WindowsDeleteString(name);
    return result;
}

static void check_string(void *object, unsigned slot, LPCWSTR expected, const char *message)
{
    HSTRING value = nullptr;
    HRESULT hr = CALL(object, slot, GET_STRING)(object, &value);
    check(hr == S_OK && !lstrcmpW(WindowsGetStringRawBuffer(value, nullptr), expected), message);
    WindowsDeleteString(value);
}

static const IID iterable_iid = {0xfe2f3d47, 0x5d47, 0x5499, {0x83,0x74,0x43,0x0c,0x7c,0xda,0x02,0x04}};
static const IID observable_iid = {0x236aac9d, 0xfb12, 0x5c4d, {0xa4,0x1c,0x9e,0x44,0x5f,0xb4,0xd7,0xec}};
static const IID property_statics = {0x629bdbc8, 0xd932, 0x4ff4, {0x96,0xb9,0x8d,0x96,0xc5,0xc1,0xe8,0x58}};
static const IID account2_iid = {0x7b56d6f8, 0x990b, 0x4eb5, {0x94,0xa7,0x56,0x21,0xf3,0xa8,0xb8,0x24}};

typedef struct HANDLER HANDLER;
typedef struct HANDLER_VTABLE {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(HANDLER *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(HANDLER *);
    ULONG (STDMETHODCALLTYPE *Release)(HANDLER *);
    HRESULT (STDMETHODCALLTYPE *Invoke)(HANDLER *, void *, void *);
} HANDLER_VTABLE;
struct HANDLER {
    const HANDLER_VTABLE *Vtbl;
    ULONG Refs, Calls;
};

static ULONG STDMETHODCALLTYPE handler_addref(HANDLER *handler)
{
    return ++handler->Refs;
}

static ULONG STDMETHODCALLTYPE handler_release(HANDLER *handler)
{
    return --handler->Refs;
}

static HRESULT STDMETHODCALLTYPE handler_query(HANDLER *handler, REFIID iid, void **out)
{
    *out = nullptr;
    if (!IsEqualIID(iid, &IID_IUnknown))
        return E_NOINTERFACE;
    *out = handler;
    handler_addref(handler);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE handler_invoke(HANDLER *handler, void *sender, void *args)
{
    INT32 change = -1;
    check(sender && CALL(args, 6, GET_STATE)(args, &change) == S_OK && change == 1,
          "observable map sends the inserted change kind");
    check_string(args, 7, L"hidden", "observable map sends the changed key");
    handler->Calls++;
    return S_OK;
}

static const HANDLER_VTABLE handler_vtable = {handler_query, handler_addref, handler_release, handler_invoke};

static void check_store_extensions(IInspectable *store, void *map, HSTRING hidden)
{
    typedef HRESULT (STDMETHODCALLTYPE *BOX_BOOL)(void *, BOOLEAN, IInspectable **);
    typedef HRESULT (STDMETHODCALLTYPE *BOX_STRING)(void *, HSTRING, IInspectable **);
    typedef HRESULT (STDMETHODCALLTYPE *BOX_GUID)(void *, GUID, IInspectable **);
    typedef HRESULT (STDMETHODCALLTYPE *INSERT)(void *, HSTRING, IInspectable *, BOOLEAN *);
    typedef HRESULT (STDMETHODCALLTYPE *LOOKUP)(void *, HSTRING, IInspectable **);
    typedef HRESULT (STDMETHODCALLTYPE *HASKEY)(void *, HSTRING, BOOLEAN *);
    typedef HRESULT (STDMETHODCALLTYPE *GETVIEW)(void *, void **);
    typedef HRESULT (STDMETHODCALLTYPE *REMOVE)(void *, HSTRING);
    typedef HRESULT (STDMETHODCALLTYPE *SUBSCRIBE)(void *, HANDLER *, INT64 *);
    typedef HRESULT (STDMETHODCALLTYPE *UNSUBSCRIBE)(void *, INT64);
    typedef HRESULT (STDMETHODCALLTYPE *CLEAR)(void *);
    typedef HRESULT (STDMETHODCALLTYPE *SIZE)(void *, UINT32 *);
    void *values = factory(L"Windows.Foundation.PropertyValue", &property_statics, "activate PropertyValue statics");
    void *observable = nullptr, *iterable = nullptr, *iterator = nullptr, *pair = nullptr;
    IInspectable *box = nullptr, *str_box = nullptr, *guid_box = nullptr;
    check(store->lpVtbl->QueryInterface(store, &observable_iid, &observable) == S_OK && observable,
          "property store exposes IObservableMap");
    check(store->lpVtbl->QueryInterface(store, &iterable_iid, &iterable) == S_OK && iterable,
          "property store exposes IIterable");
    HANDLER handler = {&handler_vtable, 1, 0};
    INT64 token = 0;
    if (observable)
        check(CALL(observable, 6, SUBSCRIBE)(observable, &handler, &token) == S_OK && token,
              "subscribe to property store changes");
    if (values)
        check(CALL(values, 17, BOX_BOOL)(values, TRUE, &box) == S_OK && box, "box valid Boolean value");
    if (box) {
        BOOLEAN replaced = TRUE;
        check(CALL(map, 10, INSERT)(map, hidden, box, &replaced) == S_OK && !replaced, "insert valid property");
    }
    if (token) {
        check(handler.Calls == 1, "property store raised one synchronous event");
        check(CALL(observable, 7, UNSUBSCRIBE)(observable, token) == S_OK && handler.Refs == 1,
              "unsubscribe releases the handler");
    }
    /* Full 8381a750 property contract: application (String), applicationid (Guid), Lookup/HasKey/GetView/Remove */
    HSTRING app_key = string(L"application"), appid_key = string(L"applicationid"), app_val = string(L"mime-app");
    if (values) {
        check(CALL(values, 18, BOX_STRING)(values, app_val, &str_box) == S_OK && str_box, "box application String");
        static const GUID custom_guid = {0x11223344, 0x5566, 0x7788, {0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff,0x01}};
        check(CALL(values, 20, BOX_GUID)(values, custom_guid, &guid_box) == S_OK && guid_box, "box applicationid Guid");
    }
    if (str_box && guid_box && box) {
        BOOLEAN replaced = TRUE, has = FALSE;
        /* Type-mismatch negative tests for all 3 allowed keys */
        check(CALL(map, 10, INSERT)(map, app_key, box, &replaced) == E_INVALIDARG, "application rejects Boolean");
        check(CALL(map, 10, INSERT)(map, appid_key, str_box, &replaced) == E_INVALIDARG, "applicationid rejects String");
        check(CALL(map, 10, INSERT)(map, hidden, str_box, &replaced) == E_INVALIDARG, "hidden rejects String");
        /* Valid inserts for application and applicationid */
        check(CALL(map, 10, INSERT)(map, app_key, str_box, &replaced) == S_OK && !replaced, "insert application String");
        check(CALL(map, 10, INSERT)(map, appid_key, guid_box, &replaced) == S_OK && !replaced, "insert applicationid Guid");
        check(CALL(map, 10, INSERT)(map, app_key, str_box, &replaced) == S_OK && replaced, "replace application reports replaced=true");
        check(CALL(map, 8, HASKEY)(map, app_key, &has) == S_OK && has, "HasKey true for application");
        IInspectable *got = nullptr;
        check(CALL(map, 6, LOOKUP)(map, app_key, &got) == S_OK && got, "Lookup returns application value");
        release(got);
        void *view = nullptr;
        UINT32 vsz = 0;
        check(CALL(map, 9, GETVIEW)(map, &view) == S_OK && view, "GetView returns IMapView");
        if (view) {
            check(CALL(view, 7, SIZE)(view, &vsz) == S_OK && vsz == 3, "GetView sees all 3 properties");
            release(view);
        }
        check(CALL(map, 11, REMOVE)(map, app_key) == S_OK, "Remove application succeeds");
        has = TRUE;
        check(CALL(map, 8, HASKEY)(map, app_key, &has) == S_OK && !has, "HasKey false after Remove");
        check(CALL(map, 11, REMOVE)(map, appid_key) == S_OK, "Remove applicationid succeeds");
    }
    WindowsDeleteString(app_key);
    WindowsDeleteString(appid_key);
    WindowsDeleteString(app_val);
    release(str_box);
    release(guid_box);
    if (iterable) {
        check(CALL(iterable, 6, GET_OBJECT)(iterable, &iterator) == S_OK && iterator,
              "create iterator over property snapshot");
        check(CALL(map, 12, CLEAR)(map) == S_OK, "clear live property store");
        if (iterator) {
            check(CALL(iterator, 6, GET_OBJECT)(iterator, &pair) == S_OK && pair,
                  "iterator retains its entry after store clears");
            if (pair)
                check_string(pair, 6, L"hidden", "snapshot pair key round trips");
        }
    }
    release(pair);
    release(iterator);
    release(box);
    release(iterable);
    release(observable);
    release(values);
}

static void check_store(void)
{
    HSTRING name = string(L"Windows.Security.Credentials.PasswordCredentialPropertyStore");
    IInspectable *store = nullptr;
    check(RoActivateInstance(name, &store) == S_OK && store, "activate PasswordCredentialPropertyStore");
    WindowsDeleteString(name);
    if (!store)
        return;
    void *map = nullptr;
    check(store->lpVtbl->QueryInterface(store, &map_iid, &map) == S_OK && map, "property store exposes IMap");
    if (map) {
        typedef HRESULT (STDMETHODCALLTYPE *INSERT)(void *, HSTRING, IInspectable *, BOOLEAN *);
        typedef HRESULT (STDMETHODCALLTYPE *SIZE)(void *, UINT32 *);
        HSTRING bad = string(L"unknown-fixture-property");
        HSTRING hidden = string(L"hidden");
        BOOLEAN replaced = TRUE;
        UINT32 size = 1;
        check(CALL(map, 10, INSERT)(map, bad, nullptr, &replaced) == E_INVALIDARG,
              "property store rejects unknown keys");
        check(CALL(map, 10, INSERT)(map, hidden, nullptr, &replaced) == E_INVALIDARG,
              "property store rejects non-Boolean hidden value");
        check(CALL(map, 7, SIZE)(map, &size) == S_OK && !size, "invalid inserts preserve the empty store");
        check_store_extensions(store, map, hidden);
        WindowsDeleteString(hidden);
        WindowsDeleteString(bad);
        release(map);
    }
    release(store);
}

static void check_credential(void)
{
    const WCHAR class_name[] = L"Windows.Security.Credentials.PasswordCredential";
    void *f = factory(class_name, &credential_factory, "activate PasswordCredential factory");
    if (!f)
        return;
    HSTRING resource = string(L"mime-regression.invalid"), user = string(L"fixture-user");
    HSTRING password = string(L"fixture-password");
    void *credential = nullptr;
    check(CALL(f, 6, CREDENTIAL_FACTORY)(f, resource, user, nullptr, &credential) == E_INVALIDARG && !credential,
          "credential rejects an empty password");
    check(CALL(f, 6, CREDENTIAL_FACTORY)(f, resource, user, password, &credential) == S_OK && credential,
          "create a purely in-process credential");
    WindowsDeleteString(password);
    if (credential) {
        check_string(credential, 6, L"mime-regression.invalid", "resource round trips");
        check_string(credential, 8, L"fixture-user", "user name round trips");
        check_string(credential, 10, L"fixture-password", "credential owns a copy of the password");
        check(CALL(credential, 12, RETRIEVE)(credential) == S_OK, "an already loaded password is available");
        void *a = nullptr, *b = nullptr;
        check(CALL(credential, 13, GET_OBJECT)(credential, &a) == S_OK && a &&
              CALL(credential, 13, GET_OBJECT)(credential, &b) == S_OK && a == b, "credential retains its property set");
        release(a);
        release(b);
        release(credential);
    }
    HSTRING name = string(class_name);
    IInspectable *blank = nullptr;
    check(RoActivateInstance(name, &blank) == S_OK && blank, "activate an empty credential");
    if (blank) {
        credential = nullptr;
        check(blank->lpVtbl->QueryInterface(blank, &credential_iid, &credential) == S_OK && credential,
              "empty credential exposes IPasswordCredential");
        if (credential) {
            check(CALL(credential, 12, RETRIEVE)(credential) == E_INVALIDARG, "empty credential cannot retrieve");
            check(CALL(credential, 7, PUT_STRING)(credential, resource) == S_OK &&
                  CALL(credential, 9, PUT_STRING)(credential, user) == S_OK, "set resource and user name");
            check(CALL(credential, 12, RETRIEVE)(credential) == HRESULT_FROM_WIN32(ERROR_NOT_FOUND),
                  "named credential without a stored password reports not found");
            release(credential);
        }
        release(blank);
    }
    WindowsDeleteString(name);
    WindowsDeleteString(resource);
    WindowsDeleteString(user);
    release(f);
}

static void check_account(void)
{
    void *pf = factory(L"Windows.Security.Credentials.WebAccountProvider", &provider_factory, "activate provider factory");
    void *af = factory(L"Windows.Security.Credentials.WebAccount", &account_factory, "activate account factory");
    HSTRING id = string(L"fixture-provider"), user = string(L"fixture-account");
    void *provider = nullptr, *account = nullptr;
    if (pf) {
        check(CALL(pf, 6, PROVIDER_FACTORY)(pf, id, id, nullptr, nullptr) == E_POINTER, "provider requires an output");
        check(CALL(pf, 6, PROVIDER_FACTORY)(pf, id, id, nullptr, &provider) == S_OK && provider, "create provider");
    }
    if (provider)
        check_string(provider, 6, L"fixture-provider", "provider identifier round trips");
    if (provider && af) {
        check(CALL(af, 6, ACCOUNT_FACTORY)(af, provider, user, 1, &account) == S_OK && account, "create account");
        if (account) {
            INT32 state = 0;
            void *out = nullptr;
            check(CALL(account, 6, GET_OBJECT)(account, &out) == S_OK && out == provider, "account retains its provider");
            release(out);
            check_string(account, 7, L"fixture-account", "account name round trips");
            check(CALL(account, 8, GET_STATE)(account, &state) == S_OK && state == 1, "account state round trips");
            typedef HRESULT (STDMETHODCALLTYPE *SIZE)(void *, UINT32 *);
            IUnknown *base = account;
            void *version2 = nullptr, *properties = nullptr;
            check(base->lpVtbl->QueryInterface(base, &account2_iid, &version2) == S_OK && version2,
                  "account exposes IWebAccount2");
            if (version2) {
                check(CALL(version2, 7, GET_OBJECT)(version2, &properties) == S_OK && properties,
                      "account returns a properties view");
                if (properties) {
                    UINT32 count = 1;
                    check(CALL(properties, 7, SIZE)(properties, &count) == S_OK && !count,
                          "new account has an empty properties view");
                }
            }
            release(properties);
            release(version2);
        }
    }
    release(account);
    release(provider);
    release(af);
    release(pf);
    WindowsDeleteString(user);
    WindowsDeleteString(id);
}

void mainCRTStartup(void)
{
    check(SUCCEEDED(RoInitialize(RO_INIT_MULTITHREADED)), "initialize WinRT");
    check_credential();
    check_store();
    check_account();
    RoUninitialize();
    unsigned count = failures;
    check(!count, "BATCH9C VAULT OBJECTS REGRESSION PASS");
    ExitProcess(count != 0);
}
