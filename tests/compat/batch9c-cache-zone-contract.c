#include <mime/win32/objbase.h>
#include <mime/win32/roapi.h>
#include <mime/win32/winbase.h>
#include <mime/win32/wininet.h>
#include <mime/win32/winrt_async.h>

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

static const GUID IID_IUriFactory = {
    0x44a9796f, 0x723e, 0x4fdf, {0xa2, 0x18, 0x03, 0x3e, 0x75, 0xb0, 0xc0, 0x84}};
static const GUID IID_IClientFactory = {
    0xc30c4eca, 0xe3fa, 0x4f99, {0xaf, 0xb4, 0x63, 0xcc, 0x65, 0x00, 0x94, 0x62}};
static const GUID IID_ICredFactory = {
    0x54ef13a1, 0xbf26, 0x47b5, {0x97, 0xdd, 0xde, 0x77, 0x9b, 0x7c, 0xad, 0x58}};

static HSTRING hs(const WCHAR *s) {
  HSTRING h = 0;
  WindowsCreateString(s, lstrlenW(s), &h);
  return h;
}
static void rel(void *p) {
  if (p)
    ((IUnknown *)p)->lpVtbl->Release(p);
}

static void *make_uri(const WCHAR *text) {
  HSTRING cls = hs(L"Windows.Foundation.Uri"), u = hs(text);
  void *f = 0, *out = 0;
  if (SUCCEEDED(RoGetActivationFactory(cls, &IID_IUriFactory, &f)) && f) {
    FN(f, 6, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, void **))(f, u, &out);
    rel(f);
  }
  WindowsDeleteString(u);
  WindowsDeleteString(cls);
  return out;
}

static AsyncStatus wait_op(void *op) {
  IAsyncInfo *info = 0;
  if (FAILED(((IUnknown *)op)->lpVtbl->QueryInterface(op, &IID_IAsyncInfo, (void **)&info)) || !info)
    return AsyncStatus_Error;
  AsyncStatus st = AsyncStatus_Started;
  for (int i = 0; i < 1000 && st == AsyncStatus_Started; i++) {
    info->lpVtbl->get_Status(info, &st);
    if (st == AsyncStatus_Started)
      Sleep(5);
  }
  rel(info);
  return st;
}

static HRESULT get_string(void *client, const WCHAR *url, WCHAR *buf, DWORD cap) {
  buf[0] = 0;
  void *uri = make_uri(url), *op = 0;
  if (!uri)
    return E_FAIL;
  HRESULT hr = FN(client, 11, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(client, uri, &op);
  rel(uri);
  if (FAILED(hr) || !op)
    return hr;
  wait_op(op);
  HSTRING out = 0;
  hr = FN(op, 10, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING *))(op, &out);
  if (SUCCEEDED(hr) && out)
    lstrcpynW(buf, WindowsGetStringRawBuffer(out, 0), (int)cap);
  WindowsDeleteString(out);
  rel(op);
  return hr;
}

