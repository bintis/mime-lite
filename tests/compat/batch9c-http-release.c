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

static const GUID IID_IUriFactory = {
    0x44a9796f, 0x723e, 0x4fdf, {0xa2, 0x18, 0x03, 0x3e, 0x75, 0xb0, 0xc0, 0x84}};
static const GUID IID_IRequestFactory = {
    0x5bac994e, 0x3886, 0x412e, {0xae, 0xc3, 0x52, 0xec, 0x7f, 0x25, 0x61, 0x6f}};
static const GUID IID_IMethodStatics = {
    0x64d171f0, 0xd99a, 0x4153, {0x8d, 0xc6, 0xd6, 0x8c, 0xc4, 0xcc, 0xe3, 0x17}};
static const GUID IID_IBufferFactory = {
    0x71af914d, 0xc10f, 0x484b, {0xbc, 0x50, 0x14, 0xbc, 0x62, 0x3b, 0x3a, 0x27}};

static HSTRING hs(const WCHAR *s) {
  HSTRING h = 0;
  WindowsCreateString(s, lstrlenW(s), &h);
  return h;
}
static void rel(void *p) {
  if (p)
    ((IUnknown *)p)->lpVtbl->Release(p);
}

/* Probe WinINet's internal handle table directly via its lowest-free-slot allocation.
 * In guest/wininet/handle.c: Handle = (generation << 16) | ((slot + 1) << 2).
 * Each leaked TRANSFER keeps 2 HINTERNET slots (Connection + Request). */
