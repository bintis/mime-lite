#include <mime/ntapi.h>
#include <mime/win32/winbase.h>
static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
typedef struct {
  DWORD low;
  LONG high;
  DWORD attributes;
} PRIV;
typedef struct {
  DWORD count;
  PRIV values[3];
} PRIVS;
DECLSPEC_IMPORT NTSTATUS NTAPI NtAdjustPrivilegesToken(HANDLE, BOOLEAN, PVOID,
                                                       ULONG, PVOID, PULONG);
static BOOL privileges(HANDLE token, DWORD backup, DWORD restore) {
  PRIVS p = {3, {{17, 0, backup}, {18, 0, restore}, {8, 0, 0}}};
  return NtAdjustPrivilegesToken(token, FALSE, &p, 0, 0, 0) == 0;
}
static void grant(DWORD requested, DWORD expected, BOOL read, BOOL write) {
  HKEY k = 0;
  LONG err = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MimeBatch9Backup",
                             0, 0, 4, requested, 0, &k, 0);
  check(err == 0 && k,
        "privileged backup/restore open ignores requested rights");
  if (k) {
    BYTE b[128] = {0};
    check(NtQueryObject(k, 0, b, 56, 0) == 0 && *(DWORD *)(b + 4) == expected,
          "granted rights are privilege-derived");
    DWORD val = 0, n = 4;
    check((RegQueryValueExW(k, L"value", 0, 0, (BYTE *)&val, &n) == 0) == read,
          "read permission follows backup privilege");
    val = 123;
    check((RegSetValueExW(k, L"value", 0, REG_DWORD, (BYTE *)&val, 4) == 0) ==
              write,
          "write permission follows restore privilege");
    RegCloseKey(k);
  }
}
void mainCRTStartup(void) {
  HANDLE token = 0;
  check(NtOpenProcessToken(GetCurrentProcess(), 0x28, &token) == 0,
        "open token to control test privileges");
  HKEY k = 0;
  check(RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MimeBatch9Backup", 0, 0,
                        0, KEY_ALL_ACCESS, 0, &k, 0) == 0,
        "create disposable registry fixture");
  if (k) {
    DWORD n = 123;
    RegSetValueExW(k, L"value", 0, REG_DWORD, (BYTE *)&n, 4);
    RegCloseKey(k);
  }
  if (token && k) {
    PRIVS state = {0};
    ULONG size = 0;
    BYTE saved[2048];
    check(NtQueryInformationToken(token, 3, saved, sizeof(saved), &size) == 0,
          "save original privileges");
    check(privileges(token, 0, 0), "disable backup restore security");
    HKEY denied = 0;
    check(
        RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MimeBatch9Backup", 0, 0,
                        4, KEY_READ, 0, &denied, 0) == 5 &&
            !denied,
        "backup intent denied without either privilege even with readable ACL");
    check(privileges(token, 2, 0), "enable backup only");
    grant(KEY_WRITE, 0x01020019, TRUE, FALSE);
    check(privileges(token, 0, 2), "enable restore only");
    grant(KEY_READ, 0x010f0006, FALSE, TRUE);
    check(privileges(token, 2, 2), "enable backup and restore");
    grant(0, 0x010f001f, TRUE, TRUE);
    check(NtAdjustPrivilegesToken(token, FALSE, saved, 0, 0, 0) == 0,
          "restore original privileges");
  }
  if (token)
    CloseHandle(token);
  RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\MimeBatch9Backup");
  check(!failures, "BATCH9C REGISTRY BACKUP REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
