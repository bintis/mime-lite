/* Independent ABI client: no implementation headers or private interfaces. */
#include <mime/win32/roapi.h>
#include <mime/win32/winbase.h>
int _fltused;
static unsigned fails;
static void check(BOOL ok, const char *s) {
  WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, lstrlenA(s), 0, 0);
  WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), "\r\n", 2, 0, 0);
  fails += !ok;
}
static void rel(void *p) {
  if (p)
    ((IUnknown *)p)->lpVtbl->Release(p);
}
static HSTRING hs(const WCHAR *s) {
  HSTRING h = 0;
  WindowsCreateString(s, lstrlenW(s), &h);
  return h;
}
static BOOL eq(HSTRING h, const WCHAR *s) {
  UINT32 n;
  const WCHAR *p = WindowsGetStringRawBuffer(h, &n);
  if (n != (UINT32)lstrlenW(s))
    return FALSE;
  for (UINT32 i = 0; i < n; i++)
    if (p[i] != s[i])
      return FALSE;
  return TRUE;
}
#define CALL(p, n, T) ((T)((*(void ***)(p))[n]))
typedef HRESULT(STDMETHODCALLTYPE *F1)(void *, HSTRING, void **);
typedef HRESULT(STDMETHODCALLTYPE *F2)(void *, HSTRING, HSTRING, void **);
typedef HRESULT(STDMETHODCALLTYPE *GET)(void *, HSTRING *);
typedef HRESULT(STDMETHODCALLTYPE *OBJ)(void *, void **);
typedef HRESULT(STDMETHODCALLTYPE *GETSIZE)(void *, UINT32 *);
typedef HRESULT(STDMETHODCALLTYPE *NUM)(void *, double *);
typedef HRESULT(STDMETHODCALLTYPE *NEWNUM)(void *, double, void **);
typedef HRESULT(STDMETHODCALLTYPE *AT)(void *, UINT32, void **);
typedef HRESULT(STDMETHODCALLTYPE *CLEAR)(void *);
typedef HRESULT(STDMETHODCALLTYPE *FIRST)(void *, HSTRING, HSTRING *);
static const GUID uri_iid = {0x44a9796f,
                             0x723e,
                             0x4fdf,
                             {0xa2, 0x18, 0x03, 0x3e, 0x75, 0xb0, 0xc0, 0x84}};
static const GUID dec_iid = {0x5b8c6b3d,
                             0x24ae,
                             0x41b5,
                             {0xa1, 0xbf, 0xf0, 0xc3, 0xd5, 0x44, 0x84, 0x5b}};
static const GUID val_iid = {0x5f6b544a,
                             0x2f53,
                             0x48e1,
                             {0x91, 0xa3, 0xf7, 0x8b, 0x50, 0xa6, 0x34, 0x5c}};
static const GUID arr_iid = {0xdb1434a9,
                             0xe164,
                             0x499f,
                             {0x93, 0xe2, 0x8a, 0x8f, 0x49, 0xbb, 0x90, 0xba}};
static const GUID vec_iid = {0xd44662bc,
                             0xdce3,
                             0x59a8,
                             {0x92, 0x72, 0x4b, 0x21, 0x0f, 0x33, 0x90, 0x8b}};
static const GUID obj_iid = {0x2289f159,
                             0x54de,
                             0x45d8,
                             {0xab, 0xcc, 0x22, 0x60, 0x3f, 0xa0, 0x66, 0xa0}};
static const GUID map_iid = {0xc9d9a725,
                             0x786b,
                             0x5113,
                             {0xb4, 0xb7, 0x9b, 0x61, 0x76, 0x4c, 0x22, 0x0b}};
