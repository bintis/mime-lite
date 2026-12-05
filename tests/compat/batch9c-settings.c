#include <mime/win32/objbase.h>
#include <mime/win32/winbase.h>
static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
typedef HRESULT(WINAPI *GET_VALUE)(const GUID *, DWORD, DWORD, void *, DWORD,
                                   BYTE **, DWORD *);
typedef HRESULT(WINAPI *SUFFIX)(const WCHAR *, DWORD *);
typedef HRESULT(WINAPI *CLASS_BITS)(const GUID *, LPCWSTR, LPCWSTR, DWORD,
                                    DWORD, LPCWSTR, void *, DWORD, void *,
                                    const GUID *, DWORD);
static const GUID mime_exclusions = {
    0xe7ad1d02,
    0xefe5,
    0x4d0d,
    {0xba, 0xc2, 0x9f, 0x3c, 0x8c, 0x8b, 0x75, 0x25}};
static const GUID shell = {
    0x13709620, 0xc279, 0x11ce, {0xa4, 0x9e, 0x44, 0x45, 0x53, 0x54, 0, 0}};
void mainCRTStartup(void) {
  CoInitializeEx(0, COINIT_MULTITHREADED);
  HMODULE ie = LoadLibraryW(L"iertutil.dll"), url = LoadLibraryW(L"urlmon.dll");
  GET_VALUE get = ie ? (void *)GetProcAddress(ie, (LPCSTR)650) : 0;
  SUFFIX suffix = ie ? (void *)GetProcAddress(ie, (LPCSTR)706) : 0;
  CLASS_BITS bits = url ? (void *)GetProcAddress(url, "AsyncGetClassBits") : 0;
  check(get && suffix && bits, "native settings and class-bits exports");
  if (get) {
    HKEY k = 0;
    LONG status = RegCreateKeyExW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings", 0,
        0, 0, KEY_READ | KEY_WRITE, 0, &k, 0);
    check(status == 0, "open fixture settings");
    if (!status) {
      BYTE old[4096];
      DWORD oldn = sizeof(old), oldt = 0;
      LONG saved = RegQueryValueExW(k, L"MimeExclusionListForCache", 0, &oldt,
                                    old, &oldn);
      check(saved == 0 || saved == ERROR_FILE_NOT_FOUND,
            "save previous setting");
      if (saved == 0 || saved == ERROR_FILE_NOT_FOUND) {
        const WCHAR text[] = L"batch9/local-value";
        check(RegSetValueExW(k, L"MimeExclusionListForCache", 0, REG_SZ,
                             (const BYTE *)text, sizeof(text)) == 0,
              "write controlled value");
        struct {
          WCHAR b[2];
          DWORD guard;
        } tiny = {{0, 0}, 0x12345678};
        check(get(&mime_exclusions, 2, 0, tiny.b, sizeof(tiny.b), 0, 0) ==
                      (HRESULT)0x800700ea &&
                  tiny.guard == 0x12345678,
              "short string reports more-data without overrun");
        WCHAR buf[64];
        check(get(&mime_exclusions, 2, 0, buf, sizeof(buf), 0, 0) == S_OK &&
                  !lstrcmpW(buf, text),
              "read setting through schema");
        DWORD n = 0;
        BYTE *allocated = 0;
        check(get(&mime_exclusions, 2, 0, 0, 0, &allocated, &n) == S_OK &&
                  n == sizeof(text) && allocated &&
                  !lstrcmpW((WCHAR *)allocated, text),
              "allocated setting and byte length");
        if (allocated)
          HeapFree(GetProcessHeap(), 0, allocated);
        const WCHAR unterminated[] = {L'A', L'B'};
        check(!RegSetValueExW(k, L"MimeExclusionListForCache", 0, REG_SZ,
                              (const BYTE *)unterminated, sizeof(unterminated)),
              "write nonterminated REG_SZ");
        BYTE guard[8];
        for (unsigned i = 0; i < sizeof(guard); i++)
          guard[i] = 0xa5;
        HRESULT bounded = get(&mime_exclusions, 2, 0, guard, 4, 0, 0);
        BOOL untouched = TRUE;
        for (unsigned i = 4; i < sizeof(guard); i++)
          untouched = untouched && guard[i] == 0xa5;
        check(bounded == (HRESULT)0x800700ea && untouched,
              "exact raw size leaves no NUL room: MORE_DATA and contiguous "
              "guard");
        WCHAR room[3] = {};
        check(get(&mime_exclusions, 2, 0, room, sizeof(room), 0, 0) == S_OK &&
                  room[0] == L'A' && room[1] == L'B' && room[2] == 0,
              "one extra WCHAR permits required terminator");
        if (!saved)
          RegSetValueExW(k, L"MimeExclusionListForCache", 0, oldt, old, oldn);
        else
          RegDeleteValueW(k, L"MimeExclusionListForCache");
      }
      RegCloseKey(k);
    }
  }
  if (suffix) {
    DWORD yes = 0;
    check(suffix(L"com", &yes) == S_OK && yes, "single-label public suffix");
    check(suffix(L"co.uk", &yes) == S_OK && yes, "listed multi-label suffix");
    check(suffix(L"example.com", &yes) == S_OK && !yes,
          "registrable domain is not public suffix");
    check(suffix(L"", &yes) == ERROR_INVALID_PARAMETER,
          "empty suffix rejected");
  }
  if (bits) {
    GUID missing = {0x92c33011,
                    0xb190,
                    0x42a6,
                    {0x91, 0x11, 0x77, 0x63, 0x88, 0x29, 0x70, 0xf0}};
    check(bits(&shell, 0, 0, 0, 0, 0, 0, CLSCTX_INPROC_SERVER, 0, &IID_IUnknown,
               0) == S_OK,
          "registered local class available");
    check(bits(&shell, 0, 0, 0xffffffff, 0, 0, 0, CLSCTX_INPROC_SERVER, 0,
               &IID_IUnknown, 0) == E_FAIL,
          "unsatisfied class version rejected");
    check(bits(&missing, 0, 0, 0, 0, L"https://invalid.example/no-code", 0,
               CLSCTX_INPROC_SERVER, 0, &IID_IUnknown, 0) == E_FAIL,
          "missing class does not fetch code");
  }
  if (url)
    FreeLibrary(url);
  if (ie)
    FreeLibrary(ie);
  CoUninitialize();
  check(!failures, "BATCH9C SETTINGS REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
