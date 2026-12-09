#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>
DECLSPEC_IMPORT BOOL WINAPI LockWindowUpdate(HWND);
static unsigned failures;
static HWND target;
static BOOL other_denied, worker_locked;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
  return DefWindowProcW(h, m, w, l);
}
static DWORD WINAPI conflict(void *p) {
  SetLastError(0);
  other_denied = !LockWindowUpdate(0) && GetLastError() == 1440;
  return 0;
}
static DWORD WINAPI locker(void *p) {
  worker_locked = LockWindowUpdate(target);
  return 0;
}
void mainCRTStartup(void) {
  WNDCLASSW cls = {.lpfnWndProc = proc,
                   .hInstance = GetModuleHandleW(0),
                   .lpszClassName = L"Batch9UpdateLock"};
  RegisterClassW(&cls);
  target = CreateWindowExW(0, cls.lpszClassName, L"test", WS_POPUP | WS_VISIBLE,
                           20, 20, 200, 200, 0, 0, cls.hInstance, 0);
  HWND child =
      CreateWindowExW(0, cls.lpszClassName, L"child", WS_CHILD | WS_VISIBLE, 10,
                      10, 30, 30, target, 0, cls.hInstance, 0);
  HDC before = GetDC(target);
  RECT r;
  check(before && GetClipBox(before, &r) != NULLREGION,
        "unlocked DC has visible region");
  check(LockWindowUpdate(target), "lock target");
  check(GetClipBox(before, &r) == NULLREGION,
        "existing DC refreshed to empty clipping");
  HDC dc = GetDC(child);
  check(dc && GetClipBox(dc, &r) == NULLREGION,
        "locked child DC clips drawing");
  ReleaseDC(child, dc);
  dc = GetDCEx(target, 0, DCX_CACHE | DCX_LOCKWINDOWUPDATE);
  check(dc && GetClipBox(dc, &r) != NULLREGION,
        "explicit lock bypass DC remains drawable");
  ReleaseDC(target, dc);
  SetLastError(0);
  check(!LockWindowUpdate(target) && GetLastError() == ERROR_INVALID_PARAMETER,
        "repeat lock refused");
  HANDLE t = CreateThread(0, 0, conflict, 0, 0, 0);
  if (t) {
    WaitForSingleObject(t, 3000);
    CloseHandle(t);
  }
  check(t && other_denied, "foreign thread cannot unlock");
  check(LockWindowUpdate(0), "owner unlocks");
  check(GetClipBox(before, &r) != NULLREGION, "existing DC recovers clipping");
  ReleaseDC(target, before);
  check(GetUpdateRect(target, 0, FALSE), "unlock invalidates window");
  SetLastError(0);
  check(!LockWindowUpdate(0) && GetLastError() == ERROR_INVALID_PARAMETER,
        "repeat unlock refused");
  t = CreateThread(0, 0, locker, 0, 0, 0);
  if (t) {
    WaitForSingleObject(t, 3000);
    CloseHandle(t);
  }
  check(t && worker_locked && LockWindowUpdate(target),
        "exited locking thread releases lock");
  check(LockWindowUpdate(0), "release reacquired lock");
  SetLastError(0);
  check(!LockWindowUpdate((HWND)0x12345678) &&
            GetLastError() == ERROR_INVALID_WINDOW_HANDLE,
        "bad window rejected");
  DestroyWindow(target);
  check(!failures, "BATCH9E WINDOW LOCK REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
