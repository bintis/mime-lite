/* A hidden MDI document must finish initialization before showing and activation. */
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#define WM_MDIACTIVATE 0x222
__declspec(dllimport) HWND WINAPI CreateMDIWindowW(LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HINSTANCE,
                                                   LPARAM);
static HWND cli;
static unsigned activation;
static LRESULT CALLBACK doc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_MDIACTIVATE && h == (HWND)l)
        activation++;
    return DefMDIChildProcW(h, m, w, l);
}
static LRESULT CALLBACK frame(HWND h, UINT m, WPARAM w, LPARAM l)
{
    return DefFrameProcW(h, cli, m, w, l);
}
static unsigned failures;
static void check(BOOL ok, const char *s)
{
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &w, 0);
    if (!ok)
        failures++;
}
void mainCRTStartup(void)
{
    HINSTANCE mod = GetModuleHandleW(0);
    WNDCLASSW wc = {.hInstance = mod, .lpfnWndProc = frame, .lpszClassName = L"HiddenMdiFrame"};
    RegisterClassW(&wc);
    wc.lpfnWndProc = doc;
    wc.lpszClassName = L"HiddenMdiDoc";
    RegisterClassW(&wc);
    HWND f = CreateWindowExW(0, L"HiddenMdiFrame", L"", WS_OVERLAPPEDWINDOW, 0, 0, 400, 300, 0, 0, mod, 0);
    struct {
        HANDLE menu;
        UINT first;
    } c = {0, 100};
    cli = CreateWindowExW(0, L"MDICLIENT", L"", WS_CHILD | WS_VISIBLE | 1, 0, 0, 300, 200, f, 0, mod, &c);
    HWND d = CreateMDIWindowW(L"HiddenMdiDoc", L"", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, cli, mod, 0);
    check(d != 0, "create hidden MDI document");
    check(!(GetWindowLongW(d, GWL_STYLE) & WS_VISIBLE), "hidden MDI document remains hidden");
    check(activation == 0, "hidden creation does not activate document");
    check(!SendMessageW(cli, WM_MDIGETACTIVE, 0, 0), "hidden creation leaves active MDI child empty");
    SetWindowPos(d, 0, 0, 0, 110, 110, SWP_NOZORDER);
    check(activation == 0, "positioning hidden document does not activate it");
    ShowWindow(f, SW_SHOW);
    ShowWindow(d, SW_SHOW);
    check((HWND)SendMessageW(cli, WM_MDIGETACTIVE, 0, 0) == d, "showing document activates it");
    DestroyWindow(f);
    check(!failures, "MDI HIDDEN REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