static void test_cache_and_redirect_and_proxy(void) {
  InternetSetOptionW(0, INTERNET_OPTION_RESET_URLCACHE_SESSION, 0, 0);

  void *filter = 0, *cache = 0, *client = 0, *cfac = 0;
  HSTRING hf = hs(L"Windows.Web.Http.Filters.HttpBaseProtocolFilter");
  RoActivateInstance(hf, (IInspectable **)&filter);
  WindowsDeleteString(hf);
  HSTRING hc = hs(L"Windows.Web.Http.HttpClient");
  RoGetActivationFactory(hc, &IID_IClientFactory, &cfac);
  WindowsDeleteString(hc);
  FN(cfac, 6, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(cfac, filter, &client);
  rel(cfac);
  FN(filter, 12, GET)(filter, &cache); // get_CacheControl
  check(filter && cache && client, "filter + cache + client created");

  WCHAR out[256];
  // Reset server hit counters
  check(get_string(client, L"http://127.0.0.1:18449/cache-reset", out, 256) == S_OK && !lstrcmpW(out, L"reset-ok"),
        "server cache counters reset");

  // 1. OnlyFromCache (2) when not cached -> must fail WITHOUT hitting server!
  FN(cache, 7, HRESULT(STDMETHODCALLTYPE *)(void *, INT32))(cache, 2);
  check(FAILED(get_string(client, L"http://127.0.0.1:18449/cache-counter", out, 256)),
        "OnlyFromCache misses when uncached");
  FN(cache, 7, HRESULT(STDMETHODCALLTYPE *)(void *, INT32))(cache, 0);
  check(get_string(client, L"http://127.0.0.1:18449/cache-hits", out, 256) == S_OK && !lstrcmpW(out, L"0,0,0"),
        "OnlyFromCache miss made ZERO network requests");

  // 2. WriteBehavior = NoCache (1) -> fetches from server, does NOT populate cache!
  FN(cache, 9, HRESULT(STDMETHODCALLTYPE *)(void *, INT32))(cache, 1);
  check(get_string(client, L"http://127.0.0.1:18449/cache-nocache", out, 256) == S_OK && !lstrcmpW(out, L"nc=1"),
        "WriteBehavior=NoCache fetches from server");
  FN(cache, 7, HRESULT(STDMETHODCALLTYPE *)(void *, INT32))(cache, 2);
  check(FAILED(get_string(client, L"http://127.0.0.1:18449/cache-nocache", out, 256)),
        "WriteBehavior=NoCache left entry uncached for OnlyFromCache");
  FN(cache, 9, HRESULT(STDMETHODCALLTYPE *)(void *, INT32))(cache, 0);
  FN(cache, 7, HRESULT(STDMETHODCALLTYPE *)(void *, INT32))(cache, 0);

  // 3. Default write + read: first GET hits server (hit=1) and caches; second Default serves from cache (hit=1, server still 1);
  //    OnlyFromCache also serves cached (hit=1, server still 1).
  check(get_string(client, L"http://127.0.0.1:18449/cache-counter", out, 256) == S_OK && !lstrcmpW(out, L"hit=1"),
        "Default GET first fetch populates cache");
  check(get_string(client, L"http://127.0.0.1:18449/cache-counter", out, 256) == S_OK && !lstrcmpW(out, L"hit=1"),
        "Default GET fresh hit serves cached response");
  FN(cache, 7, HRESULT(STDMETHODCALLTYPE *)(void *, INT32))(cache, 2);
  check(get_string(client, L"http://127.0.0.1:18449/cache-counter", out, 256) == S_OK && !lstrcmpW(out, L"hit=1"),
        "OnlyFromCache serves cached response");
  FN(cache, 7, HRESULT(STDMETHODCALLTYPE *)(void *, INT32))(cache, 0);
  check(get_string(client, L"http://127.0.0.1:18449/cache-hits", out, 256) == S_OK && !lstrcmpW(out, L"1,0,1"),
        "fresh Default + OnlyFromCache hits made zero extra network requests");

  // 4. ReadBehavior = NoCache (3) bypasses cache and hits server (hit=2)
  FN(cache, 7, HRESULT(STDMETHODCALLTYPE *)(void *, INT32))(cache, 3);
  check(get_string(client, L"http://127.0.0.1:18449/cache-counter", out, 256) == S_OK && !lstrcmpW(out, L"hit=2"),
        "ReadBehavior=NoCache bypasses cache and fetches fresh hit=2");
  FN(cache, 7, HRESULT(STDMETHODCALLTYPE *)(void *, INT32))(cache, 2);
  check(get_string(client, L"http://127.0.0.1:18449/cache-counter", out, 256) == S_OK && !lstrcmpW(out, L"hit=2"),
        "cache updated to hit=2");

  // 5. ReadBehavior = MostRecent (1) sends If-None-Match and honors 304 returning cached body!
  FN(cache, 7, HRESULT(STDMETHODCALLTYPE *)(void *, INT32))(cache, 0);
  check(get_string(client, L"http://127.0.0.1:18449/cache-etag", out, 256) == S_OK && !lstrcmpW(out, L"etag-hit=1"),
        "initial etag fetch");
  FN(cache, 7, HRESULT(STDMETHODCALLTYPE *)(void *, INT32))(cache, 1);
  check(get_string(client, L"http://127.0.0.1:18449/cache-etag", out, 256) == S_OK && !lstrcmpW(out, L"etag-hit=1"),
        "MostRecent revalidated with 304 and returned cached body");
  FN(cache, 7, HRESULT(STDMETHODCALLTYPE *)(void *, INT32))(cache, 0);
  check(get_string(client, L"http://127.0.0.1:18449/cache-hits", out, 256) == S_OK && !lstrcmpW(out, L"2,2,1"),
        "MostRecent contacted server for 304 revalidation");

  // 6. AllowAutoRedirect = FALSE returns 302 directly without following
  FN(filter, 7, HRESULT(STDMETHODCALLTYPE *)(void *, BOOLEAN))(filter, FALSE); // put_AllowAutoRedirect
  void *u_red = make_uri(L"http://127.0.0.1:18449/redirect"), *rop = 0, *resp = 0;
  check(FN(client, 7, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(client, u_red, &rop) == S_OK && rop,
        "GetAsync(/redirect) with AllowAutoRedirect=FALSE");
  if (rop) {
    wait_op(rop);
    FN(rop, 10, GET)(rop, &resp);
    UINT32 code = 0;
    check(resp && FN(resp, 16, HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))(resp, &code) == S_OK && code == 302,
          "AllowAutoRedirect=FALSE returns raw 302 status");
    rel(resp);
    rel(rop);
  }
  rel(u_red);
  FN(filter, 7, HRESULT(STDMETHODCALLTYPE *)(void *, BOOLEAN))(filter, TRUE);

  // 7. Proxy auth (407 -> ProxyCredential Basic) & UseProxy=FALSE bypass
  HKEY k = 0;
  DWORD old_en = 0, old_en_sz = sizeof(old_en), old_en_t = 0;
  WCHAR old_srv[256] = {0}, old_ovr[256] = {0};
  DWORD old_srv_sz = sizeof(old_srv), old_ovr_sz = sizeof(old_ovr), old_srv_t = 0, old_ovr_t = 0;
  LONG had_en = -1, had_srv = -1, had_ovr = -1;
  if (!RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings", 0, 0, 0,
                       KEY_READ | KEY_WRITE, 0, &k, 0)) {
    had_en = RegQueryValueExW(k, L"ProxyEnable", 0, &old_en_t, (BYTE *)&old_en, &old_en_sz);
    had_srv = RegQueryValueExW(k, L"ProxyServer", 0, &old_srv_t, (BYTE *)old_srv, &old_srv_sz);
    had_ovr = RegQueryValueExW(k, L"ProxyOverride", 0, &old_ovr_t, (BYTE *)old_ovr, &old_ovr_sz);
    DWORD en = 1;
    const WCHAR srv[] = L"127.0.0.1:18449";
    RegSetValueExW(k, L"ProxyEnable", 0, REG_DWORD, (const BYTE *)&en, sizeof(en));
    RegSetValueExW(k, L"ProxyServer", 0, REG_SZ, (const BYTE *)srv, sizeof(srv));
    RegDeleteValueW(k, L"ProxyOverride");

    // Set ProxyCredential (user / pass) on filter (slot 20 = put_ProxyCredential)
    void *cred_fac = 0, *cred = 0;
    HSTRING hpc = hs(L"Windows.Security.Credentials.PasswordCredential");
    RoGetActivationFactory(hpc, &IID_ICredFactory, &cred_fac);
    WindowsDeleteString(hpc);
    if (cred_fac) {
      HSTRING r = hs(L"proxy"), u = hs(L"user"), pw = hs(L"pass");
      FN(cred_fac, 6, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, HSTRING, HSTRING, void **))(cred_fac, r, u, pw,
                                                                                                &cred);
      WindowsDeleteString(r);
      WindowsDeleteString(u);
      WindowsDeleteString(pw);
      rel(cred_fac);
    }
    check(cred && FN(filter, 20, PUT)(filter, cred) == S_OK, "set filter ProxyCredential");
    rel(cred);
    FN(cache, 7, HRESULT(STDMETHODCALLTYPE *)(void *, INT32))(cache, 3); // NoCache
    // UseProxy = TRUE -> goes through 127.0.0.1:18449 proxy, handles 407 Basic auth -> proxy-auth-ok
    check(get_string(client, L"http://127.0.0.1:18449/proxy-auth", out, 256) == S_OK &&
              !lstrcmpW(out, L"proxy-auth-ok:http://127.0.0.1:18449/proxy-auth"),
          "UseProxy=TRUE routes through proxy and authenticates 407 Basic");
    // UseProxy = FALSE (slot 24 = put_UseProxy) -> direct connection -> direct-no-proxy
    FN(filter, 24, HRESULT(STDMETHODCALLTYPE *)(void *, BOOLEAN))(filter, FALSE);
    check(get_string(client, L"http://127.0.0.1:18449/proxy-auth", out, 256) == S_OK &&
              !lstrcmpW(out, L"direct-no-proxy"),
          "UseProxy=FALSE bypasses proxy directly");
    FN(filter, 24, HRESULT(STDMETHODCALLTYPE *)(void *, BOOLEAN))(filter, TRUE);

    // Restore IE proxy settings
    if (!had_en)
      RegSetValueExW(k, L"ProxyEnable", 0, old_en_t, (const BYTE *)&old_en, old_en_sz);
    else
      RegDeleteValueW(k, L"ProxyEnable");
    if (!had_srv)
      RegSetValueExW(k, L"ProxyServer", 0, old_srv_t, (const BYTE *)old_srv, old_srv_sz);
    else
      RegDeleteValueW(k, L"ProxyServer");
    if (!had_ovr)
      RegSetValueExW(k, L"ProxyOverride", 0, old_ovr_t, (const BYTE *)old_ovr, old_ovr_sz);
    RegCloseKey(k);
  }

  rel(cache);
  rel(client);
  rel(filter);
}

