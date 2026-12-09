/* Explicit layout(binding = N) on uniform blocks initializes block bindings without glUniformBlockBinding. */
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

typedef ptrdiff_t GLsizeiptr;

enum {
    GL_NO_ERROR_VAL = 0,
    GL_TRIANGLES_VAL = 0x0004,
    GL_UNSIGNED_BYTE_VAL = 0x1401,
    GL_RGBA_VAL = 0x1908,
    GL_RGBA8_VAL = 0x8058,
    GL_COLOR_BUFFER_BIT_VAL = 0x00004000,
    GL_UNIFORM_BUFFER_VAL = 0x8A11,
    GL_STATIC_DRAW_VAL = 0x88E4,
    GL_VERTEX_SHADER_VAL = 0x8B31,
    GL_FRAGMENT_SHADER_VAL = 0x8B30,
    GL_LINK_STATUS_VAL = 0x8B82,
    GL_UNIFORM_BLOCK_BINDING_VAL = 0x8A3F,
    GL_FRAMEBUFFER_VAL = 0x8D40,
    GL_COLOR_ATTACHMENT0_VAL = 0x8CE0,
    GL_FRAMEBUFFER_COMPLETE_VAL = 0x8CD5,
    GL_TEXTURE_2D_VAL = 0x0DE1,
    GL_TEXTURE_MIN_FILTER_VAL = 0x2801,
    GL_NEAREST_VAL = 0x2600,
};

