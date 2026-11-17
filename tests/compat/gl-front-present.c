/* A double-buffered window can draw to the front buffer without swapping. */
#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>
int _fltused;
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
static void(WINAPI *draw_buffer)(UINT);
static void(WINAPI *clear_color)(float, float, float, float);
static void(WINAPI *clear)(UINT);
static void(WINAPI *flush)(void), (WINAPI * finish)(void);
static void(WINAPI *get)(UINT, int *);
static void color(float r, float g, float b)
{
    clear_color(r, g, b, 1);
    clear(0x4000);
}
static BOOL shown(HWND h, COLORREF expected)
{
    POINT p;
    HDC screen = GetDC(0);
    BOOL ok = FALSE;
    COLORREF actual = CLR_INVALID;
    for (int i = 0; i < 80; i++) {
        MSG msg;
        while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        p = (POINT){40, 40};
        ClientToScreen(h, &p);
        if ((actual = GetPixel(screen, p.x, p.y)) == expected) {
            ok = TRUE;
            break;
        }
        Sleep(25);
    }
    if (!ok) {
        char msg[64] = "observed=00000000 expected=00000000\r\n";
        const char *hex = "0123456789abcdef";
        for (int i = 0; i < 8; i++) {
            msg[9 + i] = hex[(actual >> (28 - 4 * i)) & 15];
            msg[27 + i] = hex[(expected >> (28 - 4 * i)) & 15];
        }
        DWORD written;
        WriteFile(GetStdHandle((DWORD)-11), msg, 37, &written, 0);
    }
    ReleaseDC(0, screen);
    return ok;
}
void mainCRTStartup(void)
{
    SetProcessDPIAware();
    HMODULE gl = LoadLibraryW(L"opengl32.dll");
    void *(WINAPI * create)(HDC) = (void *)GetProcAddress(gl, "wglCreateContext");
    BOOL(WINAPI * current)(HDC, void *) = (void *)GetProcAddress(gl, "wglMakeCurrent");
    BOOL(WINAPI * destroy)(void *) = (void *)GetProcAddress(gl, "wglDeleteContext");
    draw_buffer = (void *)GetProcAddress(gl, "glDrawBuffer");
    clear_color = (void *)GetProcAddress(gl, "glClearColor");
    clear = (void *)GetProcAddress(gl, "glClear");
    flush = (void *)GetProcAddress(gl, "glFlush");
    finish = (void *)GetProcAddress(gl, "glFinish");
    get = (void *)GetProcAddress(gl, "glGetIntegerv");
    check(create && current && destroy && draw_buffer && clear_color && clear && flush && finish && get,
          "OpenGL presentation entry points");
    if (failures)
        ExitProcess(1);
    WNDCLASSW wc = {.style = CS_OWNDC,
                    .lpfnWndProc = DefWindowProcW,
                    .hInstance = GetModuleHandleW(0),
                    .hbrBackground = GetStockObject(BLACK_BRUSH),
                    .lpszClassName = L"FrontPresentTest"};
    RegisterClassW(&wc);
    for (int single = 0; single < 2; single++) {
        HWND h = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"Front buffer regression",
                                 WS_OVERLAPPEDWINDOW | WS_VISIBLE, 30, 30, 240, 180, 0, 0, wc.hInstance, 0);
        UpdateWindow(h);
        for (int i = 0; i < 10; i++) {
            MSG msg;
            while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            Sleep(20);
        }
        HDC dc = GetDC(h);
        int fmt = single ? 7 : 1;
        PIXELFORMATDESCRIPTOR pfd = {};
        DescribePixelFormat(dc, fmt, sizeof(pfd), &pfd);
        check(SetPixelFormat(dc, fmt, &pfd), "set rendering pixel format");
        void *rc = create(dc);
        check(rc && current(dc, rc), "make rendering context current");
        if (!rc)
            ExitProcess(1);
        int initial = 0;
        get(0x0c01, &initial);
        check(initial == (single ? 0x0404 : 0x0405), "initial draw buffer matches pixel format");
        if (single) {
            color(1, 0, 0);
            flush();
            check(shown(h, RGB(255, 0, 0)), "single-buffered clear is visible after flush");
        } else {
            draw_buffer(0x0404); /* GL_FRONT */
            color(1, 0, 0);
            flush();
            check(shown(h, RGB(255, 0, 0)), "double-buffered front clear is visible after flush");
            color(0, 1, 0);
            finish();
            check(shown(h, RGB(0, 255, 0)), "double-buffered front clear is visible after finish");
            draw_buffer(0x0405); /* GL_BACK */
            color(0, 0, 1);
            finish();
            check(shown(h, RGB(0, 255, 0)), "back-buffer finish leaves presented front unchanged");
            SwapBuffers(dc);
            check(shown(h, RGB(0, 0, 255)), "back-buffer clear is visible after swap");
            draw_buffer(0x0400); /* GL_FRONT_LEFT */
            color(1, 1, 0);
            flush();
            check(shown(h, RGB(255, 255, 0)), "front-left alias presents on flush");
            draw_buffer(0x0406); /* GL_LEFT */
            color(0, 1, 1);
            finish();
            check(shown(h, RGB(0, 255, 255)), "left alias presents on finish");
            draw_buffer(0x0408); /* GL_FRONT_AND_BACK */
            color(1, 0, 1);
            flush();
            check(shown(h, RGB(255, 0, 255)), "front-and-back alias presents on flush");
        }
        current(0, 0);
        destroy(rc);
        ReleaseDC(h, dc);
        DestroyWindow(h);
    }
    check(!failures, "GL FRONT PRESENT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
