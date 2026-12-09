/* Accumulation channel requirements are minima, not exact bit counts. */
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
    typedef BOOL(WINAPI * Choose)(HDC, const int *, const FLOAT *, UINT, int *, UINT *);
    typedef BOOL(WINAPI * Query)(HDC, int, int, UINT, const int *, int *);
    HMODULE m = LoadLibraryW(L"opengl32.dll");
    Choose choose = (Choose)GetProcAddress(m, "wglChoosePixelFormatARB");
    Query query = (Query)GetProcAddress(m, "wglGetPixelFormatAttribivARB");
    check(choose && query, "pixel format extension entry points");
    if (!choose || !query)
        ExitProcess(1);
    HWND h =
        CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, 0, 0, GetModuleHandleW(0), 0);
    HDC dc = GetDC(h);
    int fmt = 0;
    UINT count = 0;
    static const int attrs[] = {0x2001, 1,  0x2010, 1,  0x2011, 1,      0x2013, 0x202b, 0x2003, 0x2027,
                                0x2014, 32, 0x2022, 24, 0x2023, 8,      0x2015, 8,      0x2017, 8,
                                0x2019, 8,  0x201b, 8,  0x201d, 32,     0x201e, 8,      0x201f, 8,
                                0x2020, 8,  0x2012, 0,  0x2007, 0x2029, 0};
    check(choose(dc, attrs, 0, 1, &fmt, &count) && count == 1,
          "CAD window format accepts larger accumulation channels");
    static const int keys[] = {0x201e, 0x201f, 0x2020, 0x2021};
    int values[4] = {0};
    check(count && query(dc, fmt, 0, 4, keys, values) && values[0] >= 8 && values[1] >= 8 && values[2] >= 8,
          "selected accumulation channels meet requested minima");
    for (int i = 0; i < 4; i++) {
        int a[] = {0x2001, 1, 0x2003, 0x2027, keys[i], 8, 0};
        check(choose(dc, a, 0, 1, &fmt, &count) && count == 1,
              "each accumulation channel uses minimum matching");
        a[5] = 1000;
        check(choose(dc, a, 0, 1, &fmt, &count) && count == 0,
              "excessive accumulation channel requirement rejects format");
    }
    ReleaseDC(h, dc);
    DestroyWindow(h);
    check(!failures, "WGL ACCUM FORMAT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
