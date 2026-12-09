/* Independent WinRT client for the controlled loopback HTTP server on port
 * 18445. */
#include <mime/win32/roapi.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winrt_async.h>
static unsigned failures;
static volatile LONG completed;
static HANDLE done;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
static HSTRING hs(const WCHAR *s) {
  HSTRING h = 0;
  WindowsCreateString(s, lstrlenW(s), &h);
  return h;
}
static void rel(void *p) {
  if (p)
    ((IUnknown *)p)->lpVtbl->Release(p);
}
#define CALL(p, n, T) ((T)((*(void ***)(p))[n]))
typedef HRESULT(STDMETHODCALLTYPE *CREATE)(void *, HSTRING, void **);
typedef HRESULT(STDMETHODCALLTYPE *CREATEBUF)(void *, UINT32, void **);
typedef HRESULT(STDMETHODCALLTYPE *GETOBJ)(void *, void **);
typedef HRESULT(STDMETHODCALLTYPE *GET)(void *, UINT32 *);
typedef HRESULT(STDMETHODCALLTYPE *SETLEN)(void *, UINT32);
typedef HRESULT(STDMETHODCALLTYPE *SEND)(void *, void *, void **);
typedef HRESULT(STDMETHODCALLTYPE *PUTHANDLER)(void *, void *);
typedef HRESULT(STDMETHODCALLTYPE *INSERT)(void *, HSTRING, void *, BOOLEAN *);
typedef HRESULT(STDMETHODCALLTYPE *LOOK)(void *, HSTRING, void **);
static const GUID uri_factory = {
    0x44a9796f, 0x723e, 0x4fdf, {0xa2, 0x18, 3, 0x3e, 0x75, 0xb0, 0xc0, 0x84}};
static const GUID buffer_factory = {
    0x71af914d,
    0xc10f,
    0x484b,
    {0xbc, 0x50, 0x14, 0xbc, 0x62, 0x3b, 0x3a, 0x27}};
static const GUID byte_access = {
    0x905a0fef, 0xbc53, 0x11df, {0x8c, 0x49, 0, 0x1e, 0x4f, 0xc6, 0x86, 0xda}};
static const GUID map_iid = {0x1b0d3570,
                             0x0877,
                             0x5ec2,
                             {0x8a, 0x2c, 0x3b, 0x95, 0x39, 0x50, 0x6a, 0xca}};
static const GUID completed_iid = {
    0x98ab9acb, 0x38db, 0x588f, {0xa5, 0xf9, 0x9f, 0x48, 0x4b, 0x22, 0, 0xcd}};
