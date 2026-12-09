/* Non-separable vertex-only programs, GPU indirect buffer population, binding queries, and >64 MiB buffer storage. */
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

typedef ptrdiff_t GLintptr;
typedef size_t GLsizeiptr;

enum {
    GL_NO_ERROR_VAL = 0,
    GL_TRIANGLES_VAL = 0x0004,
    GL_POINTS_VAL = 0x0000,
    GL_UNSIGNED_SHORT_VAL = 0x1403,
    GL_UNSIGNED_BYTE_VAL = 0x1401,
    GL_RGBA_VAL = 0x1908,
    GL_RGBA8_VAL = 0x8058,
    GL_COLOR_BUFFER_BIT_VAL = 0x00004000,
    GL_ARRAY_BUFFER_VAL = 0x8892,
    GL_ELEMENT_ARRAY_BUFFER_VAL = 0x8893,
    GL_STATIC_DRAW_VAL = 0x88E4,
    GL_DYNAMIC_DRAW_VAL = 0x88E8,
    GL_DYNAMIC_STORAGE_BIT_VAL = 0x0100,
    GL_DRAW_INDIRECT_BUFFER_VAL = 0x8F3F,
    GL_DRAW_INDIRECT_BUFFER_BINDING_VAL = 0x8F43,
    GL_PARAMETER_BUFFER_VAL = 0x80EE,
    GL_PARAMETER_BUFFER_BINDING_VAL = 0x80EF,
    GL_SHADER_STORAGE_BUFFER_VAL = 0x90D2,
    GL_RASTERIZER_DISCARD_VAL = 0x8C89,
    GL_COMMAND_BARRIER_BIT_VAL = 0x00000040,
    GL_SHADER_STORAGE_BARRIER_BIT_VAL = 0x00002000,
    GL_VERTEX_SHADER_VAL = 0x8B31,
    GL_FRAGMENT_SHADER_VAL = 0x8B30,
    GL_COMPILE_STATUS_VAL = 0x8B81,
    GL_LINK_STATUS_VAL = 0x8B82,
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
    void(WINAPI * gl_get_iv)(UINT, int *) = (void *)GetProcAddress(gl, "glGetIntegerv");
    void(WINAPI * gl_enable)(UINT) = (void *)GetProcAddress(gl, "glEnable");
    void(WINAPI * gl_disable)(UINT) = (void *)GetProcAddress(gl, "glDisable");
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
                    .lpszClassName = L"VertexIndirectTest"};
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(0, wc.lpszClassName, L"Vertex indirect regression", WS_OVERLAPPEDWINDOW, 10, 10, 128,
                             128, 0, 0, wc.hInstance, 0);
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
    void(WINAPI * gl_get_shader_iv)(UINT, UINT, int *) = (void *)wgl_proc("glGetShaderiv");
    void(WINAPI * gl_del_shader)(UINT) = (void *)wgl_proc("glDeleteShader");
    UINT(WINAPI * gl_create_prog)(void) = (void *)wgl_proc("glCreateProgram");
    void(WINAPI * gl_attach_shader)(UINT, UINT) = (void *)wgl_proc("glAttachShader");
    void(WINAPI * gl_link_prog)(UINT) = (void *)wgl_proc("glLinkProgram");
    void(WINAPI * gl_get_prog_iv)(UINT, UINT, int *) = (void *)wgl_proc("glGetProgramiv");
    void(WINAPI * gl_use_prog)(UINT) = (void *)wgl_proc("glUseProgram");
    void(WINAPI * gl_del_prog)(UINT) = (void *)wgl_proc("glDeleteProgram");
    void(WINAPI * gl_gen_buf)(int, UINT *) = (void *)wgl_proc("glGenBuffers");
    void(WINAPI * gl_create_buf)(int, UINT *) = (void *)wgl_proc("glCreateBuffers");
    void(WINAPI * gl_del_buf)(int, const UINT *) = (void *)wgl_proc("glDeleteBuffers");
    void(WINAPI * gl_bind_buf)(UINT, UINT) = (void *)wgl_proc("glBindBuffer");
    void(WINAPI * gl_bind_buf_base)(UINT, UINT, UINT) = (void *)wgl_proc("glBindBufferBase");
    void(WINAPI * gl_buf_data)(UINT, GLsizeiptr, const void *, UINT) = (void *)wgl_proc("glBufferData");
    void(WINAPI * gl_named_buf_storage)(UINT, GLsizeiptr, const void *, UINT) =
        (void *)wgl_proc("glNamedBufferStorage");
    void(WINAPI * gl_gen_vao)(int, UINT *) = (void *)wgl_proc("glGenVertexArrays");
    void(WINAPI * gl_bind_vao)(UINT) = (void *)wgl_proc("glBindVertexArray");
    void(WINAPI * gl_del_vao)(int, const UINT *) = (void *)wgl_proc("glDeleteVertexArrays");
    void(WINAPI * gl_enable_attr)(UINT) = (void *)wgl_proc("glEnableVertexAttribArray");
    void(WINAPI * gl_attr_ptr)(UINT, int, UINT, BYTE, int, const void *) = (void *)wgl_proc("glVertexAttribPointer");
    void(WINAPI * gl_mem_barrier)(UINT) = (void *)wgl_proc("glMemoryBarrier");
    void(WINAPI * gl_multi_elem_indirect)(UINT, UINT, const void *, int, int) =
        (void *)wgl_proc("glMultiDrawElementsIndirect");
    void(WINAPI * gl_gen_fbo)(int, UINT *) = (void *)wgl_proc("glGenFramebuffers");
    void(WINAPI * gl_bind_fbo)(UINT, UINT) = (void *)wgl_proc("glBindFramebuffer");
    void(WINAPI * gl_del_fbo)(int, const UINT *) = (void *)wgl_proc("glDeleteFramebuffers");
    void(WINAPI * gl_fbo_tex2d)(UINT, UINT, UINT, UINT, int) = (void *)wgl_proc("glFramebufferTexture2D");
    UINT(WINAPI * gl_check_fbo)(UINT) = (void *)wgl_proc("glCheckFramebufferStatus");

    check(gl_create_shader && gl_link_prog && gl_create_buf && gl_named_buf_storage && gl_multi_elem_indirect &&
              gl_mem_barrier && gl_gen_fbo,
          "required GL 4.3+ entry points present");
    if (failures)
        ExitProcess(1);

    while (gl_err() != GL_NO_ERROR_VAL) {
    }

    /* 1. Vertex-only non-separable culling shader links cleanly, while fragment-only still fails. */
    static const char *cull_vs_src =
        "#version 430 core\n"
        "struct DrawCmd {\n"
        "    uint count;\n"
        "    uint instanceCount;\n"
        "    uint firstIndex;\n"
        "    uint baseVertex;\n"
        "    uint baseInstance;\n"
        "};\n"
        "layout(std430, binding = 0) buffer OutCmds {\n"
        "    uint draw_count;\n"
        "    uint pad0;\n"
        "    uint pad1;\n"
        "    uint pad2;\n"
        "    DrawCmd cmds[];\n"
        "};\n"
        "void main() {\n"
        "    uint idx = atomicAdd(draw_count, 1u);\n"
        "    cmds[idx].count = 6u;\n"
        "    cmds[idx].instanceCount = 1u;\n"
        "    cmds[idx].firstIndex = 0u;\n"
        "    cmds[idx].baseVertex = 0u;\n"
        "    cmds[idx].baseInstance = 0u;\n"
        "}\n";
    UINT cull_vs = gl_create_shader(GL_VERTEX_SHADER_VAL);
    gl_shader_src(cull_vs, 1, &cull_vs_src, 0);
    gl_compile_shader(cull_vs);
    int compiled = 0;
    gl_get_shader_iv(cull_vs, GL_COMPILE_STATUS_VAL, &compiled);
    check(compiled == 1, "vertex-only culling shader compiles");

    UINT cull_prog = gl_create_prog();
    gl_attach_shader(cull_prog, cull_vs);
    gl_link_prog(cull_prog);
    int linked = 0;
    gl_get_prog_iv(cull_prog, GL_LINK_STATUS_VAL, &linked);
    check(linked == 1 && gl_err() == GL_NO_ERROR_VAL, "non-separable vertex-only program links without fragment shader");

    static const char *draw_vs_src =
        "#version 330 core\n"
        "layout(location = 0) in vec2 aPos;\n"
        "void main() { gl_Position = vec4(aPos, 0.0, 1.0); }\n";
    static const char *draw_fs_src =
        "#version 330 core\n"
        "out vec4 FragColor;\n"
        "void main() { FragColor = vec4(0.0, 1.0, 0.0, 1.0); }\n";
    UINT draw_vs = gl_create_shader(GL_VERTEX_SHADER_VAL);
    UINT draw_fs = gl_create_shader(GL_FRAGMENT_SHADER_VAL);
    gl_shader_src(draw_vs, 1, &draw_vs_src, 0);
    gl_shader_src(draw_fs, 1, &draw_fs_src, 0);
    gl_compile_shader(draw_vs);
    gl_compile_shader(draw_fs);

    /* Fragment-only non-separable program must still fail linking. */
    UINT fs_only_prog = gl_create_prog();
    gl_attach_shader(fs_only_prog, draw_fs);
    gl_link_prog(fs_only_prog);
    int fs_linked = 1;
    gl_get_prog_iv(fs_only_prog, GL_LINK_STATUS_VAL, &fs_linked);
    check(fs_linked == 0, "non-separable fragment-only program still fails link");
    while (gl_err() != GL_NO_ERROR_VAL) {
    }

    UINT draw_prog = gl_create_prog();
    gl_attach_shader(draw_prog, draw_vs);
    gl_attach_shader(draw_prog, draw_fs);
    gl_link_prog(draw_prog);
    gl_get_prog_iv(draw_prog, GL_LINK_STATUS_VAL, &linked);
    check(linked == 1, "draw program links");

    /* 2. Query indirect and parameter buffer bindings cleanly without GL_INVALID_ENUM. */
    UINT bufs[4] = {};
    gl_gen_buf(4, bufs);
    unsigned char zero_indirect[64] = {};
    gl_bind_buf(GL_SHADER_STORAGE_BUFFER_VAL, bufs[0]);
    gl_buf_data(GL_SHADER_STORAGE_BUFFER_VAL, sizeof(zero_indirect), zero_indirect, GL_DYNAMIC_DRAW_VAL);
    gl_bind_buf(GL_DRAW_INDIRECT_BUFFER_VAL, bufs[0]);
    gl_bind_buf(GL_PARAMETER_BUFFER_VAL, bufs[1]);
    int dib = 0, pb = 0;
    gl_get_iv(GL_DRAW_INDIRECT_BUFFER_BINDING_VAL, &dib);
    gl_get_iv(GL_PARAMETER_BUFFER_BINDING_VAL, &pb);
    check(gl_err() == GL_NO_ERROR_VAL && dib == (int)bufs[0] && pb == (int)bufs[1],
          "GL_DRAW_INDIRECT_BUFFER_BINDING and GL_PARAMETER_BUFFER_BINDING query bound names");
    gl_bind_buf(GL_DRAW_INDIRECT_BUFFER_VAL, 0);
    gl_bind_buf(GL_PARAMETER_BUFFER_VAL, 0);

    /* 3. Execute vertex-only culling pass under GL_RASTERIZER_DISCARD to populate indirect command, then draw! */
    UINT vao = 0;
    gl_gen_vao(1, &vao);
    gl_bind_vao(vao);

    static const float quad_verts[8] = {-1.f, -1.f, 1.f, -1.f, 1.f, 1.f, -1.f, 1.f};
    static const unsigned short quad_idx[6] = {0, 1, 2, 0, 2, 3};
    gl_bind_buf(GL_ARRAY_BUFFER_VAL, bufs[1]);
    gl_buf_data(GL_ARRAY_BUFFER_VAL, sizeof(quad_verts), quad_verts, GL_STATIC_DRAW_VAL);
    gl_enable_attr(0);
    gl_attr_ptr(0, 2, 0x1406 /* GL_FLOAT */, 0, 0, 0);
    gl_bind_buf(GL_ELEMENT_ARRAY_BUFFER_VAL, bufs[2]);
    gl_buf_data(GL_ELEMENT_ARRAY_BUFFER_VAL, sizeof(quad_idx), quad_idx, GL_STATIC_DRAW_VAL);

    UINT fbo = 0, tex = 0;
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

    gl_enable(GL_RASTERIZER_DISCARD_VAL);
    gl_use_prog(cull_prog);
    gl_bind_buf_base(GL_SHADER_STORAGE_BUFFER_VAL, 0, bufs[0]);
    gl_draw_arrays(GL_POINTS_VAL, 0, 1);
    gl_disable(GL_RASTERIZER_DISCARD_VAL);
    gl_mem_barrier(GL_COMMAND_BARRIER_BIT_VAL | GL_SHADER_STORAGE_BARRIER_BIT_VAL);

    gl_use_prog(draw_prog);
    gl_bind_buf(GL_DRAW_INDIRECT_BUFFER_VAL, bufs[0]);
    gl_multi_elem_indirect(GL_TRIANGLES_VAL, GL_UNSIGNED_SHORT_VAL, (const void *)(ULONG_PTR)16, 1, 0);
    check(gl_err() == GL_NO_ERROR_VAL, "glMultiDrawElementsIndirect after vertex-only cull succeeds");

    unsigned char px[4] = {};
    gl_read_pixels(8, 8, 1, 1, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, px);
    check(px[0] == 0 && px[1] == 255 && px[2] == 0 && px[3] == 255,
          "rendered FBO center pixel is green from GPU-written indirect command");

    /* 4. Large glNamedBufferStorage > 64 MiB (80 MiB everywhere, plus 291 MiB on x64). */
    UINT big_buf = 0;
    gl_create_buf(1, &big_buf);
    gl_named_buf_storage(big_buf, (GLsizeiptr)0x05000000u, 0, GL_DYNAMIC_STORAGE_BIT_VAL);
    check(gl_err() == GL_NO_ERROR_VAL, "80 MiB glNamedBufferStorage succeeds");
    gl_del_buf(1, &big_buf);
