/* Independent public WinRT ABI probes; loopback fixture
 * gr-http-server.py:18449. */
#include <mime/win32/roapi.h>
#include <mime/win32/winbase.h>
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
typedef HRESULT(STDMETHODCALLTYPE *SEND)(void *, void *, void **);
typedef HRESULT(STDMETHODCALLTYPE *POST)(void *, void *, void *, void **);
typedef HRESULT(STDMETHODCALLTYPE *CREATE)(void *, HSTRING, void **);
static const GUID uri_iid = {
    0x44a9796f, 0x723e, 0x4fdf, {0xa2, 0x18, 3, 0x3e, 0x75, 0xb0, 0xc0, 0x84}};
static const GUID string_iid = {
    0x46649d5b,
    0x2e93,
    0x48eb,
    {0x8e, 0x61, 0x19, 0x67, 0x78, 0x78, 0xe5, 0x7f}};
static const GUID client2_iid = {
    0xcdd83348,
    0xe8b7,
    0x4cec,
    {0xb1, 0xb0, 0xdc, 0x45, 0x5f, 0xe7, 0x2c, 0x92}};
static HSTRING hs(const WCHAR *s) {
  HSTRING h = 0;
  WindowsCreateString(s, lstrlenW(s), &h);
  return h;
}
static void rel(void *p) {
  if (p)
    ((IUnknown *)p)->lpVtbl->Release(p);
}
static void *activate(const WCHAR *n) {
  HSTRING h = hs(n);
  void *p = 0;
  check(RoActivateInstance(h, (IInspectable **)&p) == S_OK && p,
        "activate runtime class");
  WindowsDeleteString(h);
  return p;
}
static void *create(const WCHAR *n, const GUID *i, const WCHAR *s) {
  HSTRING h = hs(n), v = hs(s);
  void *f = 0, *p = 0;
  HRESULT hr = RoGetActivationFactory(h, i, &f);
  if (hr == S_OK) {
    hr = FN(f, 6, CREATE)(f, v, &p);
    rel(f);
  }
  check(hr == S_OK && p, "factory creates input");
  WindowsDeleteString(h);
  WindowsDeleteString(v);
  return p;
}
typedef struct {
  INT32 stage;
  UINT64 sent;
  void *total_sent;
  UINT64 received;
  void *total_received;
  UINT32 retries;
} PROGRESS;
typedef struct {
  const void *vt;
  volatile LONG refs, calls;
  DWORD caller, last_thread;
  HANDLE event;
  UINT64 received;
  volatile LONG after;
  volatile LONG *terminal;
} HANDLER;
static ULONG STDMETHODCALLTYPE add(HANDLER *h) {
  return InterlockedIncrement(&h->refs);
}
static ULONG STDMETHODCALLTYPE release(HANDLER *h) {
  return InterlockedDecrement(&h->refs);
}
/* A test delegate supporting each closed delegate interface requested by the
 * async ABI. */
