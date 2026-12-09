/* CS_OWNDC keeps one private DC and its state for the life of each window. */
#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>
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
    WNDCLASSW wc = {.style = CS_OWNDC,
                    .lpfnWndProc = DefWindowProcW,
                    .hInstance = mod,
                    .lpszClassName = L"PrivateDcTest"};
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 20, 20, 300, 200, 0,
                             0, mod, 0);
    HDC dc = GetDC(h);
    SetTextColor(dc, RGB(12, 34, 56));
    ReleaseDC(h, dc);
    check(WindowFromDC(dc) == h, "private DC survives ReleaseDC");
    HDC next = GetDC(h);
    check(next == dc, "GetDC returns the same private handle");
    check(GetTextColor(next) == RGB(12, 34, 56), "private DC preserves drawing attributes");
    ReleaseDC(h, next);
    PAINTSTRUCT ps;
    InvalidateRect(h, 0, 0);
    HDC paint = BeginPaint(h, &ps);
    check(paint == dc, "BeginPaint uses the private DC");
    check(GetTextColor(paint) == RGB(12, 34, 56), "BeginPaint preserves private drawing attributes");
    EndPaint(h, &ps);
    check(WindowFromDC(dc) == h, "private DC survives EndPaint");
    SetWindowPos(h, 0, 30, 40, 400, 250, SWP_NOZORDER | SWP_NOACTIVATE);
    check(WindowFromDC(dc) == h, "private handle follows window resize");
    HDC cached = GetDCEx(h, 0, DCX_CACHE);
    SetPixel(dc, 5, 6, RGB(78, 90, 12));
    check(GetPixel(cached, 5, 6) == RGB(78, 90, 12), "retained DC draws to resized backing surface");
    check(cached != dc, "DCX_CACHE requests an independent common DC");
    ReleaseDC(h, cached);
    check(WindowFromDC(dc) == h, "releasing common DC preserves private DC");
    HWND h2 = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, 0, 0, mod, 0);
    HDC second = GetDC(h2);
    check(second != dc, "each window owns a distinct DC");
    ReleaseDC(h2, second);
    DestroyWindow(h2);
    check(!GetObjectType(second), "window destruction releases its private DC");
    DestroyWindow(h);
    check(!GetObjectType(dc), "original private DC is destroyed with window");
    check(!failures, "OWN DC REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
