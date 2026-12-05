#include <mime/win32/roapi.h>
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
                  mediafactory = {0xbed747a8,
                                  0xcd17,
                                  0x42dd,
                                  {0x93, 0x67, 0xab, 0x9c, 0x5b, 0x56, 0xdd,
                                   0x7d}},
                  weakid = {0, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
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
static BOOL lookup(void *p, const WCHAR *k, const WCHAR *v) {
  HSTRING a = hs(k), b = 0;
  HRESULT hr = FN(
      p, 6, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, HSTRING *))(p, a, &b);
  BOOL ok = hr == S_OK && !lstrcmpW(WindowsGetStringRawBuffer(b, 0), v);
  WindowsDeleteString(a);
  WindowsDeleteString(b);
  return ok;
}
static void map_contract(void *h, int slot, BOOL content) {
  void *m = qi(h, &mapid);
  if (!m)
    return;
  const WCHAR *k = content ? L"Content-Language" : L"X-GR";
  check(append(h, slot, k, L"one") == S_OK &&
            append(h, slot, k, L"two") == S_OK,
        "multivalue append");
  check(lookup(m, k, L"one, two"), "multivalue joined");
  check(append(h, slot, content ? L"X-Forbidden" : L"Content-Type", L"x") ==
            E_ILLEGAL_METHOD_CALL,
        "content-header collection routing");
  check(append(h, slot, content ? L"Content-Length" : L"Host",
               content ? L"9" : L"host") == S_OK,
        "single header first value");
  check(append(h, slot, content ? L"Content-Length" : L"Host", L"8") ==
            E_ILLEGAL_METHOD_CALL,
        "single header duplicate rejected");
  HSTRING key = hs(k), val = hs(L"replaced");
  BOOLEAN replaced = FALSE;
  check(FN(m, 10,
           HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, HSTRING, BOOLEAN *))(
            m, key, val, &replaced) == S_OK &&
            replaced && lookup(m, k, L"replaced"),
        "IMap replaces value");
  WindowsDeleteString(key);
  WindowsDeleteString(val);
  void *view = 0;
  check(FN(m, 9, GET)(m, &view) == S_OK && view, "map snapshot");
  void *iterable = qi(h, &iterid), *iterator = 0;
  if (iterable) {
    check(FN(iterable, 6, GET)(iterable, &iterator) == S_OK && iterator,
          "header enumeration");
    rel(iterable);
  }
  if (iterator) {
    void *pairs[8] = {0};
    UINT32 n = 0;
    check(FN(iterator, 9,
             HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, void **, UINT32 *))(
              iterator, 8, pairs, &n) == S_OK &&
              n == 2,
          "bulk GetMany enumerates both headers");
    for (UINT32 i = 0; i < n; i++) {
      HSTRING k = 0, v = 0;
      check(FN(pairs[i], 6, GET)(pairs[i], (void **)&k) == S_OK &&
                FN(pairs[i], 7, GET)(pairs[i], (void **)&v) == S_OK &&
                WindowsGetStringLen(k) && WindowsGetStringLen(v),
            "pair key/value projection");
      WindowsDeleteString(k);
      WindowsDeleteString(v);
      rel(pairs[i]);
    }
    rel(iterator);
  }
  check(FN(m, 12, HRESULT(STDMETHODCALLTYPE *)(void *))(m) == S_OK,
        "clear collection");
  UINT32 count = 9;
  check(FN(m, 7, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))(m, &count) ==
                S_OK &&
            count == 0,
        "clear size zero");
  if (view) {
    check(lookup(view, k, L"replaced"), "snapshot survives mutation");
    rel(view);
  }
  rel(m);
}
static void typed(void *h) {
  HSTRING cls = hs(L"Windows.Web.Http.Headers.HttpMediaTypeHeaderValue"),
          value = hs(L"text/plain");
  void *f = 0, *v = 0;
  check(RoGetActivationFactory(cls, &mediafactory, &f) == S_OK && f,
        "typed media factory");
  if (f) {
    check(FN(f, 6, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, void **))(
              f, value, &v) == S_OK &&
              v,
          "typed media value");
    rel(f);
  }
  WindowsDeleteString(cls);
  WindowsDeleteString(value);
  if (!v)
    return;
  check(FN(h, 19, PUT)(h, v) == S_OK, "ContentType typed setter");
  void *m = qi(h, &mapid);
  if (m)
    check(lookup(m, L"Content-Type", L"text/plain"),
          "typed value written into header map");
  HSTRING type = hs(L"application/json");
  check(FN(v, 9, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING))(v, type) ==
            S_OK,
        "typed media mutator");
  WindowsDeleteString(type);
  check(FN(h, 19, PUT)(h, v) == S_OK, "modified typed value setter");
  if (m)
    check(lookup(m, L"Content-Type", L"application/json"),
          "modified typed value reflected");
  void *bad = act(L"Windows.Web.Http.HttpClient");
  if (bad) {
    check(FAILED(FN(h, 19, PUT)(h, bad)), "wrong typed interface rejected");
    rel(bad);
  }
  check(FN(h, 19, PUT)(h, 0) == S_OK, "null typed value clears header");
  rel(m);
  rel(v);
}
void mainCRTStartup(void) {
  RoInitialize(RO_INIT_MULTITHREADED);
  void *c = act(L"Windows.Web.Http.HttpClient"), *h = 0;
  if (c) {
    check(FN(c, 16, GET)(c, &h) == S_OK && h, "request header collection");
    if (h) {
      map_contract(h, 33, FALSE);
      rel(h);
    }
    rel(c);
  }
  h = act(L"Windows.Web.Http.Headers.HttpContentHeaderCollection");
  if (h) {
    map_contract(h, 24, TRUE);
    typed(h);
    rel(h);
  }
  RoUninitialize();
  check(!failures, "BATCH9C HEADER CONTRACT REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