static HRESULT STDMETHODCALLTYPE query(HANDLER *h, REFIID i, void **o) {
  if (!o)
    return E_POINTER;
  *o = h;
  add(h);
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE complete(HANDLER *h, void *op, AsyncStatus s) {
  h->last_thread = GetCurrentThreadId();
  InterlockedIncrement(&h->calls);
  if (h->terminal)
    InterlockedExchange(h->terminal, 1);
  SetEvent(h->event);
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE progress(HANDLER *h, void *op, PROGRESS p) {
  if (h->terminal && *h->terminal)
    InterlockedIncrement(&h->after);
  h->last_thread = GetCurrentThreadId();
  h->received = p.received;
  InterlockedIncrement(&h->calls);
  SetEvent(h->event);
  return S_OK;
}
static const void *cv[] = {query, add, release, complete};
static const void *pv[] = {query, add, release, progress};
static HRESULT wait_result(void *op, void **out) {
  IAsyncInfo *info = 0;
  if (!op)
    return E_POINTER;
  HRESULT hr =
      ((IUnknown *)op)
          ->lpVtbl->QueryInterface(op, &IID_IAsyncInfo, (void **)&info);
  if (hr != S_OK)
    return hr;
  AsyncStatus s = AsyncStatus_Started;
  for (int n = 0; n < 1000 && s == AsyncStatus_Started; n++) {
    info->lpVtbl->get_Status(info, &s);
    if (s == AsyncStatus_Started)
      Sleep(10);
  }
  hr = FN(op, 10, GET)(op, out);
  rel(info);
  return hr;
}
static void string_get(void *client, const WCHAR *url, const WCHAR *expect) {
  void *u = create(L"Windows.Foundation.Uri", &uri_iid, url), *op = 0;
  HSTRING text = 0;
  if (u) {
    HRESULT hr = FN(client, 11, SEND)(client, u, &op);
    check(hr == S_OK && op, "GetStringAsync");
    if (op) {
      hr = wait_result(op, (void **)&text);
      check(hr == S_OK && text &&
                !lstrcmpW(WindowsGetStringRawBuffer(text, 0), expect),
            "exact server response body");
      WindowsDeleteString(text);
      rel(op);
    }
    rel(u);
  }
}
static void async_contract(void *client, BOOL cancel) {
  void *u = create(L"Windows.Foundation.Uri", &uri_iid,
                   L"http://127.0.0.1:18449/slow"),
       *op = 0;
  if (!u)
    return;
  check(FN(client, 11, SEND)(client, u, &op) == S_OK && op,
        "start delayed request");
  rel(u);
  if (!op)
    return;
  volatile LONG terminal = 0;
  HANDLER c = {
      cv, 1, 0,        GetCurrentThreadId(), 0, CreateEventW(0, TRUE, FALSE, 0),
      0,  0, &terminal};
  HANDLER p = {pv, 1, 0,        c.caller, 0, CreateEventW(0, TRUE, FALSE, 0),
               0,  0, &terminal};
  IAsyncInfo *info = 0;
  ((IUnknown *)op)->lpVtbl->QueryInterface(op, &IID_IAsyncInfo, (void **)&info);
  check(FN(op, 6, PUT)(op, &p) == S_OK, "register progress");
  check(FN(op, 6, PUT)(op, &p) == (HRESULT)0x80000018,
        "progress single registration");
  check(FN(op, 8, PUT)(op, &c) == S_OK, "register completed");
  check(FN(op, 8, PUT)(op, &c) == (HRESULT)0x80000018,
        "completed single registration");
  void *got = 0;
  check(FN(op, 7, GET)(op, &got) == S_OK && got == &p,
        "get Progress resolves original delegate");
  rel(got);
  got = 0;
  check(FN(op, 9, GET)(op, &got) == S_OK && got == &c,
        "get Completed resolves original delegate");
  rel(got);
  check(WaitForSingleObject(p.event, 5000) == 0,
        "progress arrives before terminal");
  if (cancel && info)
    check(info->lpVtbl->Cancel(info) == S_OK, "cancel in-flight request");
  check(WaitForSingleObject(c.event, 10000) == 0, "terminal callback arrives");
  Sleep(100);
  check(c.calls == 1 && p.calls > 0, "completion once and progress nonzero");
  check(c.last_thread != c.caller && p.last_thread != p.caller,
        "callbacks run on worker threads");
  check(p.after == 0, "no progress callback after terminal");
  AsyncStatus s = AsyncStatus_Started;
  if (info)
    info->lpVtbl->get_Status(info, &s);
  check(s == (cancel ? AsyncStatus_Canceled : AsyncStatus_Completed),
        "terminal matches cancellation");
  HSTRING body = 0;
  HRESULT hr = FN(op, 10, GET)(op, (void **)&body);
  if (!cancel) {
    UINT32 n = 0;
    WindowsGetStringRawBuffer(body, &n);
    check(hr == S_OK && n == 65536 && p.received == 65536,
          "body and final progress byte count");
  } else
    check(FAILED(hr) && !body, "canceled GetResults fails and clears output");
  WindowsDeleteString(body);
  if (info) {
    info->lpVtbl->Close(info);
    rel(info);
  }
  rel(op);
  for (int n = 0; n < 100 && (c.refs != 1 || p.refs != 1); n++)
    Sleep(10);
  check(c.refs == 1 && p.refs == 1,
        "operation releases both delegate references");
  CloseHandle(c.event);
  CloseHandle(p.event);
}
static void post_contract(void *client) {
  void *u = create(L"Windows.Foundation.Uri", &uri_iid,
                   L"http://127.0.0.1:18449/post"),
       *body = create(L"Windows.Web.Http.HttpStringContent", &string_iid,
                      L"post-body-123"),
       *op = 0, *response = 0, *content = 0, *read = 0;
  HSTRING text = 0;
  if (u && body) {
    check(FN(client, 12, POST)(client, u, body, &op) == S_OK,
          "PostAsync accepts body");
    if (op) {
      check(wait_result(op, &response) == S_OK && response, "POST response");
      if (response) {
        check(FN(response, 6, GET)(response, &content) == S_OK && content,
              "POST response content");
        if (content && FN(content, 10, GET)(content, &read) == S_OK) {
          check(wait_result(read, (void **)&text) == S_OK &&
                    !lstrcmpW(WindowsGetStringRawBuffer(text, 0),
                              L"post-body-123"),
                "POST body exact echo");
        }
      }
    }
  }
  WindowsDeleteString(text);
  rel(read);
  rel(content);
  rel(response);
  rel(op);
  rel(body);
  rel(u);
}
static void try_contract(void *c) {
  void *c2 = 0;
  check(((IUnknown *)c)->lpVtbl->QueryInterface(c, &client2_iid, &c2) == S_OK &&
            c2,
        "IHttpClient2 available");
  if (!c2)
    return;
  for (int failure = 0; failure < 2; failure++) {
    void *u = create(L"Windows.Foundation.Uri", &uri_iid,
                     failure ? L"http://127.0.0.1:18449/404"
                             : L"http://127.0.0.1:18449/final"),
         *op = 0, *r = 0;
    check(FN(c2, 11, SEND)(c2, u, &op) == S_OK && op,
          "TryGetStringAsync starts");
    if (op) {
      check(wait_result(op, &r) == S_OK && r, "Try result object even for 404");
      if (r) {
        BOOLEAN success = 2;
        HRESULT error = 1;
        check(FN(r, 9, HRESULT(STDMETHODCALLTYPE *)(void *, BOOLEAN *))(
                  r, &success) == S_OK &&
                  success == !failure,
              "Try Succeeded matches response");
        check(FN(r, 6, HRESULT(STDMETHODCALLTYPE *)(void *, HRESULT *))(
                  r, &error) == S_OK &&
                  (failure ? error == (HRESULT)0x80190194 : error == S_OK),
              "Try exact ExtendedError");
        if (!failure) {
          HSTRING value = 0;
          check(FN(r, 10, GET)(r, (void **)&value) == S_OK &&
                    !lstrcmpW(WindowsGetStringRawBuffer(value, 0),
                              L"redirect-ok"),
                "Try Value string");
          WindowsDeleteString(value);
        }
        rel(r);
      }
      rel(op);
    }
    rel(u);
  }
  rel(c2);
}
static void lifecycle(void *c) {
  void *ops[24] = {0};
  DWORD before = 0, after = 0;
  string_get(c, L"http://127.0.0.1:18449/final", L"redirect-ok");
  Sleep(100);
  check(GetProcessHandleCount(GetCurrentProcess(), &before),
        "baseline handle count");
  for (int n = 0; n < 24; n++) {
    void *u = create(L"Windows.Foundation.Uri", &uri_iid,
                     L"http://127.0.0.1:18449/final");
    HSTRING text = 0;
    check(FN(c, 11, SEND)(c, u, &ops[n]) == S_OK &&
              wait_result(ops[n], (void **)&text) == S_OK,
          "retain operation after reading content");
    WindowsDeleteString(text);
    rel(u);
  }
  Sleep(100);
  check(GetProcessHandleCount(GetCurrentProcess(), &after) &&
            after <= before + 2,
        "24 retained operations do not retain request handles");
  for (int n = 0; n < 24; n++)
    rel(ops[n]);
}
void mainCRTStartup(void) {
  for (int apartment = 0; apartment < 2; apartment++) {
    check(RoInitialize(apartment ? RO_INIT_MULTITHREADED
                                 : RO_INIT_SINGLETHREADED) == S_OK,
          "initialize apartment");
    void *c = activate(L"Windows.Web.Http.HttpClient");
    if (c) {
      async_contract(c, FALSE);
      async_contract(c, TRUE);
      post_contract(c);
      try_contract(c);
      lifecycle(c);
      string_get(c, L"http://127.0.0.1:18449/set-cookie", L"gr-ok");
      string_get(c, L"http://127.0.0.1:18449/cookie", L"gr_cookie=roundtrip");
      string_get(c, L"http://127.0.0.1:18449/redirect", L"redirect-ok");
      string_get(c, L"http://127.0.0.1:18449/gzip", L"decoded-ok");
      rel(c);
    }
    RoUninitialize();
  }
  check(!failures, "BATCH9C HTTP CONTRACT REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
