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
typedef HRESULT(STDMETHODCALLTYPE *ISARCH)(void *, INT32, BOOLEAN *);
typedef HRESULT(STDMETHODCALLTYPE *GETARCH)(void *, INT32 *);
static const GUID statics_iid = {
    0x2f41b260,
    0xb49f,
    0x428c,
    {0xaa, 0x0e, 0x84, 0x74, 0x4f, 0x49, 0xca, 0x95}};
static const GUID sys_iid = {0xd404ac21,
                             0xfc7d,
                             0x45f0,
                             {0x9a, 0x3f, 0x39, 0x20, 0x3a, 0xed, 0x9f, 0x7e}};
static const GUID sys_statics2_iid = {
    0x79ded189, 0x6af9, 0x4da9, {0xa4, 0x22, 0x15, 0xf7, 0x32, 0x55, 0xb3, 0xeb}};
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
          UINT64 total = 0, available = 0, commit = 0;
          check(CALL(r, 6, GET64)(r, &total) == S_OK && total > 0,
                "system physical memory");
          check(CALL(r, 7, GET64)(r, &available) == S_OK &&
                    available > 0 && available < total,
                "system available memory");
          check(CALL(r, 8, GET64)(r, &commit) == S_OK && commit > 0,
                "system commit charge");
          rel(r);
        }
        rel(u);
      }
      check(CALL(i, 7, GETOBJ)(i, &u) == S_OK && u, "system cpu usage");
      if (u) {
        void *first = 0, *second = 0;
        check(CALL(u, 6, GETOBJ)(u, &first) == S_OK && first,
              "system cpu report");
        if (first) {
          UINT64 kernel = 0, user = 0, idle = 0;
          check(CALL(first, 6, GET64)(first, &kernel) == S_OK && kernel > 0,
                "cpu kernel includes idle");
          check(CALL(first, 7, GET64)(first, &user) == S_OK && kernel + user > 0,
                "cpu user time readable");
          check(CALL(first, 8, GET64)(first, &idle) == S_OK && idle > 0 &&
                    kernel >= idle,
                "cpu idle time bounded by kernel time");
          Sleep(40);
          check(CALL(u, 6, GETOBJ)(u, &second) == S_OK && second,
                "system cpu report advances");
          if (second) {
            UINT64 k2 = 0, u2 = 0, i2 = 0;
            check(CALL(second, 6, GET64)(second, &k2) == S_OK && k2 >= kernel,
                  "cpu kernel time monotonic");
            check(CALL(second, 7, GET64)(second, &u2) == S_OK && u2 >= user,
                  "cpu user time monotonic");
            check(CALL(second, 8, GET64)(second, &i2) == S_OK && i2 > idle,
                  "cpu idle time advances");
            rel(second);
          }
          rel(first);
        }
        rel(u);
      }
      rel(i);
    }
    void *s2 = 0;
    check(((IUnknown *)f)->lpVtbl->QueryInterface(f, &sys_statics2_iid, &s2) ==
                  S_OK &&
              s2,
          "system diagnostics statics2");
    if (s2) {
      SYSTEM_INFO native;
      INT32 preferred = -1;
      GetNativeSystemInfo(&native);
      check(CALL(s2, 7, GETARCH)(s2, &preferred) == S_OK &&
                preferred == native.wProcessorArchitecture,
            "preferred architecture is the machine's");
      BOOLEAN supported = FALSE;
      check(CALL(s2, 6, ISARCH)(s2, preferred, &supported) == S_OK && supported,
            "preferred architecture supported");
      if (sizeof(void *) == 8) {
        check(CALL(s2, 6, ISARCH)(s2, 0, &supported) == S_OK && supported,
              "x64 host runs the x86 guest");
      } else {
        check(CALL(s2, 6, ISARCH)(s2, 9, &supported) == S_OK && supported,
              "x86 guest sees the x64 host");
      }
      check(CALL(s2, 6, ISARCH)(s2, 999, &supported) == S_OK && !supported,
            "unknown architecture rejected");
      rel(s2);
    }
    rel(f);
  }
  RoUninitialize();
  check(!failures, "BATCH9F DIAGNOSTICS REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
