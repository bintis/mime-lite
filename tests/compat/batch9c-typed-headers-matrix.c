#include <mime/win32/objbase.h>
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
typedef HRESULT(STDMETHODCALLTYPE *PUT)(void *, void *);
typedef HRESULT(STDMETHODCALLTYPE *GETH)(void *, HSTRING *);
typedef HRESULT(STDMETHODCALLTYPE *PUTH)(void *, HSTRING);
typedef HRESULT(STDMETHODCALLTYPE *PARSE)(void *, HSTRING, void **);
typedef HRESULT(STDMETHODCALLTYPE *TRYPARSE)(void *, HSTRING, void **, BOOLEAN *);

static const GUID IID_IStringable = {
    0x96369f54, 0x8eb6, 0x48f0, {0xab, 0xce, 0xc1, 0xb2, 0x11, 0xe6, 0x27, 0xc3}};
static const GUID IID_IMapStr = {
    0xf6d1f700, 0x49c2, 0x52ae, {0x81, 0x54, 0x82, 0x6f, 0x99, 0x08, 0x77, 0x3c}};
static const GUID IID_IHttpResponseMsg = {
    0x52a8af99, 0xf095, 0x43da, {0xb6, 0x0f, 0x7c, 0xfc, 0x2b, 0xc7, 0xea, 0x2f}};

static HSTRING hs(const WCHAR *s) {
  HSTRING h = 0;
  WindowsCreateString(s, lstrlenW(s), &h);
  return h;
}
static void rel(void *p) {
  if (p)
    ((IUnknown *)p)->lpVtbl->Release(p);
}
static BOOL to_str_eq(void *obj, const WCHAR *want) {
  void *str = 0;
  if (!obj || FAILED(((IUnknown *)obj)->lpVtbl->QueryInterface(obj, &IID_IStringable, &str)) || !str)
    return FALSE;
  HSTRING out = 0;
  HRESULT hr = FN(str, 6, GETH)(str, &out);
  BOOL ok = SUCCEEDED(hr) && !lstrcmpW(WindowsGetStringRawBuffer(out, 0), want);
  WindowsDeleteString(out);
  rel(str);
  return ok;
}
static BOOL map_eq(void *hdrs, const WCHAR *key, const WCHAR *want) {
  void *m = 0;
  if (!hdrs || FAILED(((IUnknown *)hdrs)->lpVtbl->QueryInterface(hdrs, &IID_IMapStr, &m)) || !m)
    return FALSE;
  HSTRING k = hs(key), v = 0;
  HRESULT hr = FN(m, 6, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, HSTRING *))(m, k, &v);
  BOOL ok = want ? (SUCCEEDED(hr) && !lstrcmpW(WindowsGetStringRawBuffer(v, 0), want)) : FAILED(hr);
  WindowsDeleteString(k);
  WindowsDeleteString(v);
  rel(m);
  return ok;
}

typedef struct {
  const WCHAR *cls;
  GUID statics_iid;
  const WCHAR *valid_input;
  const WCHAR *expected_str;
  const WCHAR *bad_input;
  const char *label;
} TYPE_CASE;