static void *factory(const WCHAR *name, const GUID *iid) {
  void *p = 0;
  HSTRING h = hs(name);
  HRESULT hr = RoGetActivationFactory(h, iid, &p);
  WindowsDeleteString(h);
  check(hr == S_OK && p, "RoGetActivationFactory independent IID");
  return p;
}
static void uri_test(void) {
  void *f = factory(L"Windows.Foundation.Uri", &uri_iid);
  if (!f)
    return;
  HSTRING s = hs(L"HTTP://Example.COM:80/a/../b?q=%E4%B8%AD&q=2#x"), a = 0;
  void *u = 0;
  check(CALL(f, 6, F1)(f, s, &u) == S_OK && u, "Uri create");
  if (u) {
    check(CALL(u, 6, GET)(u, &a) == S_OK &&
              eq(a, L"http://example.com/b?q=%E4%B8%AD&q=2#x"),
          "canonical URI");
    WindowsDeleteString(a);
    void *d = 0;
    check(CALL(u, 15, OBJ)(u, &d) == S_OK && d, "query parsed");
    if (d) {
      HSTRING k = hs(L"q"), v = 0;
      check(CALL(d, 6, FIRST)(d, k, &v) == S_OK && eq(v, L"中"),
            "UTF-8 duplicate key keeps first value");
      WindowsDeleteString(v);
      WindowsDeleteString(k);
      rel(d);
    }
    rel(u);
  }
  WindowsDeleteString(s);
  HSTRING base = hs(L"https://example.test/a/b"), r = hs(L"../c");
  u = 0;
  check(CALL(f, 7, F2)(f, base, r, &u) == S_OK && u, "relative URI");
  if (u) {
    a = 0;
    check(CALL(u, 6, GET)(u, &a) == S_OK && eq(a, L"https://example.test/c"),
          "relative resolution");
    WindowsDeleteString(a);
    rel(u);
  }
  WindowsDeleteString(base);
  WindowsDeleteString(r);
  s = hs(L"relative/path");
  u = (void *)1;
  check(FAILED(CALL(f, 6, F1)(f, s, &u)) && !u,
        "relative without base rejected");
  check(CALL(f, 6, F1)(f, s, 0) == E_POINTER, "null output rejected");
  WindowsDeleteString(s);
  a = (void *)1;
  check(((IInspectable *)f)->lpVtbl->GetRuntimeClassName(f, &a) == S_OK && !a,
        "factory null class name safe");
  rel(f);
  f = factory(L"Windows.Foundation.WwwFormUrlDecoder", &dec_iid);
  if (f) {
    s = hs(L"?x=a+b&x=c&empty=&bad=%ZZ");
    u = 0;
    check(CALL(f, 6, F1)(f, s, &u) == S_OK && u,
          "decoder malformed escapes remain safe");
    if (u) {
      HSTRING k = hs(L"x");
      a = 0;
      check(CALL(u, 6, FIRST)(u, k, &a) == S_OK && eq(a, L"a b"),
            "form plus and duplicates");
      WindowsDeleteString(k);
      WindowsDeleteString(a);
      rel(u);
    }
    WindowsDeleteString(s);
    rel(f);
  }
}
static void json_test(void) {
  void *f = factory(L"Windows.Data.Json.JsonValue", &val_iid);
  if (!f)
    return;
  const WCHAR *good[] = {L"null",         L"true",
                         L"\"a\\u4e2d\"", L"1.2345678901234567",
                         L"-0.0000001",   L"[1,2]"};
  for (unsigned i = 0; i < 6; i++) {
    HSTRING s = hs(good[i]), t = 0;
    void *v = 0, *v2 = 0;
    check(CALL(f, 6, F1)(f, s, &v) == S_OK && v, "JSON parse");
    if (v) {
      check(CALL(v, 7, GET)(v, &t) == S_OK, "JSON stringify");
      check(CALL(f, 6, F1)(f, t, &v2) == S_OK && v2, "JSON round trip");
      rel(v2);
      rel(v);
      WindowsDeleteString(t);
    }
    WindowsDeleteString(s);
  }
  const WCHAR *bad[] = {L"[1,]",       L"{\"x\":}", L"01",    L"NaN",
                        L"true false", L"1e9999",   L"\"\n\""};
  for (unsigned i = 0; i < 7; i++) {
    HSTRING s = hs(bad[i]);
    void *v = (void *)1;
    check(FAILED(CALL(f, 6, F1)(f, s, &v)) && !v,
          "invalid JSON rejected with null result");
    WindowsDeleteString(s);
  }
  double nums[] = {0, 1.2345678901234567, 9007199254740991.0, 1e-200, 1e200};
  for (unsigned i = 0; i < 5; i++) {
    void *v = 0, *v2 = 0;
    HSTRING t = 0;
    double n = 0;
    check(CALL(f, 9, NEWNUM)(f, nums[i], &v) == S_OK && v,
          "create numeric value");
    if (v) {
      check(CALL(v, 7, GET)(v, &t) == S_OK && CALL(f, 6, F1)(f, t, &v2) == S_OK,
            "number serialized and parsed");
      if (v2) {
        check(CALL(v2, 9, NUM)(v2, &n) == S_OK && n == nums[i],
              "numeric exact round trip");
        rel(v2);
      }
      WindowsDeleteString(t);
      rel(v);
    }
  }
  rel(f);
  f = factory(L"Windows.Data.Json.JsonArray", &arr_iid);
  if (f) {
    HSTRING s = hs(L"[1,2,3]");
    void *a = 0, *v = 0, *view = 0;
    check(CALL(f, 6, F1)(f, s, &a) == S_OK && a, "array parse");
    if (a) {
      check(((IUnknown *)a)->lpVtbl->QueryInterface(a, &vec_iid, &v) == S_OK,
            "array vector IID");
      if (v) {
        check(CALL(v, 8, OBJ)(v, &view) == S_OK && view, "vector snapshot");
        check(CALL(v, 14, CLEAR)(v) == S_OK, "clear original");
        rel(v);
      }
      rel(a);
    }
    if (view) {
      UINT32 n = 0;
      check(CALL(view, 7, GETSIZE)(view, &n) == S_OK && n == 3,
            "view survives mutation and source release");
      void *x = 0;
      double d = 0;
      check(CALL(view, 6, AT)(view, 2, &x) == S_OK && x, "view index");
      if (x) {
        check(CALL(x, 9, NUM)(x, &d) == S_OK && d == 3, "view numeric element");
        rel(x);
      }
      x = (void *)1;
      check(CALL(view, 6, AT)(view, 3, &x) == (HRESULT)0x8000000b && !x,
            "view bound and cleared output");
      rel(view);
    }
    WindowsDeleteString(s);
    rel(f);
  }
  f = factory(L"Windows.Data.Json.JsonObject", &obj_iid);
  if (f) {
    HSTRING s = hs(L"{\"x\":1,\"x\":2}");
    void *o = 0, *m = 0, *v = 0;
    check(CALL(f, 6, F1)(f, s, &o) == S_OK && o, "object duplicate name parse");
    if (o) {
      check(((IUnknown *)o)->lpVtbl->QueryInterface(o, &map_iid, &m) == S_OK,
            "object map IID");
      if (m) {
        check(CALL(m, 9, OBJ)(m, &v) == S_OK && v, "map snapshot");
        rel(m);
      }
      rel(o);
    }
    if (v) {
      UINT32 n = 0;
      check(CALL(v, 7, GETSIZE)(v, &n) == S_OK && n == 1,
            "map view survives source release");
      HSTRING k = hs(L"x");
      void *x = 0;
      double d = 0;
      check(CALL(v, 6, F1)(v, k, &x) == S_OK && x, "map lookup");
      if (x) {
        check(CALL(x, 9, NUM)(x, &d) == S_OK && d == 2,
              "duplicate replaces value");
        rel(x);
      }
      WindowsDeleteString(k);
      rel(v);
    }
    WindowsDeleteString(s);
    rel(f);
  }
}
void mainCRTStartup(void) {
  RoInitialize(RO_INIT_MULTITHREADED);
  uri_test();
  json_test();
  check(!fails, "BATCH9A WINRT REGRESSION PASS");
  RoUninitialize();
  ExitProcess(fails ? 1 : 0);
}
