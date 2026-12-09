#include <mime/nt.h>
#include <mime/win32/winbase.h>
static unsigned failures;
static volatile LONG calls;
static PIO_STATUS_BLOCK expected;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
typedef NTSTATUS(NTAPI *NOTIFY)(HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID,
                                PIO_STATUS_BLOCK, ULONG, BOOLEAN, PVOID, ULONG,
                                BOOLEAN);
static void NTAPI callback(void *ctx, PIO_STATUS_BLOCK io, ULONG zero) {
  check(ctx == (void *)0x789 && io == expected,
        "APC arguments retain caller ABI");
  check(io->Status == (NTSTATUS)0x10c && io->Information == 0,
        "APC status written before callback");
  InterlockedIncrement(&calls);
}
void mainCRTStartup(void) {
  NOTIFY f = (NOTIFY)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
                                    "NtNotifyChangeKey");
  check(f != 0, "NtNotifyChangeKey export");
  if (!f)
    ExitProcess(1);
  HKEY k = 0;
  check(RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\MimeBatch9Notify", 0, 0,
                        0, KEY_ALL_ACCESS, 0, &k, 0) == 0,
        "temporary registry key");
  if (k) {
    HKEY sacl = nullptr;
    LONG opened = RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\MimeBatch9Notify",
                                0, 0x01000000, &sacl);
    check(opened == ERROR_ACCESS_DENIED && !sacl,
          "registry SACL access without SeSecurityPrivilege is access denied");
    if (sacl)
      RegCloseKey(sacl);
    HANDLE e = CreateEventW(0, TRUE, FALSE, 0);
    struct {
      IO_STATUS_BLOCK io;
      ULONG guard[2];
    } b = {0};
    b.guard[0] = 0x31415926;
    b.guard[1] = 0x98765432;
    b.io.Status = (NTSTATUS)0x103;
    b.io.Information = 0x777;
    expected = &b.io;
    check(f(k, e, callback, (void *)0x789, &b.io, 4,
            FALSE, 0, 0, TRUE) == (NTSTATUS)0x103,
          "async APC registration");
    DWORD x = 1;
    check(RegSetValueExW(k, L"value", 0, REG_DWORD, (BYTE *)&x, 4) == 0,
          "trigger change");
    Sleep(25);
    check(WaitForSingleObject(e, 0) == WAIT_TIMEOUT && calls == 0,
          "event remains clear before alertable delivery");
    check(SleepEx(3000, TRUE) == WAIT_IO_COMPLETION, "alertable wait delivers");
    check(calls == 1 && WaitForSingleObject(e, 0) == WAIT_OBJECT_0,
          "APC exactly once then event");
    check(b.guard[0] == 0x31415926 && b.guard[1] == 0x98765432,
          "x86/x64 IOSB guard");
    SleepEx(25, TRUE);
    check(calls == 1, "no duplicate completion");
    ResetEvent(e);
    b.io.Status = (NTSTATUS)0x103;
    check(f(k, e, 0, 0, &b.io, 4, FALSE, 0, 0, TRUE) ==
              (NTSTATUS)0x103,
          "event-only registration");
    x = 2;
    RegSetValueExW(k, L"value", 0, REG_DWORD, (BYTE *)&x, 4);
    check(WaitForSingleObject(e, 3000) == WAIT_OBJECT_0 &&
              b.io.Status == (NTSTATUS)0x10c,
          "event-only completes without alertable wait");
    CloseHandle(e);
    RegCloseKey(k);
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\MimeBatch9Notify");
  }
  check(!failures, "BATCH9F NOTIFY REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