static const TYPE_CASE g_cases[] = {
    {L"Windows.Web.Http.Headers.HttpNameValueHeaderValue",
     {0xffd4030f, 0x1130, 0x4152, {0x86, 0x59, 0x25, 0x69, 0x09, 0xa9, 0xd1, 0x15}},
     L"alpha=beta", L"alpha=beta", L"", "1. HttpNameValueHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpMediaTypeHeaderValue",
     {0xe04d83df, 0x1d41, 0x4d8c, {0xa2, 0xde, 0x6f, 0xd2, 0xed, 0x87, 0x39, 0x9b}},
     L"text/html; charset=utf-8", L"text/html; charset=utf-8", L"not-a-media-type", "2. HttpMediaTypeHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpMediaTypeWithQualityHeaderValue",
     {0x5b070cd9, 0xb560, 0x4fc8, {0x98, 0x35, 0x7e, 0x6c, 0x0a, 0x65, 0x7b, 0x24}},
     L"application/json; q=0.8", L"application/json; q=0.8", L"bad", "3. HttpMediaTypeWithQualityHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpContentCodingHeaderValue",
     {0x94d8602e, 0xf9bf, 0x42f7, {0xaa, 0x46, 0xed, 0x27, 0x2a, 0x41, 0xe2, 0x12}},
     L"gzip", L"gzip", L"bad/coding", "4. HttpContentCodingHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpContentCodingWithQualityHeaderValue",
     {0xe8c9357c, 0x8f89, 0x4801, {0x8e, 0x75, 0x4c, 0x9a, 0xbf, 0xc3, 0xde, 0x71}},
     L"br; q=0.5", L"br; q=0.5", L"bad/coding; q=9", "5. HttpContentCodingWithQualityHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpLanguageRangeWithQualityHeaderValue",
     {0x2541e146, 0xf308, 0x46f5, {0xb6, 0x95, 0x42, 0xf5, 0x40, 0x24, 0xec, 0x68}},
     L"en-US; q=0.9", L"en-US; q=0.9", L"", "6. HttpLanguageRangeWithQualityHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpCredentialsHeaderValue",
     {0xa69b2be6, 0xce8c, 0x4443, {0xa3, 0x5a, 0x1b, 0x72, 0x7b, 0x13, 0x10, 0x36}},
     L"Bearer tok123", L"Bearer tok123", L"", "7. HttpCredentialsHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpChallengeHeaderValue",
     {0xf3d38a72, 0xfc01, 0x4d01, {0xa0, 0x08, 0xfc, 0xb7, 0xc4, 0x59, 0xd6, 0x35}},
     L"Basic realm=\"test\"", L"Basic realm=test", L"", "8. HttpChallengeHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpConnectionOptionHeaderValue",
     {0xaaa75d37, 0xa946, 0x4b1f, {0x85, 0xaf, 0x48, 0xb6, 0x8b, 0x3c, 0x50, 0xbd}},
     L"keep-alive", L"keep-alive", L"bad/token", "9. HttpConnectionOptionHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpCookiePairHeaderValue",
     {0x6e866d48, 0x06af, 0x4462, {0x81, 0x58, 0x99, 0x38, 0x8d, 0x5d, 0xca, 0x81}},
     L"sid=xyz", L"sid=xyz", L"", "10. HttpCookiePairHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpExpectationHeaderValue",
     {0x3019abe2, 0xcfe5, 0x473b, {0xa5, 0x7f, 0xfb, 0xa5, 0xb1, 0x4e, 0xb2, 0x57}},
     L"100-continue", L"100-continue", L"", "11. HttpExpectationHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpTransferCodingHeaderValue",
     {0x6ab8892a, 0x1a98, 0x4d32, {0xa9, 0x06, 0x74, 0x70, 0xa9, 0x87, 0x5c, 0xe5}},
     L"chunked", L"chunked", L"bad/transfer", "12. HttpTransferCodingHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpProductHeaderValue",
     {0x90c33e29, 0xbefc, 0x4337, {0xbe, 0x62, 0x49, 0xf0, 0x97, 0x97, 0x5f, 0x53}},
     L"Mime/1.0", L"Mime/1.0", L"", "13. HttpProductHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpProductInfoHeaderValue",
     {0xdb7fd857, 0x327a, 0x4e73, {0x81, 0xe5, 0x70, 0x59, 0xa3, 0x02, 0xb0, 0x42}},
     L"Mime/2.0", L"Mime/2.0", L"", "14. HttpProductInfoHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpContentDispositionHeaderValue",
     {0x29c56067, 0x5a37, 0x46e4, {0xb0, 0x74, 0xc5, 0x17, 0x7d, 0x69, 0xca, 0x66}},
     L"attachment; filename=doc.txt", L"attachment; filename=doc.txt", L"", "15. HttpContentDispositionHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpDateOrDeltaHeaderValue",
     {0x7c2659a8, 0x6672, 0x4e90, {0x9a, 0x9a, 0xf3, 0x97, 0x66, 0xf7, 0xf5, 0x76}},
     L"120", L"120", L"not-a-date", "16. HttpDateOrDeltaHeaderValue"},
    {L"Windows.Web.Http.Headers.HttpContentRangeHeaderValue",
     {0x80a346ca, 0x174c, 0x4fae, {0x82, 0x1c, 0x13, 0x4c, 0xd2, 0x94, 0xaa, 0x38}},
     L"bytes 0-99/200", L"bytes 0-99/200", L"invalid-range", "17. HttpContentRangeHeaderValue"},
};