void mainCRTStartup(void)
{
    HMODULE gl = LoadLibraryW(L"opengl32.dll");
    void *(WINAPI * wgl_create)(HDC) = (void *)GetProcAddress(gl, "wglCreateContext");
    BOOL(WINAPI * wgl_current)(HDC, void *) = (void *)GetProcAddress(gl, "wglMakeCurrent");
    BOOL(WINAPI * wgl_delete)(void *) = (void *)GetProcAddress(gl, "wglDeleteContext");
    void *(WINAPI * wgl_proc)(const char *) = (void *)GetProcAddress(gl, "wglGetProcAddress");

    UINT(WINAPI * gl_err)(void) = (void *)GetProcAddress(gl, "glGetError");
    void(WINAPI * gl_viewport)(int, int, int, int) = (void *)GetProcAddress(gl, "glViewport");
    void(WINAPI * gl_clear_color)(float, float, float, float) = (void *)GetProcAddress(gl, "glClearColor");
    void(WINAPI * gl_clear)(UINT) = (void *)GetProcAddress(gl, "glClear");
    void(WINAPI * gl_draw_arrays)(UINT, int, int) = (void *)GetProcAddress(gl, "glDrawArrays");
    void(WINAPI * gl_read_pixels)(int, int, int, int, UINT, UINT, void *) = (void *)GetProcAddress(gl, "glReadPixels");
    void(WINAPI * gl_gen_tex)(int, UINT *) = (void *)GetProcAddress(gl, "glGenTextures");
    void(WINAPI * gl_bind_tex)(UINT, UINT) = (void *)GetProcAddress(gl, "glBindTexture");
    void(WINAPI * gl_del_tex)(int, const UINT *) = (void *)GetProcAddress(gl, "glDeleteTextures");
    void(WINAPI * gl_tex_i)(UINT, UINT, int) = (void *)GetProcAddress(gl, "glTexParameteri");
    void(WINAPI * gl_tex_2d)(UINT, int, int, int, int, int, UINT, UINT, const void *) =
        (void *)GetProcAddress(gl, "glTexImage2D");

    WNDCLASSW wc = {.lpfnWndProc = DefWindowProcW,
                    .hInstance = GetModuleHandleW(0),
                    .lpszClassName = L"UboBindingTest"};
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(0, wc.lpszClassName, L"UBO binding regression", WS_OVERLAPPEDWINDOW, 10, 10, 128, 128, 0,
                             0, wc.hInstance, 0);
    HDC dc = GetDC(h);
    PIXELFORMATDESCRIPTOR pfd = {};
    DescribePixelFormat(dc, 1, sizeof(pfd), &pfd);
    check(SetPixelFormat(dc, 1, &pfd), "set pixel format");
    void *rc = wgl_create(dc);
    check(rc && wgl_current(dc, rc), "make GL context current");
    if (!rc)
        ExitProcess(1);

    UINT(WINAPI * gl_create_shader)(UINT) = (void *)wgl_proc("glCreateShader");
    void(WINAPI * gl_shader_src)(UINT, int, const char *const *, const int *) = (void *)wgl_proc("glShaderSource");
    void(WINAPI * gl_compile_shader)(UINT) = (void *)wgl_proc("glCompileShader");
    UINT(WINAPI * gl_create_prog)(void) = (void *)wgl_proc("glCreateProgram");
    void(WINAPI * gl_attach_shader)(UINT, UINT) = (void *)wgl_proc("glAttachShader");
    void(WINAPI * gl_link_prog)(UINT) = (void *)wgl_proc("glLinkProgram");
    void(WINAPI * gl_get_prog_iv)(UINT, UINT, int *) = (void *)wgl_proc("glGetProgramiv");
    void(WINAPI * gl_use_prog)(UINT) = (void *)wgl_proc("glUseProgram");
    void(WINAPI * gl_del_prog)(UINT) = (void *)wgl_proc("glDeleteProgram");
    void(WINAPI * gl_del_shader)(UINT) = (void *)wgl_proc("glDeleteShader");
    UINT(WINAPI * gl_get_ubi)(UINT, const char *) = (void *)wgl_proc("glGetUniformBlockIndex");
    void(WINAPI * gl_get_aub)(UINT, UINT, UINT, int *) = (void *)wgl_proc("glGetActiveUniformBlockiv");
    void(WINAPI * gl_gen_buf)(int, UINT *) = (void *)wgl_proc("glGenBuffers");
    void(WINAPI * gl_del_buf)(int, const UINT *) = (void *)wgl_proc("glDeleteBuffers");
    void(WINAPI * gl_bind_buf)(UINT, UINT) = (void *)wgl_proc("glBindBuffer");
    void(WINAPI * gl_bind_buf_base)(UINT, UINT, UINT) = (void *)wgl_proc("glBindBufferBase");
    void(WINAPI * gl_buf_data)(UINT, GLsizeiptr, const void *, UINT) = (void *)wgl_proc("glBufferData");
    void(WINAPI * gl_gen_vao)(int, UINT *) = (void *)wgl_proc("glGenVertexArrays");
    void(WINAPI * gl_bind_vao)(UINT) = (void *)wgl_proc("glBindVertexArray");
    void(WINAPI * gl_del_vao)(int, const UINT *) = (void *)wgl_proc("glDeleteVertexArrays");
    void(WINAPI * gl_gen_fbo)(int, UINT *) = (void *)wgl_proc("glGenFramebuffers");
    void(WINAPI * gl_bind_fbo)(UINT, UINT) = (void *)wgl_proc("glBindFramebuffer");
    void(WINAPI * gl_del_fbo)(int, const UINT *) = (void *)wgl_proc("glDeleteFramebuffers");
    void(WINAPI * gl_fbo_tex2d)(UINT, UINT, UINT, UINT, int) = (void *)wgl_proc("glFramebufferTexture2D");
    UINT(WINAPI * gl_check_fbo)(UINT) = (void *)wgl_proc("glCheckFramebufferStatus");

    check(gl_create_shader && gl_get_ubi && gl_get_aub && gl_bind_buf_base && gl_gen_fbo, "UBO entry points present");
    if (failures)
        ExitProcess(1);

    static const char *vs_src =
        "#version 430 core\n"
        "void main() {\n"
        "    uint idx = uint(gl_VertexID) % 3u;\n"
        "    gl_Position = vec4(float(idx & 1u) * 4.0 - 1.0, float((idx >> 1u) & 1u) * 4.0 - 1.0, 0.0, 1.0);\n"
        "}\n";
    static const char *fs_src =
        "#version 430 core\n"
        "#define SLOT_MAIN 8\n"
        "layout(std140, binding = 0) uniform RedBlock { vec4 unusedColor; } redBlock;\n"
        "layout(std140, binding = SLOT_MAIN) uniform ResolveDef { vec4 resolveColor; } resolveParam;\n"
        "out vec4 fragColor;\n"
        "void main() {\n"
        "    fragColor = resolveParam.resolveColor + redBlock.unusedColor * 0.0;\n"
        "}\n";

    UINT vs = gl_create_shader(GL_VERTEX_SHADER_VAL);
    UINT fs = gl_create_shader(GL_FRAGMENT_SHADER_VAL);
    gl_shader_src(vs, 1, &vs_src, 0);
    gl_shader_src(fs, 1, &fs_src, 0);
    gl_compile_shader(vs);
    gl_compile_shader(fs);
    UINT prog = gl_create_prog();
    gl_attach_shader(prog, vs);
    gl_attach_shader(prog, fs);
    gl_link_prog(prog);
    int linked = 0;
    gl_get_prog_iv(prog, GL_LINK_STATUS_VAL, &linked);
    check(linked == 1, "UBO explicit-binding program links");

    UINT bi_red = gl_get_ubi(prog, "RedBlock");
    UINT bi_res = gl_get_ubi(prog, "ResolveDef");
    int bind_red = -1, bind_res = -1;
    if (bi_red != ~0u)
        gl_get_aub(prog, bi_red, GL_UNIFORM_BLOCK_BINDING_VAL, &bind_red);
    if (bi_res != ~0u)
        gl_get_aub(prog, bi_res, GL_UNIFORM_BLOCK_BINDING_VAL, &bind_res);
    check(bind_red == 0 && bind_res == 8, "GL_UNIFORM_BLOCK_BINDING preserves layout(binding = 8)");

    UINT ubo[2] = {};
    gl_gen_buf(2, ubo);
    static const float red[4] = {1.0f, 0.0f, 0.0f, 1.0f};
    static const float green[4] = {0.0f, 1.0f, 0.0f, 1.0f};
    gl_bind_buf(GL_UNIFORM_BUFFER_VAL, ubo[0]);
    gl_buf_data(GL_UNIFORM_BUFFER_VAL, sizeof(red), red, GL_STATIC_DRAW_VAL);
    gl_bind_buf(GL_UNIFORM_BUFFER_VAL, ubo[1]);
    gl_buf_data(GL_UNIFORM_BUFFER_VAL, sizeof(green), green, GL_STATIC_DRAW_VAL);
    gl_bind_buf_base(GL_UNIFORM_BUFFER_VAL, 0, ubo[0]);
    gl_bind_buf_base(GL_UNIFORM_BUFFER_VAL, 8, ubo[1]);

    UINT fbo = 0, tex = 0, vao = 0;
    gl_gen_vao(1, &vao);
    gl_bind_vao(vao);
    gl_gen_tex(1, &tex);
    gl_bind_tex(GL_TEXTURE_2D_VAL, tex);
    gl_tex_i(GL_TEXTURE_2D_VAL, GL_TEXTURE_MIN_FILTER_VAL, GL_NEAREST_VAL);
    gl_tex_2d(GL_TEXTURE_2D_VAL, 0, GL_RGBA8_VAL, 16, 16, 0, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, 0);
    gl_gen_fbo(1, &fbo);
    gl_bind_fbo(GL_FRAMEBUFFER_VAL, fbo);
    gl_fbo_tex2d(GL_FRAMEBUFFER_VAL, GL_COLOR_ATTACHMENT0_VAL, GL_TEXTURE_2D_VAL, tex, 0);
    check(gl_check_fbo(GL_FRAMEBUFFER_VAL) == GL_FRAMEBUFFER_COMPLETE_VAL, "offscreen FBO complete");

    gl_viewport(0, 0, 16, 16);
    gl_clear_color(0.0f, 0.0f, 0.0f, 1.0f);
    gl_clear(GL_COLOR_BUFFER_BIT_VAL);
    gl_use_prog(prog);
    gl_draw_arrays(GL_TRIANGLES_VAL, 0, 3);
    check(gl_err() == GL_NO_ERROR_VAL, "fullscreen draw with layout(binding=8) UBO emits no error");

    unsigned char px[4] = {};
    gl_read_pixels(8, 8, 1, 1, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, px);
    check(px[0] == 0 && px[1] == 255 && px[2] == 0 && px[3] == 255,
          "shader samples explicit binding=8 UBO instead of slot 0");

    gl_bind_fbo(GL_FRAMEBUFFER_VAL, 0);
    gl_del_fbo(1, &fbo);
    gl_del_tex(1, &tex);
    gl_bind_vao(0);
    gl_del_vao(1, &vao);
    gl_del_buf(2, ubo);
    gl_del_prog(prog);
    gl_del_shader(vs);
    gl_del_shader(fs);
    wgl_current(0, 0);
    wgl_delete(rc);
    ReleaseDC(h, dc);
    DestroyWindow(h);

    if (!failures) {
        DWORD written;
        WriteFile(GetStdHandle((DWORD)-11), "GL UBO BINDING REGRESSION PASS\r\n", 32, &written, 0);
    }
    ExitProcess(failures ? 1 : 0);
}
