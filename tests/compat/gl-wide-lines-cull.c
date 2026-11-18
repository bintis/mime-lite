/* Fixed-function wide/stippled lines must ignore GL_CULL_FACE and GL_LINE polygon mode, and keep subsequent clip_mask intact. */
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

#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_LINES 0x0001
#define GL_LINE_LOOP 0x0002
#define GL_LINE_STRIP 0x0003
#define GL_QUADS 0x0007
#define GL_CULL_FACE 0x0B44
#define GL_FRONT 0x0404
#define GL_BACK 0x0405
#define GL_FRONT_AND_BACK 0x0408
#define GL_LINE 0x1B01
#define GL_FILL 0x1B02
#define GL_LINE_STIPPLE 0x0B24
#define GL_CLIP_PLANE0 0x3000
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_PROJECTION 0x1701
#define GL_MODELVIEW 0x1700

typedef unsigned int GLenum;
typedef float GLfloat;
typedef double GLdouble;
typedef int GLint;
typedef int GLsizei;
typedef unsigned short GLushort;
typedef unsigned char GLubyte;

static void(WINAPI *pClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
static void(WINAPI *pClear)(UINT);
static void(WINAPI *pViewport)(GLint, GLint, GLsizei, GLsizei);
static void(WINAPI *pMatrixMode)(GLenum);
static void(WINAPI *pLoadIdentity)(void);
static void(WINAPI *pOrtho)(GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble);
static void(WINAPI *pEnable)(GLenum);
static void(WINAPI *pDisable)(GLenum);
static void(WINAPI *pCullFace)(GLenum);
static void(WINAPI *pPolygonMode)(GLenum, GLenum);
static void(WINAPI *pLineWidth)(GLfloat);
static void(WINAPI *pLineStipple)(GLint, GLushort);
static void(WINAPI *pClipPlane)(GLenum, const GLdouble *);
static void(WINAPI *pColor3f)(GLfloat, GLfloat, GLfloat);
static void(WINAPI *pBegin)(GLenum);
static void(WINAPI *pVertex2f)(GLfloat, GLfloat);
static void(WINAPI *pEnd)(void);
static void(WINAPI *pFinish)(void);
static void(WINAPI *pReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);

void mainCRTStartup(void)
{
    SetProcessDPIAware();
    HMODULE gl = LoadLibraryW(L"opengl32.dll");
    void *(WINAPI * create)(HDC) = (void *)GetProcAddress(gl, "wglCreateContext");
    BOOL(WINAPI * current)(HDC, void *) = (void *)GetProcAddress(gl, "wglMakeCurrent");
    BOOL(WINAPI * destroy)(void *) = (void *)GetProcAddress(gl, "wglDeleteContext");
    pClearColor = (void *)GetProcAddress(gl, "glClearColor");
    pClear = (void *)GetProcAddress(gl, "glClear");
    pViewport = (void *)GetProcAddress(gl, "glViewport");
    pMatrixMode = (void *)GetProcAddress(gl, "glMatrixMode");
    pLoadIdentity = (void *)GetProcAddress(gl, "glLoadIdentity");
    pOrtho = (void *)GetProcAddress(gl, "glOrtho");
    pEnable = (void *)GetProcAddress(gl, "glEnable");
    pDisable = (void *)GetProcAddress(gl, "glDisable");
    pCullFace = (void *)GetProcAddress(gl, "glCullFace");
    pPolygonMode = (void *)GetProcAddress(gl, "glPolygonMode");
    pLineWidth = (void *)GetProcAddress(gl, "glLineWidth");
    pLineStipple = (void *)GetProcAddress(gl, "glLineStipple");
    pClipPlane = (void *)GetProcAddress(gl, "glClipPlane");
    pColor3f = (void *)GetProcAddress(gl, "glColor3f");
    pBegin = (void *)GetProcAddress(gl, "glBegin");
    pVertex2f = (void *)GetProcAddress(gl, "glVertex2f");
    pEnd = (void *)GetProcAddress(gl, "glEnd");
    pFinish = (void *)GetProcAddress(gl, "glFinish");
    pReadPixels = (void *)GetProcAddress(gl, "glReadPixels");
    check(create && current && destroy && pClearColor && pClear && pViewport && pMatrixMode && pLoadIdentity &&
          pOrtho && pEnable && pDisable && pCullFace && pPolygonMode && pLineWidth && pLineStipple && pClipPlane &&
          pColor3f && pBegin && pVertex2f && pEnd && pFinish && pReadPixels,
          "OpenGL entry points");
    if (failures)
        ExitProcess(1);

    WNDCLASSW wc = {.style = CS_OWNDC, .lpfnWndProc = DefWindowProcW, .hInstance = GetModuleHandleW(0), .lpszClassName = L"WideLineCull"};
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(0, wc.lpszClassName, L"WideLineCull", WS_OVERLAPPEDWINDOW, 20, 20, 320, 320, 0, 0, wc.hInstance, 0);
    HDC dc = GetDC(h);
    PIXELFORMATDESCRIPTOR pfd = {.nSize = sizeof(pfd), .nVersion = 1, .dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, .cColorBits = 24, .cAlphaBits = 8, .cDepthBits = 24};
    int fmt = ChoosePixelFormat(dc, &pfd);
    check(fmt > 0 && SetPixelFormat(dc, fmt, &pfd), "set pixel format");
    void *rc = create(dc);
    check(rc && current(dc, rc), "make current");

    pViewport(0, 0, 128, 128);
    pMatrixMode(GL_PROJECTION);
    pLoadIdentity();
    pOrtho(0, 128, 0, 128, -1, 1);
    pMatrixMode(GL_MODELVIEW);
    pLoadIdentity();

    pClearColor(0, 0, 0, 1);
    pClear(GL_COLOR_BUFFER_BIT);

    /* Enable GL_CULL_FACE (both GL_BACK and GL_FRONT tested) and GL_LINE polygon mode, plus GL_CLIP_PLANE0 (x >= 32). */
    GLdouble plane[4] = {1.0, 0.0, 0.0, -32.0};
    pClipPlane(GL_CLIP_PLANE0, plane);
    pEnable(GL_CLIP_PLANE0);
    pEnable(GL_CULL_FACE);
    pPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    pLineWidth(6.0f);

    pCullFace(GL_BACK);
    pColor3f(0, 1, 0);
    pBegin(GL_LINES);
    pVertex2f(16, 40);
    pVertex2f(112, 40);
    pEnd();

    pCullFace(GL_FRONT);
    pEnable(GL_LINE_STIPPLE);
    pLineStipple(1, 0xFFFF);
    pColor3f(0, 0, 1);
    pBegin(GL_LINE_STRIP);
    pVertex2f(16, 80);
    pVertex2f(112, 80);
    pEnd();
    pDisable(GL_LINE_STIPPLE);

    /* Subsequent polygon draw must restore GL_CULL_FACE, GL_LINE polygon mode, and GL_CLIP_PLANE0. */
    pDisable(GL_CULL_FACE);
    pPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    pColor3f(1, 0, 0);
    pBegin(GL_QUADS);
    pVertex2f(10, 100);
    pVertex2f(50, 100);
    pVertex2f(50, 120);
    pVertex2f(10, 120);
    pEnd();
    pFinish();

    GLubyte px_back[4] = {}, px_front[4] = {}, px_clipped[4] = {}, px_kept[4] = {};
    pReadPixels(64, 40, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px_back);
    pReadPixels(64, 80, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px_front);
    pReadPixels(20, 110, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px_clipped);
    pReadPixels(40, 110, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px_kept);

    check(px_back[1] > 200 && px_back[0] < 30, "wide line visible with GL_CULL_FACE GL_BACK + GL_LINE polygon mode");
    check(px_front[2] > 200 && px_front[0] < 30, "stippled wide line visible with GL_CULL_FACE GL_FRONT");
    check(px_clipped[0] < 30 && px_kept[0] > 200, "GL_CLIP_PLANE0 remains active after wide line draw");

    current(0, 0);
    destroy(rc);
    ReleaseDC(h, dc);
    DestroyWindow(h);
    {
        DWORD written = 0, len = 0;
        const char *tail = failures ? "REGRESSION FAIL\r\n" : "REGRESSION PASS\r\n";
        while (tail[len])
            len++;
        WriteFile(GetStdHandle((DWORD)-11), tail, len, &written, 0);
    }
    ExitProcess(failures ? 1 : 0);
}
