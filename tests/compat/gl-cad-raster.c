/* Check CAD raster state between draws on the same OpenGL program. */
#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>

int _fltused;
static unsigned failures;

enum {
    ClipDistance7 = 0x3007,
    ColorBufferBit = 0x4000,
    FragmentShader = 0x8B30,
    VertexShader = 0x8B31,
    LinkStatus = 0x8B82,
    Framebuffer = 0x8D40,
    FramebufferComplete = 0x8CD5,
    ColorAttachment0 = 0x8CE0,
    Texture2D = 0x0DE1,
    RGBA = 0x1908,
    RGBA8 = 0x8058,
    UnsignedByte = 0x1401,
    Triangles = 4,
    Lines = 1,
};

static void check(BOOL ok, const char *text)
{
    DWORD length = 0, written;
    while (text[length])
        length++;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, text, length, &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

void mainCRTStartup(void)
{
    HMODULE gl = LoadLibraryW(L"opengl32.dll");
    void *(WINAPI *create)(HDC) = (void *)GetProcAddress(gl, "wglCreateContext");
    BOOL (WINAPI *current)(HDC, void *) = (void *)GetProcAddress(gl, "wglMakeCurrent");
    BOOL (WINAPI *destroy)(void *) = (void *)GetProcAddress(gl, "wglDeleteContext");
    void *(WINAPI *proc)(const char *) = (void *)GetProcAddress(gl, "wglGetProcAddress");
    void (WINAPI *viewport)(int, int, int, int) = (void *)GetProcAddress(gl, "glViewport");
    void (WINAPI *clear_color)(float, float, float, float) = (void *)GetProcAddress(gl, "glClearColor");
    void (WINAPI *clear)(UINT) = (void *)GetProcAddress(gl, "glClear");
    void (WINAPI *draw)(UINT, int, int) = (void *)GetProcAddress(gl, "glDrawArrays");
    void (WINAPI *read)(int, int, int, int, UINT, UINT, void *) = (void *)GetProcAddress(gl, "glReadPixels");
    void (WINAPI *enable)(UINT) = (void *)GetProcAddress(gl, "glEnable");
    void (WINAPI *disable)(UINT) = (void *)GetProcAddress(gl, "glDisable");
    void (WINAPI *line_width)(float) = (void *)GetProcAddress(gl, "glLineWidth");
    UINT (WINAPI *error)(void) = (void *)GetProcAddress(gl, "glGetError");
    void (WINAPI *gen_texture)(int, UINT *) = (void *)GetProcAddress(gl, "glGenTextures");
    void (WINAPI *bind_texture)(UINT, UINT) = (void *)GetProcAddress(gl, "glBindTexture");
    void (WINAPI *tex_image)(UINT, int, int, int, int, int, UINT, UINT, const void *) =
        (void *)GetProcAddress(gl, "glTexImage2D");

    WNDCLASSW wc = {.lpfnWndProc = DefWindowProcW, .hInstance = GetModuleHandleW(nullptr),
                    .lpszClassName = L"CadRasterTest"};
    RegisterClassW(&wc);
    HWND window = CreateWindowExW(0, wc.lpszClassName, L"CAD raster regression", WS_OVERLAPPEDWINDOW, 10, 10,
                                  128, 128, nullptr, nullptr, wc.hInstance, nullptr);
    HDC dc = GetDC(window);
    PIXELFORMATDESCRIPTOR pfd = {};
    DescribePixelFormat(dc, 1, sizeof(pfd), &pfd);
    BOOL ready = create && current && proc && dc && SetPixelFormat(dc, 1, &pfd);
    void *context = ready ? create(dc) : nullptr;
    ready = context && current(dc, context);
    check(ready, "make OpenGL context current");
    if (!ready)
        ExitProcess(1);

    UINT (WINAPI *create_shader)(UINT) = proc("glCreateShader");
    void (WINAPI *shader_source)(UINT, int, const char *const *, const int *) = proc("glShaderSource");
    void (WINAPI *compile_shader)(UINT) = proc("glCompileShader");
    UINT (WINAPI *create_program)(void) = proc("glCreateProgram");
    void (WINAPI *attach_shader)(UINT, UINT) = proc("glAttachShader");
    void (WINAPI *link_program)(UINT) = proc("glLinkProgram");
    void (WINAPI *get_program)(UINT, UINT, int *) = proc("glGetProgramiv");
    void (WINAPI *use_program)(UINT) = proc("glUseProgram");
    void (WINAPI *gen_vao)(int, UINT *) = proc("glGenVertexArrays");
    void (WINAPI *bind_vao)(UINT) = proc("glBindVertexArray");
    void (WINAPI *gen_fbo)(int, UINT *) = proc("glGenFramebuffers");
    void (WINAPI *bind_fbo)(UINT, UINT) = proc("glBindFramebuffer");
    void (WINAPI *attach_texture)(UINT, UINT, UINT, UINT, int) = proc("glFramebufferTexture2D");
    UINT (WINAPI *check_fbo)(UINT) = proc("glCheckFramebufferStatus");
    ready = create_shader && shader_source && compile_shader && create_program && attach_shader && link_program &&
            get_program && use_program && gen_vao && bind_vao && gen_fbo && bind_fbo && attach_texture && check_fbo;
    check(ready, "shader and framebuffer entry points present");
    if (!ready)
        ExitProcess(1);

    const char *vs_source =
        "#version 430 core\n"
        "void main() {\n"
        "  vec2 pos[3] = vec2[3](vec2(-.75,-.25),vec2(.75,-.25),vec2(0,.75));\n"
        "  gl_Position = vec4(pos[gl_VertexID],0,1);\n"
        "  gl_ClipDistance[0] = gl_ClipDistance[1] = gl_ClipDistance[2] = 1.;\n"
        "  gl_ClipDistance[3] = gl_ClipDistance[4] = gl_ClipDistance[5] = gl_ClipDistance[6] = 1.;\n"
        "  gl_ClipDistance[7] = -1.;\n"
        "}\n";
    const char *fs_source =
        "#version 430 core\n"
        "out vec4 color;\n"
        "void main() { color = vec4(1,0,0,1); }\n";
    UINT vs = create_shader(VertexShader), fs = create_shader(FragmentShader);
    shader_source(vs, 1, &vs_source, nullptr);
    shader_source(fs, 1, &fs_source, nullptr);
    compile_shader(vs);
    compile_shader(fs);
    UINT program = create_program();
    attach_shader(program, vs);
    attach_shader(program, fs);
    link_program(program);
    int linked = 0;
    get_program(program, LinkStatus, &linked);
    check(linked, "link shader writing gl_ClipDistance[7]");
    if (!linked)
        ExitProcess(1);
    use_program(program);

    UINT vao = 0, fbo = 0, texture = 0;
    gen_vao(1, &vao);
    bind_vao(vao);
    gen_texture(1, &texture);
    bind_texture(Texture2D, texture);
    tex_image(Texture2D, 0, RGBA8, 64, 64, 0, RGBA, UnsignedByte, nullptr);
    gen_fbo(1, &fbo);
    bind_fbo(Framebuffer, fbo);
    attach_texture(Framebuffer, ColorAttachment0, Texture2D, texture, 0);
    check(check_fbo(Framebuffer) == FramebufferComplete, "offscreen framebuffer is complete");
    viewport(0, 0, 64, 64);
    clear_color(0, 0, 0, 1);

    for (int pass = 0; pass < 3; pass++) {
        unsigned char pixel[4] = {};
        if (pass == 1)
            enable(ClipDistance7);
        else
            disable(ClipDistance7);
        clear(ColorBufferBit);
        draw(Triangles, 0, 3);
        read(32, 32, 1, 1, RGBA, UnsignedByte, pixel);
        check(!error() && pixel[0] == (pass == 1 ? 0 : 255),
              pass == 0 ? "distance 7 is disabled" : pass == 1 ? "distance 7 clips the triangle" :
                                                               "disabling distance 7 restores the triangle");
    }

    unsigned line_pixels[2] = {};
    for (int pass = 0; pass < 2; pass++) {
        line_width(pass ? 5 : 1);
        clear(ColorBufferBit);
        draw(Lines, 0, 2);
        unsigned char column[20][4] = {};
        read(32, 14, 1, 20, RGBA, UnsignedByte, column);
        for (unsigned y = 0; y < 20; y++)
            line_pixels[pass] += column[y][0] == 255;
    }
    check(!error() && line_pixels[0] == 1 && line_pixels[1] >= 4, "draw-time width expands a shader-drawn line");

    current(nullptr, nullptr);
    destroy(context);
    ReleaseDC(window, dc);
    DestroyWindow(window);
    if (!failures)
        check(TRUE, "REGRESSION PASS");
    ExitProcess(failures != 0);
}