static const GUID IID_IVecNV = {0x2cf800d4, 0x35d0, 0x545c, {0xab, 0x82, 0xf6, 0x79, 0x3b, 0xe7, 0x4c, 0xba}};
static const GUID IID_IIterNV = {0x5838a126, 0xb617, 0x5417, {0xb3, 0x2e, 0xde, 0xd2, 0xd2, 0x7d, 0x40, 0xa3}};
static const GUID IID_IVecMTQ = {0xc18538f7, 0xc256, 0x5666, {0x88, 0x68, 0x22, 0x25, 0xaf, 0x35, 0x74, 0xb6}};
static const GUID IID_IVecCC = {0xb94e539f, 0x44b6, 0x54c6, {0x9a, 0xd4, 0xe2, 0x84, 0x4b, 0x3e, 0x0b, 0xe1}};
static const GUID IID_IVecCCQ = {0x33f9653d, 0x0eed, 0x5368, {0xa5, 0x1e, 0x98, 0x38, 0x51, 0x91, 0xf8, 0x6f}};
static const GUID IID_IVecLQ = {0xb6df6da2, 0x8d92, 0x5270, {0x95, 0x84, 0xd6, 0xa9, 0xa9, 0x31, 0x58, 0x6d}};
static const GUID IID_IVecCh = {0x3737fc5e, 0x0b27, 0x52a3, {0x9e, 0x40, 0xcb, 0xb9, 0x84, 0x4e, 0x6a, 0xb7}};
static const GUID IID_IVecConn = {0xc312da8d, 0xc82f, 0x51c9, {0xb7, 0x05, 0x5a, 0x26, 0xd5, 0x2f, 0xbe, 0xe6}};
static const GUID IID_IVecCookie = {0xbc196ace, 0x8a56, 0x5fd0, {0x98, 0x78, 0xc8, 0x07, 0xed, 0xd8, 0x64, 0x5a}};
static const GUID IID_IVecExp = {0x18e138ee, 0xfec7, 0x527d, {0x86, 0x93, 0xde, 0xeb, 0xca, 0x4f, 0x3d, 0xcd}};
static const GUID IID_IVecTr = {0x38e72562, 0xe17c, 0x5d68, {0xaa, 0xd1, 0x8e, 0x8a, 0x86, 0x0b, 0x89, 0x69}};
static const GUID IID_IVecPI = {0x69392060, 0x6c0f, 0x5de6, {0x8c, 0xed, 0xf1, 0x4f, 0xc1, 0xb8, 0x33, 0x76}};
static const GUID IID_IVecMethod = {0x228a73a2, 0xa509, 0x5a78, {0xbd, 0x7f, 0xdb, 0x94, 0xba, 0x0b, 0xef, 0x21}};
static const GUID IID_IVecLang = {0xdcf2525a, 0x42c0, 0x501d, {0x9f, 0xcb, 0x47, 0x1f, 0xae, 0x06, 0x03, 0x96}};

