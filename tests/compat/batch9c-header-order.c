#include <mime/win32/roapi.h>
#include <mime/win32/winrt_async.h>
#include <mime/win32/winbase.h>
static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
#define FN(p, n, T) ((T)((*(void ***)(p))[n]))
typedef HRESULT(STDMETHODCALLTYPE *GET)(void *, void **);
typedef HRESULT(STDMETHODCALLTYPE *APP)(void *, HSTRING, HSTRING);
typedef HRESULT(STDMETHODCALLTYPE *PUT)(void *, void *);
static const GUID mapid = {0xf6d1f700,
                           0x49c2,
                           0x52ae,
                           {0x81, 0x54, 0x82, 0x6f, 0x99, 8, 0x77, 0x3c}},
                  iterid = {0xe9bdaaf0,
                            0xcbf6,
                            0x5c72,
                            {0xbe, 0x90, 0x29, 0xcb, 0xf3, 0xa1, 0x31, 0x9b}},
                  stringid = {0x96369f54, 0x8eb6, 0x48f0, {0xab,0xce,0xc1,0xb2,0x11,0xe6,0x27,0xc3}},
                  uri_factory = {0x44a9796f, 0x723e, 0x4fdf, {0xa2,0x18,3,0x3e,0x75,0xb0,0xc0,0x84}};
static HSTRING hs(const WCHAR *s) {
  HSTRING h = 0;
  WindowsCreateString(s, lstrlenW(s), &h);
  return h;
}
static void rel(void *p) {
  if (p)
    ((IUnknown *)p)->lpVtbl->Release(p);
}
static void *act(const WCHAR *s) {
  void *p = 0;
  HSTRING h = hs(s);
  check(RoActivateInstance(h, (IInspectable **)&p) == S_OK && p,
        "activate header owner");
  WindowsDeleteString(h);
  return p;
}
static void *qi(void *p, const GUID *i) {
  void *r = 0;
  check(((IUnknown *)p)->lpVtbl->QueryInterface(p, i, &r) == S_OK && r,
        "collection interface");
  return r;
}
static HRESULT append(void *p, int slot, const WCHAR *k, const WCHAR *v) {
  HSTRING a = hs(k), b = hs(v);
  HRESULT hr = FN(p, slot, APP)(p, a, b);
  WindowsDeleteString(a);
  WindowsDeleteString(b);
  return hr;
}

/* Captured from the uppercase UTF-16LE FNV bucket model of the upstream contract.
 * The 39th insert changes 17 to 53 buckets and the 120th grows it to 163.
 * The shrink check removes 81 names and expects 53 buckets again. */
static const BYTE small_order[] = {1, 16, 4, 12, 0, 17, 7, 14, 13, 9, 3, 10, 6, 15, 5, 8, 2, 11};
static const BYTE large_order[] = {5, 23, 15, 29, 10, 33, 19, 38, 13, 1, 28, 2, 34, 25, 4, 22, 16, 11, 30, 21, 0, 36, 27, 35, 24, 7, 9, 17, 32, 18, 6, 12, 31, 20, 8, 14, 3, 37, 26};
static const BYTE shrink_order[] = {93, 107, 95, 87, 110, 90, 100, 103, 117, 105, 85, 119, 96, 86, 89, 113, 98, 91, 83, 101, 115, 116, 88, 82, 106, 92, 94, 84, 108, 111, 118, 97, 81, 112, 99, 109, 102, 114, 104};

static void header_name(unsigned n, WCHAR *name)
{
    lstrcpyW(name, L"X-Mime-Order-000");
    name[13] = L'0' + n / 100;
    name[14] = L'0' + n / 10 % 10;
    name[15] = L'0' + n % 10;
}

static BOOL enum_order(void *headers, const BYTE *order, UINT32 count)
{
    void *iterable = qi(headers, &iterid), *iterator = nullptr;
    if (!iterable)
        return FALSE;
    HRESULT hr = FN(iterable, 6, GET)(iterable, &iterator);
    rel(iterable);
    if (FAILED(hr) || !iterator)
        return FALSE;
    void *pairs[40] = {};
    UINT32 size = 0;
    hr = FN(iterator, 9, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, void **, UINT32 *))(
        iterator, ARRAYSIZE(pairs), pairs, &size);
    BOOL ok = hr == S_OK && size == count;
    for (UINT32 i = 0; i < size; ++i) {
        HSTRING key = nullptr;
        WCHAR expected[17];
        if (i < count) {
            header_name(order[i], expected);
            if (FN(pairs[i], 6, GET)(pairs[i], (void **)&key) != S_OK ||
                lstrcmpW(WindowsGetStringRawBuffer(key, nullptr), expected))
                ok = FALSE;
        }
        WindowsDeleteString(key);
        rel(pairs[i]);
    }
    rel(iterator);
    return ok;
}