static void test_wininet_zone_cookie_policy(void) {
  HMODULE urlmon = LoadLibraryW(L"urlmon.dll");
  HRESULT(WINAPI * create_sm)(void *, void **, DWORD) =
      urlmon ? (void *)GetProcAddress(urlmon, "CoInternetCreateSecurityManager") : 0;
  HRESULT(WINAPI * create_zm)(void *, void **, DWORD) =
      urlmon ? (void *)GetProcAddress(urlmon, "CoInternetCreateZoneManager") : 0;
  check(create_sm && create_zm, "urlmon security/zone manager exports");
  if (!create_sm || !create_zm)
    return;

  void *sm = 0, *zm = 0;
  DWORD zone = 99;
  check(create_sm(0, &sm, 0) == S_OK && sm, "CoInternetCreateSecurityManager");
  check(create_zm(0, &zm, 0) == S_OK && zm, "CoInternetCreateZoneManager");
  check(FN(sm, 5, HRESULT(STDMETHODCALLTYPE *)(void *, LPCWSTR, DWORD *, DWORD))(
            sm, L"http://127.0.0.1:18449/zone-set", &zone, 0) == S_OK &&
            zone <= 4,
        "MapUrlToZone(127.0.0.1)");

  DWORD orig_policy = 0;
  BOOL have_orig =
      SUCCEEDED(FN(zm, 7, HRESULT(STDMETHODCALLTYPE *)(void *, DWORD, DWORD, BYTE *, DWORD, DWORD))(
          zm, zone, 0x1A02, (BYTE *)&orig_policy, sizeof(orig_policy), 2 /* URLZONEREG_HKCU */));

  void *client = 0;
  HSTRING hc = hs(L"Windows.Web.Http.HttpClient");
  RoActivateInstance(hc, (IInspectable **)&client);
  WindowsDeleteString(hc);
  WCHAR out[256];

  // Disallow cookies in this zone -> Set-Cookie must NOT be stored!
  DWORD disallow = 3, allow = 0;
  check(FN(zm, 8, HRESULT(STDMETHODCALLTYPE *)(void *, DWORD, DWORD, BYTE *, DWORD, DWORD))(
            zm, zone, 0x1A02, (BYTE *)&disallow, sizeof(disallow), 2) == S_OK,
        "SetZoneActionPolicy(URLACTION_COOKIES, DISALLOW)");
  check(get_string(client, L"http://127.0.0.1:18449/zone-set", out, 256) == S_OK, "GET /zone-set under DISALLOW");
  check(get_string(client, L"http://127.0.0.1:18449/zone-echo", out, 256) == S_OK && !wcsstr(out, L"zc=zoneval"),
        "WinINet obeyed DISALLOW: Set-Cookie was rejected and not sent");

  // Allow cookies in this zone -> Set-Cookie stored and sent!
  check(FN(zm, 8, HRESULT(STDMETHODCALLTYPE *)(void *, DWORD, DWORD, BYTE *, DWORD, DWORD))(
            zm, zone, 0x1A02, (BYTE *)&allow, sizeof(allow), 2) == S_OK,
        "SetZoneActionPolicy(URLACTION_COOKIES, ALLOW)");
  check(get_string(client, L"http://127.0.0.1:18449/zone-set", out, 256) == S_OK, "GET /zone-set under ALLOW");
  check(get_string(client, L"http://127.0.0.1:18449/zone-echo", out, 256) == S_OK && wcsstr(out, L"zc=zoneval") != 0,
        "WinINet obeyed ALLOW: cookie stored and sent");

  // Disallow again -> existing cookie in jar must NOT be sent!
  check(FN(zm, 8, HRESULT(STDMETHODCALLTYPE *)(void *, DWORD, DWORD, BYTE *, DWORD, DWORD))(
            zm, zone, 0x1A02, (BYTE *)&disallow, sizeof(disallow), 2) == S_OK,
        "SetZoneActionPolicy(URLACTION_COOKIES, DISALLOW again)");
  check(get_string(client, L"http://127.0.0.1:18449/zone-echo", out, 256) == S_OK && !wcsstr(out, L"zc=zoneval"),
        "WinINet obeyed DISALLOW: existing cookie suppressed on send");

  // Restore original policy
  DWORD restore = have_orig ? orig_policy : allow;
  FN(zm, 8, HRESULT(STDMETHODCALLTYPE *)(void *, DWORD, DWORD, BYTE *, DWORD, DWORD))(
      zm, zone, 0x1A02, (BYTE *)&restore, sizeof(restore), 2);

  rel(client);
  rel(zm);
  rel(sm);
  FreeLibrary(urlmon);
}

void mainCRTStartup(void) {
  RoInitialize(RO_INIT_MULTITHREADED);
  test_cache_and_redirect_and_proxy();
  test_wininet_zone_cookie_policy();
  RoUninitialize();
  check(!failures, "BATCH9C CACHE ZONE CONTRACT REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