static void test_bound_col(void *col, const GUID *vec_iid, int parse_slot, const WCHAR *add1, const WCHAR *add2,
                           const WCHAR *bad, const char *label) {
  HSTRING s1 = hs(add1), s2 = hs(add2), sb = hs(bad);
  check(FN(col, parse_slot, PUTH)(col, s1) == S_OK, label);
  BOOLEAN ok = FALSE;
  check(FN(col, parse_slot + 1, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, BOOLEAN *))(col, s2, &ok) == S_OK && ok,
        "TryParseAdd valid");
  ok = TRUE;
  check(FN(col, parse_slot + 1, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, BOOLEAN *))(col, sb, &ok) == S_OK && !ok,
        "TryParseAdd invalid returns false");
  void *vec = 0;
  check(((IUnknown *)col)->lpVtbl->QueryInterface(col, vec_iid, &vec) == S_OK && vec, "QI IVector<T>");
  if (vec) {
    UINT32 sz = 0;
    check(FN(vec, 7, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))(vec, &sz) == S_OK && sz == 2, "vector size 2");
    void *it0 = 0, *it1 = 0;
    check(FN(vec, 6, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, void **))(vec, 0, &it0) == S_OK && it0, "GetAt(0)");
    check(FN(vec, 6, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, void **))(vec, 1, &it1) == S_OK && it1, "GetAt(1)");
    UINT32 idx = 99;
    BOOLEAN found = FALSE;
    check(FN(vec, 9, HRESULT(STDMETHODCALLTYPE *)(void *, void *, UINT32 *, BOOLEAN *))(vec, it1, &idx, &found) == S_OK &&
              found && idx == 1,
          "IndexOf(1)");
    void *many[4] = {0};
    UINT32 got = 0;
    check(FN(vec, 16, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, UINT32, void **, UINT32 *))(vec, 0, 4, many, &got) ==
                  S_OK &&
              got == 2,
          "GetMany returns 2");
    for (UINT32 i = 0; i < got; i++)
      rel(many[i]);
    check(FN(vec, 15, HRESULT(STDMETHODCALLTYPE *)(void *))(vec) == S_OK, "RemoveAtEnd");
    check(FN(vec, 11, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, void *))(vec, 0, it1) == S_OK, "InsertAt(0)");
    check(FN(vec, 10, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, void *))(vec, 1, it1) == S_OK, "SetAt(1)");
    check(FN(vec, 12, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32))(vec, 0) == S_OK, "RemoveAt(0)");
    void *rep[2] = {it0, it1};
    check(FN(vec, 17, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, void **))(vec, 2, rep) == S_OK, "ReplaceAll");
    void *view = 0;
    check(FN(vec, 8, GET)(vec, &view) == S_OK && view, "GetView");
    check(FN(vec, 14, HRESULT(STDMETHODCALLTYPE *)(void *))(vec) == S_OK, "Clear");
    check(FN(vec, 7, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))(vec, &sz) == S_OK && sz == 0, "size 0 after clear");
    if (view) {
      UINT32 vsz = 0;
      check(FN(view, 7, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))(view, &vsz) == S_OK && vsz == 2,
            "view snapshot survives Clear");
      rel(view);
    }
    rel(it0);
    rel(it1);
    rel(vec);
  }
  WindowsDeleteString(s1);
  WindowsDeleteString(s2);
  WindowsDeleteString(sb);
}

static void test_shared_element_lifetime(void) {
  void *c1 = 0, *c2 = 0, *h1 = 0, *h2 = 0, *cc1 = 0, *cc2 = 0, *v1 = 0, *v2 = 0;
  HSTRING hc = hs(L"Windows.Web.Http.HttpClient");
  RoActivateInstance(hc, (IInspectable **)&c1);
  RoActivateInstance(hc, (IInspectable **)&c2);
  WindowsDeleteString(hc);
  FN(c1, 16, GET)(c1, &h1);
  FN(c2, 16, GET)(c2, &h2);
  FN(h1, 11, GET)(h1, &cc1); // CacheControl
  FN(h2, 11, GET)(h2, &cc2);
  ((IUnknown *)cc1)->lpVtbl->QueryInterface(cc1, &IID_IVecNV, &v1);
  ((IUnknown *)cc2)->lpVtbl->QueryInterface(cc2, &IID_IVecNV, &v2);

  HSTRING nvc = hs(L"Windows.Web.Http.Headers.HttpNameValueHeaderValue");
  void *st = 0, *nv = 0;
  RoGetActivationFactory(nvc, &g_cases[0].statics_iid, &st);
  WindowsDeleteString(nvc);
  HSTRING init = hs(L"shared=one");
  FN(st, 6, PARSE)(st, init, &nv);
  WindowsDeleteString(init);
  rel(st);

  // Append same element twice to v1 and once to v2
  check(FN(v1, 13, PUT)(v1, nv) == S_OK && FN(v1, 13, PUT)(v1, nv) == S_OK && FN(v2, 13, PUT)(v2, nv) == S_OK,
        "shared element appended to two vectors + duplicate");
  check(map_eq(h1, L"Cache-Control", L"shared=one, shared=one") && map_eq(h2, L"Cache-Control", L"shared=one"),
        "both headers synced initially");
  // Mutate shared element value (slot 8 = put_Value)
  HSTRING two = hs(L"two");
  check(FN(nv, 8, PUTH)(nv, two) == S_OK, "mutate shared element");
  WindowsDeleteString(two);
  check(map_eq(h1, L"Cache-Control", L"shared=two, shared=two") && map_eq(h2, L"Cache-Control", L"shared=two"),
        "shared element mutation syncs BOTH bound headers");
  // Remove one duplicate from v1 -> v1 must still stay watched!
  check(FN(v1, 12, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32))(v1, 0) == S_OK, "remove first duplicate from v1");
  // Destroy v2/cc2/h2/c2 completely -> must not UAF and must keep v1 watched!
  rel(v2);
  rel(cc2);
  rel(h2);
  rel(c2);
  HSTRING three = hs(L"three");
  check(FN(nv, 8, PUTH)(nv, three) == S_OK, "mutate after second vector destroyed (no UAF)");
  WindowsDeleteString(three);
  check(map_eq(h1, L"Cache-Control", L"shared=three"), "remaining vector still synced after duplicate remove & peer destroy");

  rel(nv);
  rel(v1);
  rel(cc1);
  rel(h1);
  rel(c1);
}

