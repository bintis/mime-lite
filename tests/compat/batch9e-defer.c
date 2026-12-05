#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
static unsigned failures;
static HDWP applying, abandoned;
static BOOL reentered, rejected;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (m == WM_WINDOWPOSCHANGING && applying && !reentered) {
    reentered = TRUE;
    SetLastError(0);
    rejected = !EndDeferWindowPos(applying) && GetLastError() == 1405;
  }
  return DefWindowProcW(h, m, w, l);
}
static DWORD WINAPI worker(void *p) {
  abandoned = BeginDeferWindowPos(8);
  return 0;
}
void mainCRTStartup(void) {
  WNDCLASSW cls = {.lpfnWndProc = proc,
                   .hInstance = GetModuleHandleW(0),
                   .lpszClassName = L"Batch9Defer"};
  RegisterClassW(&cls);
  HWND w = CreateWindowExW(0, cls.lpszClassName, L"test", WS_POPUP, 20, 20, 80,
                           80, 0, 0, cls.hInstance, 0);
  check(w != 0, "create disposable window");
  SetLastError(0);
  check(!EndDeferWindowPos((HDWP)1) && GetLastError() == 1405,
        "forged handle refused without dereference");
  HDWP d = BeginDeferWindowPos(1);
  check(d != 0, "begin batch");
  d = DeferWindowPos(d, w, 0, 50, 60, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  d = DeferWindowPos(d, w, 0, 0, 0, 120, 90,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  RECT before, after;
  GetWindowRect(w, &before);
  check(before.left == 20 && before.right - before.left == 80,
        "positions deferred until end");
  applying = d;
  check(EndDeferWindowPos(d), "apply combined pending move and resize");
  applying = 0;
  check(reentered && rejected, "reentrant end cannot consume batch twice");
  GetWindowRect(w, &after);
  check(after.left == 50 && after.top == 60 &&
            after.right - after.left == 120 && after.bottom - after.top == 90,
        "combined position preserved");
  check(!EndDeferWindowPos(d), "double end rejected");
  HDWP fresh = BeginDeferWindowPos(0);
  check(fresh && fresh != d, "new batch has a distinct handle");
  check(!DeferWindowPos(d, w, 0, 1, 1, 1, 1, 0),
        "stale handle cannot alter fresh batch");
  check(EndDeferWindowPos(fresh), "empty batch accepted");
  fresh = BeginDeferWindowPos(1);
  check(!DeferWindowPos(fresh, (HWND)0x12345678, 0, 0, 0, 0, 0, 0),
        "invalid window rejects and disposes batch");
  check(!EndDeferWindowPos(fresh), "failed batch remains invalid");
  HANDLE thread = CreateThread(0, 0, worker, 0, 0, 0);
  check(thread && WaitForSingleObject(thread, 3000) == WAIT_OBJECT_0 &&
            abandoned,
        "worker creates abandoned batch");
  if (thread)
    CloseHandle(thread);
  check(!EndDeferWindowPos(abandoned), "thread exit removes batch");
  DestroyWindow(w);
  check(!failures, "BATCH9E DEFER REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
