#include <mime/win32/objbase.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
BOOL WINAPI DecryptFileW(LPCWSTR, DWORD);
BOOL WINAPI EncryptFileW(LPCWSTR);
BOOL WINAPI FileEncryptionStatusW(LPCWSTR, LPDWORD);
static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
#define FN(p, n, T) ((T)((*(void ***)(p))[n]))
typedef struct {
  ULONG size;
  WCHAR name[260], description[200], icon[260];
  DWORD min, recommended, current, flags;
} ZA;
typedef HRESULT(WINAPI *CREATE)(void *, void **, DWORD);
typedef HRESULT(STDMETHODCALLTYPE *ATTR)(void *, DWORD, ZA *);
typedef HRESULT(STDMETHODCALLTYPE *POLICY)(void *, DWORD, DWORD, BYTE *, DWORD,
                                           DWORD);
typedef BOOL(WINAPI *INIT)(DWORD, const void **);
typedef DWORD(WINAPI *DECRYPT)(LPCWSTR, DWORD);
static void zones(void) {
  HMODULE m = LoadLibraryW(L"urlmon.dll");
  CREATE create =
      m ? (void *)GetProcAddress(m, "CoInternetCreateZoneManager") : 0;
  void *z = 0;
  check(create && create(0, &z, 0) == S_OK && z, "zone manager factory");
  if (!z)
    return;
  const WCHAR *expected[] = {L"Computer", L"Local intranet", L"Trusted sites",
                             L"Internet", L"Restricted sites"};
  for (DWORD i = 0; i < 5; i++) {
    ZA a = {sizeof(a)};
    WCHAR resource[260];
    check(LoadStringW(m, 4126 + i, resource, 260) > 0 &&
              !lstrcmpW(resource, expected[i]),
          "five zone resource names");
    check(FN(z, 3, ATTR)(z, i, &a) == S_OK && !lstrcmpW(a.name, resource) &&
              a.description[0],
          "zone name and description from localized default resource");
    DWORD value = i % 2 ? 3 : 0, got = 99;
    check(FN(z, 8, POLICY)(z, i, 0x1a02, (BYTE *)&value, 4, 2) == S_OK,
          "write per-zone cookie policy");
    check(FN(z, 7, POLICY)(z, i, 0x1a02, (BYTE *)&got, 4, 0) == S_OK &&
              got == value,
          "read same zone cookie policy");
    BYTE tiny[8];
    for (int j = 0; j < 8; j++)
      tiny[j] = 0xa5;
    BOOL bounded = FAILED(FN(z, 7, POLICY)(z, i, 0x1a02, tiny, 1, 0));
    for (int j = 1; j < 8; j++)
      bounded = bounded && tiny[j] == 0xa5;
    check(bounded, "policy one-byte output has contiguous guard");
  }
  const WCHAR *feature = L"Software\\Microsoft\\Internet "
                         L"Explorer\\Main\\FeatureControl\\FEATURE_READ_ZONE_"
                         L"STRINGS_FROM_REGISTRY";
  HKEY fk = 0, zk = 0;
  DWORD enabled = 1;
  WCHAR exe[1024];
  GetModuleFileNameW(0, exe, 1024);
  WCHAR *base = exe + lstrlenW(exe);
  while (base > exe && base[-1] != L'\\')
    base--;
  check(!RegCreateKeyExW(HKEY_CURRENT_USER, feature, 0, 0, 0, KEY_ALL_ACCESS, 0,
                         &fk, 0),
        "feature control fixture");
  check(!RegCreateKeyExW(HKEY_CURRENT_USER,
                         L"Software\\Microsoft\\Windows\\CurrentVersion\\Intern"
                         L"et Settings\\Zones\\0",
                         0, 0, 0, KEY_ALL_ACCESS, 0, &zk, 0),
        "zone override fixture");
  const WCHAR label[] = L"GR registry zone",
              description[] = L"GR registry description";
  if (fk && zk) {
    check(!RegSetValueExW(zk, L"DisplayName", 0, REG_SZ, (BYTE *)label,
                          sizeof(label)) &&
              !RegSetValueExW(zk, L"Description", 0, REG_SZ,
                              (BYTE *)description, sizeof(description)) &&
              !RegSetValueExW(fk, base, 0, REG_DWORD, (BYTE *)&enabled, 4),
          "enable per-executable registry names");
    ZA attr = {sizeof(attr)};
    check(FN(z, 3, ATTR)(z, 0, &attr) == S_OK && !lstrcmpW(attr.name, label) &&
              !lstrcmpW(attr.description, description),
          "FeatureControl selects registry names");
    enabled = 0;
    RegSetValueExW(fk, base, 0, REG_DWORD, (BYTE *)&enabled, 4);
    check(FN(z, 3, ATTR)(z, 0, &attr) == S_OK &&
              !lstrcmpW(attr.name, L"Computer"),
          "FeatureControl disabled restores resource default");
    RegDeleteValueW(fk, base);
    RegDeleteValueW(zk, L"DisplayName");
    RegDeleteValueW(zk, L"Description");
  }
  if (fk)
    RegCloseKey(fk);
  if (zk)
    RegCloseKey(zk);
  ZA bad = {sizeof(bad)};
  check(FN(z, 3, ATTR)(z, 0x7fffffff, &bad) == E_POINTER,
        "unknown zone returns E_POINTER");
  check(FN(z, 3, ATTR)(z, 0, 0) == E_INVALIDARG, "null zone output rejected");
  ((IUnknown *)z)->lpVtbl->Release(z);
  FreeLibrary(m);
}
static void efs(void) {
  WCHAR temp[MAX_PATH], file[MAX_PATH];
  GetTempPathW(MAX_PATH, temp);
  GetTempFileNameW(temp, L"grE", 0, file);
  HANDLE h =
      CreateFileW(file, GENERIC_READ | GENERIC_WRITE,
                  FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
  const char data[] = "unencrypted-fixture";
  DWORD n = 0;
  check(h != INVALID_HANDLE_VALUE && WriteFile(h, data, sizeof(data), &n, 0),
        "create independent plaintext fixture");
  if (h != INVALID_HANDLE_VALUE)
    CloseHandle(h);
  check(DecryptFileW(file, 0), "advapi DecryptFile on plaintext succeeds");
  DWORD status = 99;
  check(FileEncryptionStatusW(file, &status) && status == 6,
        "self-developed volume explicitly reports EFS unsupported");
  SetLastError(0);
  check(!EncryptFileW(file) && GetLastError() == ERROR_NOT_SUPPORTED,
        "encryption explicitly unsupported");
  SetLastError(0);
  check(!DecryptFileW(file, 1) && GetLastError() == ERROR_INVALID_PARAMETER,
        "DecryptFile reserved flag rejected");
  SetLastError(0);
  check(!DecryptFileW(0, 0) && GetLastError() == ERROR_INVALID_PARAMETER,
        "DecryptFile null rejected");
  HMODULE m = LoadLibraryW(L"feclient.dll");
  INIT init = m ? (void *)GetProcAddress(m, "FeClientInitialize") : 0;
  const void *info = 0;
  check(init && init(0x10000, &info) && info, "dispatch table returned");
  if (info) {
    const struct {
      DWORD revision;
      const void *const *table;
    } *p = info;
    check(p->revision == 0x10000 && p->table, "dispatch revision and pointer");
    if (p->table) {
      DECRYPT f = (DECRYPT)p->table[1];
      check(f(file, 0) == ERROR_SUCCESS &&
                f(file, 1) == ERROR_INVALID_PARAMETER,
            "slot 1 DecryptFile return codes");
    }
  }
  h = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
  char actual[sizeof(data)] = {0};
  n = 0;
  check(h != INVALID_HANDLE_VALUE &&
            ReadFile(h, actual, sizeof(actual), &n, 0) && n == sizeof(data) &&
            !lstrcmpA(actual, data),
        "plaintext content preserved");
  if (h != INVALID_HANDLE_VALUE)
    CloseHandle(h);
  DeleteFileW(file);
  SetLastError(0);
  check(!DecryptFileW(file, 0) && GetLastError() == ERROR_FILE_NOT_FOUND,
        "DecryptFile missing path exact error");
  if (m)
    FreeLibrary(m);
}
void mainCRTStartup(void) {
  CoInitializeEx(0, COINIT_MULTITHREADED);
  zones();
  efs();
  CoUninitialize();
  check(!failures, "BATCH9C ZONE EFS CONTRACT REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
