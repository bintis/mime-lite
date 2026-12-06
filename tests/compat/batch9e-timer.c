#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
DECLSPEC_IMPORT LRESULT WINAPI DispatchMessageA(const MSG *);
static unsigned failures, calls;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
static void CALLBACK timer(HWND h, UINT m, UINT_PTR id, DWORD tick) { calls++; }
static void CALLBACK other(HWND h, UINT m, UINT_PTR id, DWORD tick) {
  calls += 100;
}
static HANDLE ready, stop;
static DWORD WINAPI worker(void *p) {
  UINT_PTR id = SetTimer(0, 0, 60000, timer);
  SetEvent(ready);
  WaitForSingleObject(stop, 4000);
  KillTimer(0, id);
  return 0;
}
void mainCRTStartup(void) {
  typedef BOOL(NTAPI * VALIDATE)(LPARAM);
  HMODULE module = LoadLibraryW(L"win32u.dll");
  VALIDATE valid =
      module ? (VALIDATE)GetProcAddress(module, "NtUserValidateTimerCallback")
             : 0;
  check(valid != 0, "native timer callback validator export");
  if (!valid)
    ExitProcess(1);
  check(!valid((LPARAM)timer), "unregistered callback invalid");
  MSG unregistered = {.message = WM_TIMER, .lParam = (LPARAM)timer};
  DispatchMessageW(&unregistered);DispatchMessageA(&unregistered);
  check(calls == 0, "A/W dispatch reject unregistered callback");
  UINT_PTR id = SetTimer(0, 0, 60000, timer);
  check(id != 0, "register timer callback");
  check(valid((LPARAM)timer), "registered callback valid");
  MSG m = {.message = WM_TIMER, .wParam = id, .lParam = (LPARAM)timer};
  DispatchMessageW(&m);
  check(calls == 1, "self-developed dispatch still delivers valid callback");
  check(!valid((LPARAM)other), "different callback invalid");
  MSG wrong = m;wrong.lParam = (LPARAM)other;
  DispatchMessageW(&wrong);DispatchMessageA(&wrong);
  check(calls == 1, "A/W dispatch reject a different callback");
  KillTimer(0, id);
  check(!valid((LPARAM)timer), "removed callback invalid");
  DispatchMessageW(&m);DispatchMessageA(&m);
  check(calls == 1, "A/W dispatch reject removed callback");
  ready = CreateEventW(0, TRUE, FALSE, 0);
  stop = CreateEventW(0, TRUE, FALSE, 0);
  HANDLE thread = CreateThread(0, 0, worker, 0, 0, 0);
  check(thread && WaitForSingleObject(ready, 2000) == WAIT_OBJECT_0,
        "other thread timer ready");
  check(valid((LPARAM)timer),
        "validator accepts same-process other thread callback");
  DispatchMessageA(&m);
  check(calls == 2, "ANSI dispatch keeps callback path");
  SetEvent(stop);
  if (thread) {
    WaitForSingleObject(thread, 3000);
    CloseHandle(thread);
  }
  check(!valid((LPARAM)timer), "exited thread callback invalid");
  DispatchMessageW(&m);DispatchMessageA(&m);
  check(calls == 2, "A/W dispatch reject callback after owner thread exits");
  CloseHandle(ready);
  CloseHandle(stop);
  FreeLibrary(module);
  check(!failures, "BATCH9E TIMER REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