void mainCRTStartup(void) {
  RoInitialize(RO_INIT_MULTITHREADED);

  // 1..17: All 17 Windows.Web.Http.Headers.* typed value classes Parse/TryParse/ToString/bad-input
  for (unsigned i = 0; i < sizeof(g_cases) / sizeof(g_cases[0]); i++) {
    HSTRING cls = hs(g_cases[i].cls);
    void *st = 0;
    check(RoGetActivationFactory(cls, &g_cases[i].statics_iid, &st) == S_OK && st, g_cases[i].label);
    WindowsDeleteString(cls);
    if (!st)
      continue;
    HSTRING good = hs(g_cases[i].valid_input), bad = hs(g_cases[i].bad_input);
    void *v1 = 0, *v2 = 0, *v3 = 0;
    BOOLEAN ok = FALSE;
    check(FN(st, 6, PARSE)(st, good, &v1) == S_OK && v1 && to_str_eq(v1, g_cases[i].expected_str), "Parse + ToString");
    check(FN(st, 7, TRYPARSE)(st, good, &v2, &ok) == S_OK && ok && v2 && to_str_eq(v2, g_cases[i].expected_str),
          "TryParse valid");
    ok = TRUE;
    check(FN(st, 7, TRYPARSE)(st, bad, &v3, &ok) == S_OK && !ok && !v3, "TryParse invalid");
    rel(v1);
    rel(v2);
    rel(v3);
    WindowsDeleteString(good);
    WindowsDeleteString(bad);
    rel(st);
  }

  // 18: HostName / Language element kinds via Request.Host and Content.ContentLanguage
  void *client = 0, *reqh = 0, *conth = 0, *respf = 0, *resp = 0, *resph = 0;
  HSTRING hc = hs(L"Windows.Web.Http.HttpClient");
  RoActivateInstance(hc, (IInspectable **)&client);
  WindowsDeleteString(hc);
  FN(client, 16, GET)(client, &reqh);

  // Set Host via raw map then read typed HostName (slot 19 = get_Host)
  HSTRING hk = hs(L"Host"), hv = hs(L"example.test");
  FN(reqh, 33, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, HSTRING))(reqh, hk, hv);
  WindowsDeleteString(hk);
  WindowsDeleteString(hv);
  void *host_obj = 0;
  check(FN(reqh, 19, GET)(reqh, &host_obj) == S_OK && host_obj && to_str_eq(host_obj, L"example.test"),
        "18a. HostName typed header projection");
  rel(host_obj);

  // Test all request bound collections:
  void *col = 0;
  FN(reqh, 6, GET)(reqh, &col);
  test_bound_col(col, &IID_IVecMTQ, 6, L"text/html", L"application/json; q=0.5", L"bad", "Req.Accept");
  rel(col);
  FN(reqh, 7, GET)(reqh, &col);
  test_bound_col(col, &IID_IVecCCQ, 6, L"gzip", L"deflate; q=0.5", L"bad/enc", "Req.AcceptEncoding");
  rel(col);
  FN(reqh, 8, GET)(reqh, &col);
  test_bound_col(col, &IID_IVecLQ, 6, L"en-US", L"fr; q=0.7", L"en-US; q=9.9", "Req.AcceptLanguage");
  rel(col);
  FN(reqh, 11, GET)(reqh, &col);
  test_bound_col(col, &IID_IVecNV, 14, L"no-cache", L"max-age=30", L"bad/dir=1", "Req.CacheControl");
  rel(col);
  FN(reqh, 12, GET)(reqh, &col);
  test_bound_col(col, &IID_IVecConn, 6, L"keep-alive", L"close", L"bad/tok", "Req.Connection");
  rel(col);
  FN(reqh, 13, GET)(reqh, &col);
  test_bound_col(col, &IID_IVecCookie, 6, L"a=1", L"b=2", L"bad/cookie=1", "Req.Cookie");
  rel(col);
  FN(reqh, 16, GET)(reqh, &col);
  test_bound_col(col, &IID_IVecExp, 6, L"100-continue", L"x=1", L"bad/exp=1", "Req.Expect");
  rel(col);
  FN(reqh, 31, GET)(reqh, &col);
  test_bound_col(col, &IID_IVecTr, 6, L"chunked", L"gzip", L"bad/tr", "Req.TransferEncoding");
  rel(col);
  FN(reqh, 32, GET)(reqh, &col);
  test_bound_col(col, &IID_IVecPI, 6, L"Mime/1.0", L"(compat)", L"(unclosed", "Req.UserAgent");
  rel(col);

  // Content headers: ContentEncoding + ContentLanguage (18b. Language element)
  HSTRING hch = hs(L"Windows.Web.Http.Headers.HttpContentHeaderCollection");
  RoActivateInstance(hch, (IInspectable **)&conth);
  WindowsDeleteString(hch);
  FN(conth, 8, GET)(conth, &col);
  test_bound_col(col, &IID_IVecCC, 6, L"gzip", L"br", L"bad/enc", "Content.ContentEncoding");
  rel(col);
  FN(conth, 9, GET)(conth, &col);
  test_bound_col(col, &IID_IVecLang, 6, L"en-US", L"ja-JP", L"", "18b. Content.ContentLanguage");
  rel(col);
  rel(conth);

  // Response headers: Allow (HttpMethod vector), ProxyAuthenticate, WwwAuthenticate
  HSTRING hrm = hs(L"Windows.Web.Http.HttpResponseMessage");
  RoGetActivationFactory(hrm, &IID_IHttpResponseMsg, &respf);
  WindowsDeleteString(hrm);
  if (respf) {
    FN(respf, 6, HRESULT(STDMETHODCALLTYPE *)(void *, INT32, void **))(respf, 200, &resp);
    rel(respf);
  }
  if (resp) {
    FN(resp, 8, GET)(resp, &resph);
    if (resph) {
      FN(resph, 8, GET)(resph, &col);
      test_bound_col(col, &IID_IVecMethod, 6, L"GET", L"POST", L"", "Resp.Allow");
      rel(col);
      FN(resph, 15, GET)(resph, &col);
      test_bound_col(col, &IID_IVecCh, 6, L"Basic realm=\"p\"", L"Bearer", L"@invalid", "Resp.ProxyAuthenticate");
      rel(col);
      FN(resph, 19, GET)(resph, &col);
      test_bound_col(col, &IID_IVecCh, 6, L"Basic realm=\"w\"", L"Digest", L"@invalid", "Resp.WwwAuthenticate");
      rel(col);
      rel(resph);
    }
    rel(resp);
  }

  rel(reqh);
  rel(client);

  test_shared_element_lifetime();

  RoUninitialize();
  check(!failures, "BATCH9C TYPED HEADERS MATRIX REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