static BOOL string_order(void *headers, const BYTE *order, UINT32 count)
{
    void *stringable = qi(headers, &stringid);
    if (!stringable)
        return FALSE;
    HSTRING text = nullptr;
    HRESULT hr = FN(stringable, 6, GET)(stringable, (void **)&text);
    UINT32 length = WindowsGetStringLen(text);
    const WCHAR *raw = WindowsGetStringRawBuffer(text, nullptr);
    BOOL ok = hr == S_OK && length == count * 21;
    for (UINT32 i = 0; ok && i < count; ++i) {
        WCHAR expected[22];
        header_name(order[i], expected);
        lstrcatW(expected, L": v\r\n");
        for (UINT32 j = 0; j < 21; ++j)
            if (raw[i * 21 + j] != expected[j])
                ok = FALSE;
    }
    WindowsDeleteString(text);
    rel(stringable);
    return ok;
}

static void request(void *client)
{
    void *factory = nullptr, *uri = nullptr, *op = nullptr;
    HSTRING cls = hs(L"Windows.Foundation.Uri");
    HSTRING url = hs(L"http://127.0.0.1:18449/header-order-batch9");
    HRESULT hr = RoGetActivationFactory(cls, &uri_factory, &factory);
    if (SUCCEEDED(hr))
        hr = FN(factory, 6, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, void **))(factory, url, &uri);
    if (SUCCEEDED(hr))
        hr = FN(client, 11, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(client, uri, &op);
    IAsyncInfo *status = nullptr;
    if (SUCCEEDED(hr))
        hr = ((IUnknown *)op)->lpVtbl->QueryInterface(op, &IID_IAsyncInfo, (void **)&status);
    AsyncStatus state = AsyncStatus_Started;
    for (UINT32 attempt = 0; SUCCEEDED(hr) && state == AsyncStatus_Started && attempt < 500; ++attempt) {
        hr = status->lpVtbl->get_Status(status, &state);
        if (state == AsyncStatus_Started)
            Sleep(10);
    }
    check(SUCCEEDED(hr) && state == AsyncStatus_Completed, "default headers sent to real loopback fixture");
    rel(status);
    rel(op);
    rel(uri);
    rel(factory);
    WindowsDeleteString(cls);
    WindowsDeleteString(url);
}

void mainCRTStartup(void)
{
    check(RoInitialize(RO_INIT_MULTITHREADED) == S_OK, "initialize WinRT");
    void *client = act(L"Windows.Web.Http.HttpClient"), *headers = nullptr;
    if (client)
        check(FN(client, 16, GET)(client, &headers) == S_OK && headers, "obtain default header collection");
    if (headers) {
        BOOL inserted = TRUE;
        for (UINT32 i = 0; i < 39; ++i) {
            WCHAR name[17];
            header_name(i, name);
            if (append(headers, 33, name, L"v") != S_OK)
                inserted = FALSE;
            if (i == 17) {
                check(enum_order(headers, small_order, ARRAYSIZE(small_order)), "17 buckets and same-bucket collisions");
                request(client);
            }
        }
        check(inserted && enum_order(headers, large_order, ARRAYSIZE(large_order)),
              "39th name grows the hash table and preserves its specified traversal");
        check(string_order(headers, large_order, ARRAYSIZE(large_order)), "ToString follows iterator order");

        void *map = qi(headers, &mapid), *view = nullptr;
        if (map) {
            check(FN(map, 9, GET)(map, &view) == S_OK && view, "create 39-entry immutable map view");
            for (UINT32 i = 39; i < 120; ++i) {
                WCHAR name[17];
                header_name(i, name);
                if (append(headers, 33, name, L"v") != S_OK)
                    inserted = FALSE;
            }
            BOOL removed = TRUE;
            for (UINT32 i = 0; i < 81; ++i) {
                WCHAR name[17];
                header_name(i, name);
                HSTRING key = hs(name);
                if (FN(map, 11, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING))(map, key) != S_OK)
                    removed = FALSE;
                WindowsDeleteString(key);
            }
            check(inserted && removed && enum_order(headers, shrink_order, ARRAYSIZE(shrink_order)),
                  "removing entries shrinks table and rehashes survivors");
            if (view)
                check(enum_order(view, large_order, ARRAYSIZE(large_order)),
                      "map view retains exact iteration order after source shrinks");
            rel(view);
            rel(map);
        }
    }
    rel(headers);
    rel(client);
    RoUninitialize();
    check(!failures, "BATCH9C HEADER ORDER REGRESSION PASS");
    ExitProcess(failures != 0);
}