#ifdef __x86_64__
    gl_create_buf(1, &big_buf);
    gl_named_buf_storage(big_buf, (GLsizeiptr)0x12336000u, 0, GL_DYNAMIC_STORAGE_BIT_VAL);
    check(gl_err() == GL_NO_ERROR_VAL, "291 MiB glNamedBufferStorage succeeds on x64");
    gl_del_buf(1, &big_buf);
#endif

    gl_bind_fbo(GL_FRAMEBUFFER_VAL, 0);
    gl_del_fbo(1, &fbo);
    gl_del_tex(1, &tex);
    gl_bind_vao(0);
    gl_del_vao(1, &vao);
    gl_del_buf(4, bufs);
    gl_del_prog(cull_prog);
    gl_del_prog(fs_only_prog);
    gl_del_prog(draw_prog);
    gl_del_shader(cull_vs);
    gl_del_shader(draw_vs);
    gl_del_shader(draw_fs);
    wgl_current(0, 0);
    wgl_delete(rc);
    ReleaseDC(h, dc);
    DestroyWindow(h);

    if (!failures) {
        DWORD written;
        WriteFile(GetStdHandle((DWORD)-11), "GL VERTEX INDIRECT REGRESSION PASS\r\n", 36, &written, 0);
    }
    ExitProcess(failures ? 1 : 0);
}