static DWORD probe_free_slot(void) {
  HINTERNET h = InternetOpenW(L"slot-probe", INTERNET_OPEN_TYPE_DIRECT, 0, 0, 0);
  if (!h)
    return 0xFFFFFFFFu;
  DWORD slot = (DWORD)((((ULONG_PTR)h) >> 2) & 0x3FFFu) - 1;
  InternetCloseHandle(h);
  return slot;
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

void mainCRTStartup(void) {
  RoInitialize(RO_INIT_MULTITHREADED);

  void *client = 0;
  HSTRING hc = hs(L"Windows.Web.Http.HttpClient");
  check(RoActivateInstance(hc, (IInspectable **)&client) == S_OK && client, "activate HttpClient");
  WindowsDeleteString(hc);
  if (!client)
    ExitProcess(1);

  void *uri_ok = make_uri(L"http://127.0.0.1:18449/final");
  void *uri_big = make_uri(L"http://127.0.0.1:18449/large-stream");

  // Warm up client session so its 1 session HINTERNET occupies slot 0
  {
    void *op = 0;
    check(FN(client, 11, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(client, uri_ok, &op) == S_OK && op,
          "warmup GetStringAsync");
    if (op) {
      check(wait_op(op) == AsyncStatus_Completed, "warmup completed");
      HSTRING text = 0;
      check(FN(op, 10, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING *))(op, &text) == S_OK, "warmup GetResults");
      WindowsDeleteString(text);
      rel(op);
    }
  }

  DWORD base_slot = probe_free_slot();
  check(base_slot != 0xFFFFFFFFu && base_slot <= 2, "baseline WinINet free slot after warmup");

  // Test 1: Retain 24 completed GetStringAsync operations (GetResults called, ops NOT released!)
  // Without 4f2b60dc, send->Live keeps 24*2 = 48 HINTERNET handles occupied, shifting slot >= base_slot + 48.
  // With 4f2b60dc, send->Live is released before Finish, so free slot stays at base_slot!
  void *ops[24] = {0};
  for (int i = 0; i < 24; i++) {
    FN(client, 11, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(client, uri_ok, &ops[i]);
    if (ops[i]) {
      wait_op(ops[i]);
      HSTRING text = 0;
      FN(ops[i], 10, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING *))(ops[i], &text);
      WindowsDeleteString(text);
    }
  }
  DWORD slot_while_24_retained = probe_free_slot();
  check(slot_while_24_retained == base_slot,
        "24 retained completed ops hold 0 WinINet HINTERNET handles (4f2b60dc)");
  for (int i = 0; i < 24; i++)
    rel(ops[i]);

  // Test 2: HEADERS_READ (HttpCompletionOption = 1) retains TRANSFER until content is read to EOF,
  // then releases HINTERNET immediately EVEN WHILE op and response remain alive!
  void *mstat = 0, *mget = 0, *rfac = 0, *req = 0;
  HSTRING hm = hs(L"Windows.Web.Http.HttpMethod"), hr = hs(L"Windows.Web.Http.HttpRequestMessage");
  RoGetActivationFactory(hm, &IID_IMethodStatics, &mstat);
  RoGetActivationFactory(hr, &IID_IRequestFactory, &rfac);
  WindowsDeleteString(hm);
  WindowsDeleteString(hr);
  if (mstat) {
    FN(mstat, 7, GET)(mstat, &mget); // get_Get
    rel(mstat);
  }
  if (rfac && mget) {
    FN(rfac, 6, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void *, void **))(rfac, mget, uri_big, &req);
    rel(rfac);
  }
  rel(mget);

  void *hdr_op = 0, *hdr_resp = 0, *hdr_content = 0;
  check(req && FN(client, 15, HRESULT(STDMETHODCALLTYPE *)(void *, void *, INT32, void **))(client, req, 1, &hdr_op) ==
                   S_OK &&
            hdr_op,
        "SendRequestAsync(ResponseHeadersRead)");
  if (hdr_op) {
    check(wait_op(hdr_op) == AsyncStatus_Completed, "HEADERS_READ completed");
    check(FN(hdr_op, 10, GET)(hdr_op, &hdr_resp) == S_OK && hdr_resp, "HEADERS_READ GetResults");
    DWORD slot_before_read = probe_free_slot();
    check(slot_before_read >= base_slot + 2,
          "HEADERS_READ keeps Connection+Request HINTERNET live before body read");
    if (hdr_resp) {
      FN(hdr_resp, 6, GET)(hdr_resp, &hdr_content); // get_Content
      if (hdr_content) {
        void *rop = 0;
        check(FN(hdr_content, 10, GET)(hdr_content, &rop) == S_OK && rop, "ReadAsStringAsync on HEADERS_READ content");
        if (rop) {
          check(wait_op(rop) == AsyncStatus_Completed, "ReadAsStringAsync completed");
          HSTRING body = 0;
          check(FN(rop, 10, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING *))(rop, &body) == S_OK &&
                    WindowsGetStringLen(body) == 32768,
                "ReadAsStringAsync read full 32768 bytes");
          WindowsDeleteString(body);
          rel(rop);
        }
      }
    }
    DWORD slot_after_read = probe_free_slot();
    check(slot_after_read == base_slot,
          "HEADERS_READ releases WinINet HINTERNET immediately after EOF while op & response stay alive");
    rel(hdr_content);
    rel(hdr_resp);
    rel(hdr_op);
  }
  rel(req);

  // Test 3: GetInputStreamAsync keeps TRANSFER live until stream is read to EOF / closed
  void *sop = 0, *stream = 0;
  check(FN(client, 10, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(client, uri_big, &sop) == S_OK && sop,
        "GetInputStreamAsync");
  if (sop) {
    check(wait_op(sop) == AsyncStatus_Completed, "GetInputStreamAsync completed");
    check(FN(sop, 10, GET)(sop, &stream) == S_OK && stream, "GetInputStreamAsync GetResults");
    DWORD slot_stream_open = probe_free_slot();
    check(slot_stream_open >= base_slot + 2, "open input stream holds WinINet HINTERNET slots");
    if (stream) {
      void *closable = 0;
      if (SUCCEEDED(((IUnknown *)stream)->lpVtbl->QueryInterface(stream, &IID_IClosable, &closable)) && closable) {
        FN(closable, 6, HRESULT(STDMETHODCALLTYPE *)(void *))(closable);
        rel(closable);
      }
    }
    DWORD slot_stream_closed = probe_free_slot();
    check(slot_stream_closed == base_slot,
          "closing input stream releases WinINet HINTERNET slots while op & stream stay referenced");
    rel(stream);
    rel(sop);
  }

  rel(uri_big);
  rel(uri_ok);
  rel(client);
  RoUninitialize();
  check(!failures, "BATCH9C HTTP RELEASE REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
