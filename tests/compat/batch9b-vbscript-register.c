/* vbscript's DllRegisterServer leaves the RegExp registration of the machine
 * alone: windows registers that class elsewhere, so registering and
 * unregistering the dll must not create or delete it. */
#include <mime/win32/winbase.h>
static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
typedef HRESULT(WINAPI *DLLREGISTER)(void);
static const WCHAR regexp[] = L"Software\\Classes\\VBScript.RegExp";
static const WCHAR regexp_clsid[] =
    L"Software\\Classes\\CLSID\\{3F4DACA4-160D-11D2-A8E9-00104B365C9F}";
static const WCHAR own_clsid[] =
    L"Software\\Classes\\CLSID\\{B54F3741-5B07-11cf-A4B0-00AA004A55E8}";
static const WCHAR own_progid[] = L"Software\\Classes\\VBScript";
static BOOL exists(const WCHAR *path) {
  HKEY k = 0;
  LONG e = RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &k);
  if (k)
    RegCloseKey(k);
  return e == 0;
}
static BOOL string_is(const WCHAR *path, const WCHAR *name, const WCHAR *want) {
  HKEY k = 0;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &k))
    return FALSE;
  WCHAR value[128] = {0};
  DWORD type = 0, bytes = sizeof(value) - sizeof(WCHAR);
  LONG e = RegQueryValueExW(k, name, 0, &type, (BYTE *)value, &bytes);
  RegCloseKey(k);
  return e == 0 && type == REG_SZ && lstrcmpW(value, want) == 0;
}
static BOOL put(const WCHAR *path, const WCHAR *name, const WCHAR *value) {
  HKEY k = 0;
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, path, 0, 0, 0, KEY_WRITE, 0, &k, 0))
    return FALSE;
  LONG e = RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)value,
                          (lstrlenW(value) + 1) * sizeof(WCHAR));
  RegCloseKey(k);
  return e == 0;
}
void mainCRTStartup(void) {
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, regexp);
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, regexp_clsid);
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, own_clsid);
  HMODULE module = LoadLibraryW(L"vbscript.dll");
  check(module != 0, "vbscript module loads");
  DLLREGISTER reg = 0, unreg = 0;
  if (module) {
    reg = (DLLREGISTER)GetProcAddress(module, "DllRegisterServer");
    unreg = (DLLREGISTER)GetProcAddress(module, "DllUnregisterServer");
  }
  check(reg && unreg, "registration entry points");
  if (reg && unreg) {
    check(reg() == S_OK, "DllRegisterServer succeeds");
    check(exists(own_clsid), "own class registered");
    check(string_is(own_clsid, 0, L"VB Script Language"), "own class name");
    check(exists(own_progid), "own progid registered");
    check(!exists(regexp), "RegExp progid left to the registry");
    check(!exists(regexp_clsid), "RegExp class left to the registry");
    check(put(regexp, 0, L"MimeSentinel") && put(regexp, L"MimeKeep", L"1"),
          "pre-existing RegExp progid");
    check(put(regexp_clsid, 0, L"MimeSentinelClass"),
          "pre-existing RegExp class");
    check(reg() == S_OK, "second DllRegisterServer succeeds");
    check(string_is(regexp, 0, L"MimeSentinel") &&
              string_is(regexp, L"MimeKeep", L"1"),
          "register keeps an existing RegExp progid");
    check(string_is(regexp_clsid, 0, L"MimeSentinelClass"),
          "register keeps an existing RegExp class");
    check(unreg() == S_OK, "DllUnregisterServer succeeds");
    check(!exists(own_clsid) && !exists(own_progid),
          "own classes unregistered");
    check(string_is(regexp, 0, L"MimeSentinel") &&
              string_is(regexp, L"MimeKeep", L"1"),
          "unregister keeps an existing RegExp progid");
    check(string_is(regexp_clsid, 0, L"MimeSentinelClass"),
          "unregister keeps an existing RegExp class");
  }
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, regexp);
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, regexp_clsid);
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, own_clsid);
  if (module)
    FreeLibrary(module);
  check(!failures, "BATCH9B VBSCRIPT REGISTRATION REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
