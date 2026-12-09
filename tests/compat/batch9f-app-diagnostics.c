#include <mime/win32/roapi.h>
#include <mime/win32/winbase.h>
#define CALL(p, n, T) ((T)((*(void ***)(p))[n]))
typedef HRESULT(STDMETHODCALLTYPE *OBJ)(void *, void **);
typedef HRESULT(STDMETHODCALLTYPE *NUM)(void *, UINT32 *);
typedef HRESULT(STDMETHODCALLTYPE *ACTION)(void *);
typedef HRESULT(STDMETHODCALLTYPE *ADD)(void *, void *, INT64 *);
typedef HRESULT(STDMETHODCALLTYPE *REMOVE)(void *, INT64);
static unsigned failures, completed, stopped;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
static void rel(void *p) {
  if (p)
    ((IUnknown *)p)->lpVtbl->Release(p);
}
static const IID statics = {0xce6925bf,
                            0x10ca,
                            0x40c8,
                            {0xa9, 0xca, 0xc5, 0xc9, 0x65, 0x01, 0x86, 0x6e}},
                 statics2 = {0x05b24b86,
                             0x1000,
                             0x4c90,
                             {0xbb, 0x9f, 0x72, 0x35, 0x07, 0x1c, 0x50, 0xfe}};
typedef struct HANDLER {
  const void *const *vt;
  LONG refs;
  BOOL stop_on_call, release_on_call;
  void **owned;
} HANDLER;
static HRESULT STDMETHODCALLTYPE query(HANDLER *h, REFIID i, void **o) {
  if (!o)
    return E_POINTER;
  *o = h;
  InterlockedIncrement(&h->refs);
  return S_OK;
}
static ULONG STDMETHODCALLTYPE addref(HANDLER *h) {
  return InterlockedIncrement(&h->refs);
}
static ULONG STDMETHODCALLTYPE release(HANDLER *h) {
  return InterlockedDecrement(&h->refs);
}
static HRESULT STDMETHODCALLTYPE invoke(HANDLER *h, void *sender, void *args) {
  if (h->stop_on_call) {
    completed++;
    check(CALL(sender, 16, ACTION)(sender) == S_OK, "reentrant watcher stop");
  } else
    stopped++;
  if (h->release_on_call && h->owned && *h->owned) {
    void *p = *h->owned;
    *h->owned = 0;
    rel(p);
  }
  return S_OK;
}
static const void *const vtbl[] = {query, addref, release, invoke};
void mainCRTStartup(void) {
  RoInitialize(RO_INIT_MULTITHREADED);
  HSTRING name = 0;
  WindowsCreateString(L"Windows.System.AppDiagnosticInfo",
                      lstrlenW(L"Windows.System.AppDiagnosticInfo"), &name);
  void *f = 0;
  check(RoGetActivationFactory(name, &statics, &f) == S_OK && f,
        "app diagnostic statics activation");
  WindowsDeleteString(name);
  if (f) {
    void *op = 0, *list = 0;
    check(CALL(f, 6, OBJ)(f, &op) == S_OK && op, "request app info async");
    if (op) {
      check(CALL(op, 8, OBJ)(op, &list) == S_OK && list, "app vector result");
      if (list) {
        UINT32 n = 0;
        check(CALL(list, 7, NUM)(list, &n) == S_OK, "app vector size");
        rel(list);
      }
      rel(op);
    }
    void *f2 = 0;
    check(((IUnknown *)f)->lpVtbl->QueryInterface(f, &statics2, &f2) == S_OK &&
              f2,
          "app diagnostic statics2");
    if (f2) {
      op = 0;
      check(CALL(f2, 7, OBJ)(f2, &op) == S_OK && op,
            "request diagnostic access");
      if (op) {
        UINT32 access = 0;
        check(CALL(op, 8, NUM)(op, &access) == S_OK && access == 3,
              "desktop process access allowed");
        rel(op);
      }
      void *w = 0;
      /* Also test RequestInfoForPackageAsync (slot 8) and RequestInfoForAppAsync (slot 9) */
      typedef HRESULT(STDMETHODCALLTYPE *REQ_STR)(void *, HSTRING, void **);
      HSTRING pkg = 0, aumid = 0;
      WindowsCreateString(L"Mime.NonExistent.Pkg", 20, &pkg);
      WindowsCreateString(L"Mime.NonExistent!App", 20, &aumid);
      op = 0;
      check(CALL(f2, 8, REQ_STR)(f2, pkg, &op) == S_OK && op, "RequestInfoForPackageAsync succeeds");
      if (op) {
        list = 0;
        check(CALL(op, 8, OBJ)(op, &list) == S_OK && list, "RequestInfoForPackageAsync returns vector");
        rel(list);
        rel(op);
      }
      op = 0;
      check(CALL(f2, 10, REQ_STR)(f2, aumid, &op) == S_OK && op, "RequestInfoForAppAsync(aumid) succeeds");
      if (op) {
        list = 0;
        check(CALL(op, 8, OBJ)(op, &list) == S_OK && list, "RequestInfoForAppAsync returns vector");
        rel(list);
        rel(op);
      }
      WindowsDeleteString(pkg);
      WindowsDeleteString(aumid);

      check(CALL(f2, 6, OBJ)(f2, &w) == S_OK && w, "watcher creation");
      if (w) {
        UINT32 status = 99;
        check(CALL(w, 14, NUM)(w, &status) == S_OK && status == 0,
              "watcher initially created");
        check(CALL(w, 16, ACTION)(w) == (HRESULT)0x8000000EL,
              "stopping watcher before Start returns E_ILLEGAL_METHOD_CALL");
        HANDLER done = {vtbl, 1, TRUE, FALSE, 0},
                stop = {vtbl, 1, FALSE, FALSE, 0};
        INT64 td = 0, ts = 0;
        check(CALL(w, 10, ADD)(w, &done, &td) == S_OK &&
                  CALL(w, 12, ADD)(w, &stop, &ts) == S_OK,
              "subscribe watcher callbacks");
        check(CALL(w, 15, ACTION)(w) == S_OK && completed == 1 && stopped == 1,
              "enumeration and reentrant stop exactly once");
        check(CALL(w, 14, NUM)(w, &status) == S_OK && status == 4,
              "reentrant stop state preserved");
        done.release_on_call = TRUE;
        done.owned = &w;
        void *call = w;
        check(CALL(call, 15, ACTION)(call) == S_OK && !w && completed == 2 &&
                  stopped == 2,
              "callback releases last external watcher reference safely");
        check(done.refs == 1 && stop.refs == 1,
              "watcher releases handler references");
      }
      rel(f2);
    }
    rel(f);
  }
  RoUninitialize();
  check(!failures, "BATCH9F APP DIAGNOSTICS REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
