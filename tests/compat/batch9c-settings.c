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
  // 2e92f942: full iertutil feature control, browser paths, config, policy, brokers, fast mime
  if (ie) {
    DWORD(WINAPI * cfg_dword)(DWORD) = (void *)GetProcAddress(ie, (LPCSTR)793);
    BOOLEAN(WINAPI * cfg_bool)(DWORD) = (void *)GetProcAddress(ie, (LPCSTR)791);
    HRESULT(WINAPI * get_path)(const GUID *, DWORD, WCHAR *, DWORD) = (void *)GetProcAddress(ie, (LPCSTR)820);
    HRESULT(WINAPI * feat_val)(const GUID *, DWORD *) = (void *)GetProcAddress(ie, (LPCSTR)700);
    HRESULT(WINAPI * feat_en)(const GUID *) = (void *)GetProcAddress(ie, (LPCSTR)701);
    HRESULT(WINAPI * feat_en_ex)(const GUID *, DWORD) = (void *)GetProcAddress(ie, (LPCSTR)702);
    HRESULT(WINAPI * feat_dw)(const GUID *, const WCHAR *, DWORD *) = (void *)GetProcAddress(ie, (LPCSTR)703);
    BOOL(WINAPI * pol_present)(const char *, DWORD, DWORD) = (void *)GetProcAddress(ie, (LPCSTR)173);
    void(WINAPI * rel_keys)(void) = (void *)GetProcAddress(ie, (LPCSTR)169);
    HRESULT(WINAPI * user_broker)(void **) = (void *)GetProcAddress(ie, (LPCSTR)58);
    HRESULT(WINAPI * elev_broker)(const GUID *, const GUID *, void **) = (void *)GetProcAddress(ie, (LPCSTR)855);
    BOOL(WINAPI * fast_mime)(const char *, DWORD, char *, DWORD, DWORD *) =
        (void *)GetProcAddress(ie, "FastMimeGetFileExtension");
    check(cfg_dword && cfg_bool && get_path && feat_val && feat_en && feat_en_ex && feat_dw && pol_present &&
              rel_keys && user_broker && elev_broker && fast_mime,
          "2e92f942: all iertutil feature/path/policy/broker/mime exports present");
    if (cfg_dword && cfg_bool) {
      SetLastError(99);
      check(cfg_dword(0x1000002D) == 0 && GetLastError() == 0, "IeConfigDword(PROCESS_KIND) == 0");
      check(cfg_dword(0x1234) == 0 && GetLastError() == ERROR_INVALID_PARAMETER, "IeConfigDword invalid rejected");
      BOOL any_il = cfg_bool(0x20000004) || cfg_bool(0x20000005) || cfg_bool(0x20000006);
      check(any_il, "IeConfigBool reports process integrity level");
      check(!cfg_bool(0x20000003), "IeConfigBool AppContainer false for desktop test");
    }
    if (get_path) {
      static const GUID cache_file = {0xce85b054, 0xc71f, 0x4f34, {0xb8, 0xeb, 0x55, 0xbf, 0xf6, 0x1f, 0x05, 0x0a}};
      static const GUID cookie_file = {0xfbfca3c9, 0x5bfb, 0x4842, {0xab, 0xe9, 0x38, 0x9c, 0x94, 0x1d, 0x51, 0x94}};
      static const GUID bad_file = {0x11111111, 0x2222, 0x3333, {0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb}};
      WCHAR p1[512] = {0}, p2[512] = {0}, tiny[16] = {0};
      check(get_path(&cache_file, 0, tiny, 16) == E_INVALIDARG, "browser path cch < 260 rejected");
      check(get_path(&bad_file, 0, p1, 512) == (HRESULT)0x80070002L, "unknown browser file GUID NOT_FOUND");
      check(get_path(&cache_file, 0x10, p1, 512) == S_OK && p1[0] != 0, "browser cache profile path resolved");
      check(get_path(&cookie_file, 0x10, p2, 512) == S_OK && p2[0] != 0 && lstrcmpiW(p1, p2) != 0,
            "browser cookie profile path resolved distinct from cache");
    }
    if (feat_en && feat_en_ex && feat_val && feat_dw) {
      // FEATURE_IGNORE_MAPPINGS_FOR_CREDPOLICY default = 1 (enabled -> S_OK)
      static const GUID f_cred = {0x195f2d54, 0x396d, 0x47ad, {0xa7, 0x6a, 0xa4, 0xd7, 0x22, 0x85, 0xc0, 0x0a}};
      // FEATURE_ENABLE_TOKEN_BINDING non-boolean default = 2
      static const GUID f_tb = {0x68894248, 0xb459, 0x4b2c, {0xab, 0xbf, 0xc6, 0x83, 0x92, 0xe9, 0x7b, 0x18}};
      // FEATURE_DISALLOW_NULL_IN_RESPONSE_HEADERS boolean default = 0 -> override via HKCU preference "*"
      static const GUID f_nullhdr = {0x562ef509, 0x7d3a, 0x4001, {0xa7, 0xd2, 0x84, 0xdd, 0xd4, 0x09, 0x75, 0x8c}};
      // FEATURE_BUFFERBREAKING_818408 supports IeQueryFeatureDword
      static const GUID f_buf = {0x428bf17b, 0x00eb, 0x4359, {0xac, 0x87, 0x84, 0x41, 0x88, 0x17, 0x7b, 0x35}};
      static const GUID f_bad = {0xdeadbeef, 0x1234, 0x5678, {1, 2, 3, 4, 5, 6, 7, 8}};

      // Write HKCU FeatureControl "*" = 1 for f_nullhdr BEFORE first feat_en so open_feature_roots() sees HKCU key!
      HKEY fk = 0;
      DWORD one = 1;
      if (!RegCreateKeyExW(
              HKEY_CURRENT_USER,
              L"Software\\Microsoft\\Internet Explorer\\Main\\FeatureControl\\FEATURE_DISALLOW_NULL_IN_RESPONSE_HEADERS",
              0, 0, 0, KEY_WRITE, 0, &fk, 0)) {
        RegSetValueExW(fk, L"*", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
        RegCloseKey(fk);
      }
      check(feat_en(&f_nullhdr) == S_OK, "HKCU FeatureControl '*' override enables feature");
      RegDeleteKeyW(
          HKEY_CURRENT_USER,
          L"Software\\Microsoft\\Internet Explorer\\Main\\FeatureControl\\FEATURE_DISALLOW_NULL_IN_RESPONSE_HEADERS");

      check(feat_en(&f_cred) == S_OK, "default-enabled feature returns S_OK");
      check(feat_en(&f_bad) == E_INVALIDARG, "unknown feature returns E_INVALIDARG");
      check(feat_en(&f_tb) == E_FAIL, "non-boolean feature rejected by IsFeatureEnabled");
      DWORD v = 0;
      check(feat_val(&f_tb, &v) == S_OK && v == 2, "IeFeatureValue non-boolean default == 2");
      check(feat_val(&f_cred, &v) == E_INVALIDARG, "boolean feature rejected by IeFeatureValue");

      // IeQueryFeatureDword: unknown GUID -> E_UNEXPECTED; known GUID with Settings value -> reads exact DWORD
      check(feat_dw(&f_cred, L"Test", &v) == E_UNEXPECTED, "IeQueryFeatureDword rejects non-listed GUID");
      HKEY sk = 0;
      DWORD magic = 0x55aa1234;
      if (!RegCreateKeyExW(
              HKEY_CURRENT_USER,
              L"Software\\Microsoft\\Internet Explorer\\Main\\FeatureControl\\FEATURE_BUFFERBREAKING_818408\\Settings",
              0, 0, 0, KEY_WRITE, 0, &sk, 0)) {
        RegSetValueExW(sk, L"TestVal", 0, REG_DWORD, (const BYTE *)&magic, sizeof(magic));
        RegCloseKey(sk);
      }
      v = 0;
      check(feat_dw(&f_buf, L"TestVal", &v) == S_OK && v == magic, "IeQueryFeatureDword reads Settings DWORD");
      RegDeleteKeyW(
          HKEY_CURRENT_USER,
          L"Software\\Microsoft\\Internet Explorer\\Main\\FeatureControl\\FEATURE_BUFFERBREAKING_818408\\Settings");
      RegDeleteKeyW(
          HKEY_CURRENT_USER,
          L"Software\\Microsoft\\Internet Explorer\\Main\\FeatureControl\\FEATURE_BUFFERBREAKING_818408");
    }
    if (pol_present && rel_keys) {
      check(!pol_present("Software\\Policies\\Microsoft\\Internet Explorer\\Main", 1, 3),
            "absent HKCU IE Main policy key reports not present");
      check(pol_present("Software\\Policies\\OtherVendor\\Unknown", 1, 3),
            "unknown policy path defaults to present=TRUE");
      rel_keys();
    }
    if (user_broker && elev_broker) {
      void *b = (void *)0x1;
      check(user_broker(&b) == (HRESULT)0x8007064AL, "IeCoCreateUserBroker returns ERROR_BAD_CONFIGURATION");
      check(elev_broker(&shell, &IID_IUnknown, &b) == E_FAIL && !b,
            "IeGetBrowserElevationBroker returns E_FAIL and clears out");
    }
    if (fast_mime) {
      char ext[16] = {0};
      DWORD flag = 99;
      check(fast_mime("text/plain; charset=utf-8", 25, ext, sizeof(ext), &flag) && !lstrcmpA(ext, ".txt") && flag == 1,
            "FastMimeGetFileExtension strips params and returns .txt flag=1");
      check(fast_mime("application/json", 16, ext, sizeof(ext), &flag) && !lstrcmpA(ext, ".json") && flag == 0,
            "FastMimeGetFileExtension application/json -> .json");
      check(!fast_mime("application/x-unknown-mime", 26, ext, sizeof(ext), &flag),
            "FastMimeGetFileExtension unknown returns FALSE");
    }
  }
  if (url)
    FreeLibrary(url);
  if (ie)
    FreeLibrary(ie);
  CoUninitialize();
  check(!failures, "BATCH9C SETTINGS REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