static void *factory(const WCHAR *n, const GUID *i) {
  HSTRING s = hs(n);
  void *f = 0;
  check(RoGetActivationFactory(s, i, &f) == S_OK && f, "activation factory");
  WindowsDeleteString(s);
  return f;
}
static HRESULT STDMETHODCALLTYPE h_query(void *p, REFIID i, void **o) {
  if (!o)
    return E_POINTER;
  *o = 0;
  if (IsEqualIID(i, &IID_IUnknown) || IsEqualIID(i, &IID_IAgileObject) ||
      IsEqualIID(i, &completed_iid)) {
    *o = p;
    return S_OK;
  }
  return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE h_add(void *p) { return 2; }
static ULONG STDMETHODCALLTYPE h_release(void *p) { return 1; }
static HRESULT STDMETHODCALLTYPE h_invoke(void *p, void *op,
                                          AsyncStatus status) {
  InterlockedIncrement(&completed);
  SetEvent(done);
  return S_OK;
}
static const void *const h_vt[] = {h_query, h_add, h_release, h_invoke};
static const void *handler = h_vt;
static void prerequisites(void) {
  void *f = factory(L"Windows.Storage.Streams.Buffer", &buffer_factory);
  void *b = 0, *bytes = 0;
  if (f) {
    check(CALL(f, 6, CREATEBUF)(f, 16, &b) == S_OK && b, "Buffer capacity");
    rel(f);
  }
  if (!b)
    return;
  UINT32 n = 0;
  check(CALL(b, 6, GET)(b, &n) == S_OK && n == 16, "Buffer capacity read");
  check(CALL(b, 8, SETLEN)(b, 17) == E_INVALIDARG,
        "Buffer rejects length past capacity");
  check(CALL(b, 8, SETLEN)(b, 4) == S_OK, "Buffer length set");
  check(((IUnknown *)b)->lpVtbl->QueryInterface(b, &byte_access, &bytes) ==
            S_OK,
        "IBufferByteAccess");
  if (bytes) {
    BYTE *raw = 0;
    check(CALL(bytes, 3, GETOBJ)(bytes, (void **)&raw) == S_OK && raw,
          "stable byte pointer");
    if (raw) {
      raw[0] = 1;
      raw[3] = 4;
    }
    rel(bytes);
  }
  HSTRING cls = hs(L"Windows.Foundation.Collections.PropertySet");
  IInspectable *set = 0;
  check(RoActivateInstance(cls, &set) == S_OK && set, "PropertySet activation");
  WindowsDeleteString(cls);
  if (set) {
    void *m = 0, *v = 0, *view = 0;
    check(set->lpVtbl->QueryInterface(set, &map_iid, &m) == S_OK,
          "object map IID");
    if (m) {
      HSTRING key = hs(L"buffer");
      BOOLEAN replaced = TRUE;
      check(CALL(m, 10, INSERT)(m, key, b, &replaced) == S_OK && !replaced,
            "PropertySet stores arbitrary object");
      check(CALL(m, 9, GETOBJ)(m, &view) == S_OK && view,
            "PropertySet snapshot");
      rel(m);
      rel(set);
      set = 0;
      if (view) {
        check(CALL(view, 6, LOOK)(view, key, &v) == S_OK && v,
              "snapshot survives source release");
        rel(v);
        rel(view);
      }
      WindowsDeleteString(key);
    }
    rel(set);
  }
  rel(b);
}
static void http(BOOL cancel, BOOL invalid_cert) {
  HSTRING cls = hs(L"Windows.Web.Http.HttpClient");
  IInspectable *client = 0;
  check(RoActivateInstance(cls, &client) == S_OK && client,
        "native HttpClient activation");
  WindowsDeleteString(cls);
  if (!client)
    return;
  void *f = factory(L"Windows.Foundation.Uri", &uri_factory), *u = 0, *op = 0;
  if (f) {
    HSTRING url = hs(invalid_cert ? L"https://localhost:18443/" : cancel ? L"http://127.0.0.1:18445/slow" : L"http://127.0.0.1:18445/");
    check(CALL(f, 6, CREATE)(f, url, &u) == S_OK && u, "loopback Uri");
    WindowsDeleteString(url);
    rel(f);
  }
  if (u) {
    check(CALL(client, 11, SEND)(client, u, &op) == S_OK && op,
          "GetStringAsync starts");
    rel(u);
  }
  if (op) {
    IAsyncInfo *info = 0;
    check(((IUnknown *)op)
                      ->lpVtbl->QueryInterface(op, &IID_IAsyncInfo,
                                               (void **)&info) == S_OK &&
              info,
          "async info");
    completed = 0;
    ResetEvent(done);
    check(CALL(op, 8, PUTHANDLER)(op, &handler) == S_OK, "completion assigned");
    check(CALL(op, 8, PUTHANDLER)(op, &handler) == (HRESULT)0x80000018,
          "completion assigned only once");
    if (cancel && info)
      check(info->lpVtbl->Cancel(info) == S_OK, "cancel request");
    check(WaitForSingleObject(done, 8000) == WAIT_OBJECT_0,
          "completion received");
    check(completed == 1, "completed exactly once");
    if (info) {
      AsyncStatus status = AsyncStatus_Started;
      HRESULT error = 0;
      info->lpVtbl->get_Status(info, &status);
      info->lpVtbl->get_ErrorCode(info, &error);
      check(status == (invalid_cert ? AsyncStatus_Error : cancel ? AsyncStatus_Canceled : AsyncStatus_Completed),
            "async terminal status");
      if (!cancel && !invalid_cert) {
        HSTRING body = 0;
        check(CALL(op, 10, GETOBJ)(op, (void **)&body) == S_OK && body &&
                  lstrcmpW(WindowsGetStringRawBuffer(body, 0),
                           L"batch9-tls-ok") == 0,
              "HTTP body string");
        WindowsDeleteString(body);
      }
      info->lpVtbl->Close(info);
      rel(info);
    }
    rel(op);
  }
  rel(client);
}
void mainCRTStartup(void) {
  RoInitialize(RO_INIT_SINGLETHREADED);
  done = CreateEventW(0, TRUE, FALSE, 0);
  prerequisites();
  http(FALSE, FALSE);
  http(FALSE, TRUE);
  http(TRUE, FALSE);
  CloseHandle(done);
  RoUninitialize();
  check(!failures, "BATCH9C HTTP REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
