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
static void rel(void *p) {
  if (p)
    ((IUnknown *)p)->lpVtbl->Release(p);
}
#define CALL(p, n, T) ((T)((*(void ***)(p))[n]))
typedef HRESULT(STDMETHODCALLTYPE *GETOBJ)(void *, void **);
typedef HRESULT(STDMETHODCALLTYPE *GET32)(void *, UINT32 *);
typedef HRESULT(STDMETHODCALLTYPE *GET64)(void *, UINT64 *);
static const GUID statics_iid = {
    0x2f41b260,
    0xb49f,
    0x428c,
    {0xaa, 0x0e, 0x84, 0x74, 0x4f, 0x49, 0xca, 0x95}};
static const GUID sys_iid = {0xd404ac21,
                             0xfc7d,
                             0x45f0,
                             {0x9a, 0x3f, 0x39, 0x20, 0x3a, 0xed, 0x9f, 0x7e}};
static void *factory(const WCHAR *n, const GUID *i) {
  HSTRING h = 0;
  WindowsCreateString(n, lstrlenW(n), &h);
  void *f = 0;
  check(RoGetActivationFactory(h, i, &f) == S_OK && f,
        "diagnostics activation");
  WindowsDeleteString(h);
  return f;
}
void mainCRTStartup(void) {
  RoInitialize(RO_INIT_MULTITHREADED);
  void *f = factory(L"Windows.System.Diagnostics.ProcessDiagnosticInfo",
                    &statics_iid);
  if (f) {
    void *p = 0, *list = 0;
    check(CALL(f, 6, GETOBJ)(f, &list) == S_OK && list, "process list");
    rel(list);
    check(CALL(f, 7, GETOBJ)(f, &p) == S_OK && p, "current process info");
    if (p) {
      UINT32 pid = 0;
      check(CALL(p, 6, GET32)(p, &pid) == S_OK && pid == GetCurrentProcessId(),
            "process identity");
      void *pages = VirtualAlloc(0, 1024 * 1024, MEM_COMMIT | MEM_RESERVE,
                                 PAGE_READWRITE);
      if (pages)
        for (unsigned i = 0; i < 1024 * 1024; i += 4096)
          ((volatile BYTE *)pages)[i] = 1;
      WCHAR path[260];
      GetTempPathW(260, path);
      lstrcatW(path, L"batch9-diag.tmp");
      HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, 0, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, 0);
      DWORD written = 0;
      char data[512] = {0};
      if (file != INVALID_HANDLE_VALUE) {
        WriteFile(file, data, sizeof(data), &written, 0);
        CloseHandle(file);
      }
      for (int slot = 10; slot <= 12; slot++) {
        void *u = 0, *r = 0;
        check(CALL(p, slot, GETOBJ)(p, &u) == S_OK && u, "usage object");
        if (u) {
          check(CALL(u, 6, GETOBJ)(u, &r) == S_OK && r, "usage report");
          if (r) {
            UINT64 n = 0;
            if (slot == 10) {
              check(CALL(r, 10, GET64)(r, &n) == S_OK && n >= 512,
                    "disk written bytes reflect I/O");
            }
            if (slot == 11) {
              check(CALL(r, 15, GET64)(r, &n) == S_OK && n >= 1024 * 1024,
                    "private bytes include committed memory");
            }
            if (slot == 12) {
              check(CALL(r, 6, GET64)(r, &n) == S_OK, "CPU kernel time units");
            }
            rel(r);
          }
          rel(u);
        }
      }
      DeleteFileW(path);
      if (pages)
        VirtualFree(pages, 0, MEM_RELEASE);
      rel(p);
    }
    rel(f);
  }
  f = factory(L"Windows.System.Diagnostics.SystemDiagnosticInfo", &sys_iid);
  if (f) {
    void *i = 0, *u = 0, *r = 0;
    check(CALL(f, 6, GETOBJ)(f, &i) == S_OK && i, "system info");
    if (i) {
      check(CALL(i, 6, GETOBJ)(i, &u) == S_OK && u, "system memory usage");
      if (u) {
        check(CALL(u, 6, GETOBJ)(u, &r) == S_OK && r, "system memory report");
        if (r) {
          UINT64 n = 0;
          check(CALL(r, 6, GET64)(r, &n) == S_OK && n > 0,
                "system physical memory");
          rel(r);
        }
        rel(u);
      }
      rel(i);
    }
    rel(f);
  }
  RoUninitialize();
  check(!failures, "BATCH9F DIAGNOSTICS REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
