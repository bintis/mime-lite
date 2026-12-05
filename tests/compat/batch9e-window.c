#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>
static unsigned failures;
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
void mainCRTStartup(void) {
  SetProcessDPIAware();
  WNDCLASSW cls = {.lpfnWndProc = proc,
                   .hInstance = GetModuleHandleW(0),
                   .lpszClassName = L"Batch9Hit"};
  RegisterClassW(&cls);
  HWND p =
      CreateWindowExW(0, cls.lpszClassName, L"parent", WS_POPUP | WS_VISIBLE,
                      20, 20, 200, 200, 0, 0, cls.hInstance, 0);
  HWND normal =
      CreateWindowExW(0, cls.lpszClassName, L"normal", WS_CHILD | WS_VISIBLE,
                      10, 10, 100, 100, p, 0, cls.hInstance, 0);
  HWND trans = CreateWindowExW(WS_EX_TRANSPARENT, cls.lpszClassName,
                               L"transparent", WS_CHILD | WS_VISIBLE, 10, 10,
                               100, 100, p, 0, cls.hInstance, 0);
  HWND group = CreateWindowExW(0, L"Button", L"group",
                               WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 10, 10, 100,
                               100, p, 0, cls.hInstance, 0);
  POINT at = {20, 20};
  SetWindowPos(group, HWND_TOP, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  SetWindowPos(trans, group, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  check(p && normal && trans && group, "create overlapping child windows");
  check(RealChildWindowFromPoint(p, at) == trans,
        "group box yields to transparent child");
  EnableWindow(trans, FALSE);
  check(RealChildWindowFromPoint(p, at) == trans,
        "disabled child remains a hit");
  ShowWindow(trans, SW_HIDE);
  check(RealChildWindowFromPoint(p, at) == normal, "hidden child excluded");
  SetWindowRgn(normal, CreateRectRgn(50, 50, 100, 100), FALSE);
  check(RealChildWindowFromPoint(p, at) == group,
        "child region excludes uncovered point");
  ShowWindow(group, SW_HIDE);
  check(RealChildWindowFromPoint(p, at) == p,
        "no matching child returns parent");
  SetWindowRgn(p, CreateRectRgn(50, 50, 200, 200), FALSE);
  check(RealChildWindowFromPoint(p, at) == 0, "parent region excludes point");
  SetLastError(0);
  check(!RealChildWindowFromPoint((HWND)0x12345678, at) &&
            GetLastError() == ERROR_INVALID_WINDOW_HANDLE,
        "invalid parent error");
  POINT outside = {-1, 0};
  check(!RealChildWindowFromPoint(p, outside),
        "outside parent client rejected");
  DestroyWindow(p);
  check(!failures, "BATCH9E WINDOW REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
