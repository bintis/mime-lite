/* Proxy texture queries update capability metadata without touching pixels or real bound textures. */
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

enum {
    GL_NO_ERROR_VAL = 0,
    GL_INVALID_ENUM_VAL = 0x0500,
    GL_INVALID_VALUE_VAL = 0x0501,
    GL_INVALID_OPERATION_VAL = 0x0502,
    GL_TEXTURE_1D_VAL = 0x0DE0,
    GL_TEXTURE_2D_VAL = 0x0DE1,
    GL_UNSIGNED_BYTE_VAL = 0x1401,
    GL_RGB_VAL = 0x1907,
    GL_RGBA_VAL = 0x1908,
    GL_RGBA8_VAL = 0x8058,
    GL_TEXTURE_RED_SIZE_VAL = 0x805C,
    GL_TEXTURE_ALPHA_SIZE_VAL = 0x805F,
    GL_TEXTURE_WIDTH_VAL = 0x1000,
    GL_TEXTURE_HEIGHT_VAL = 0x1001,
    GL_TEXTURE_DEPTH_VAL = 0x8071,
    GL_TEXTURE_INTERNAL_FORMAT_VAL = 0x1003,
    GL_TEXTURE_COMPRESSED_VAL = 0x86A1,
    GL_TEXTURE_SAMPLES_VAL = 0x9106,
    GL_PROXY_TEXTURE_1D_VAL = 0x8063,
    GL_PROXY_TEXTURE_2D_VAL = 0x8064,
    GL_PROXY_TEXTURE_3D_VAL = 0x8070,
    GL_PROXY_TEXTURE_RECTANGLE_VAL = 0x84F7,
    GL_PROXY_TEXTURE_CUBE_MAP_VAL = 0x851B,
    GL_PROXY_TEXTURE_1D_ARRAY_VAL = 0x8C19,
    GL_PROXY_TEXTURE_2D_ARRAY_VAL = 0x8C1B,
    GL_PROXY_TEXTURE_2D_MULTISAMPLE_VAL = 0x9101,
    GL_COMPRESSED_RGBA_S3TC_DXT5_VAL = 0x83F3,
    GL_MAX_TEXTURE_SIZE_VAL = 0x0D33,
    GL_MAX_3D_TEXTURE_SIZE_VAL = 0x8073,
    GL_MAX_ARRAY_TEXTURE_LAYERS_VAL = 0x88FF,
    GL_R32UI_VAL = 0x8236,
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
    void(WINAPI * gl_gen_tex)(int, UINT *) = (void *)GetProcAddress(gl, "glGenTextures");
    void(WINAPI * gl_bind_tex)(UINT, UINT) = (void *)GetProcAddress(gl, "glBindTexture");
    void(WINAPI * gl_del_tex)(int, const UINT *) = (void *)GetProcAddress(gl, "glDeleteTextures");
    void(WINAPI * gl_tex_1d)(UINT, int, int, int, int, UINT, UINT, const void *) =
        (void *)GetProcAddress(gl, "glTexImage1D");
    void(WINAPI * gl_tex_2d)(UINT, int, int, int, int, int, UINT, UINT, const void *) =
        (void *)GetProcAddress(gl, "glTexImage2D");
    void(WINAPI * gl_get_lvl_iv)(UINT, int, UINT, int *) =
        (void *)GetProcAddress(gl, "glGetTexLevelParameteriv");
    void(WINAPI * gl_get_lvl_fv)(UINT, int, UINT, float *) =
        (void *)GetProcAddress(gl, "glGetTexLevelParameterfv");

    check(wgl_create && wgl_current && wgl_delete && wgl_proc && gl_err && gl_get_iv && gl_gen_tex && gl_bind_tex &&
              gl_del_tex && gl_tex_1d && gl_tex_2d && gl_get_lvl_iv && gl_get_lvl_fv,
          "OpenGL core texture entry points");
    if (failures)
        ExitProcess(1);

    WNDCLASSW wc = {.lpfnWndProc = DefWindowProcW,
                    .hInstance = GetModuleHandleW(0),
                    .lpszClassName = L"ProxyTexTest"};
    RegisterClassW(&wc);
    HWND h = CreateWindowExW(0, wc.lpszClassName, L"Proxy texture regression", WS_OVERLAPPEDWINDOW, 10, 10, 128, 128,
                             0, 0, wc.hInstance, 0);
    HDC dc = GetDC(h);
    PIXELFORMATDESCRIPTOR pfd = {};
    DescribePixelFormat(dc, 1, sizeof(pfd), &pfd);
    check(SetPixelFormat(dc, 1, &pfd), "set pixel format");
    void *rc = wgl_create(dc);
    check(rc && wgl_current(dc, rc), "make GL context current");
    if (!rc)
        ExitProcess(1);

    void(WINAPI * gl_tex_3d)(UINT, int, int, int, int, int, int, UINT, UINT, const void *) =
        (void *)wgl_proc("glTexImage3D");
    void(WINAPI * gl_comp_2d)(UINT, int, UINT, int, int, int, int, const void *) =
        (void *)wgl_proc("glCompressedTexImage2D");
    void(WINAPI * gl_tex_2d_ms)(UINT, int, UINT, int, int, BYTE) =
        (void *)wgl_proc("glTexImage2DMultisample");
    check(gl_tex_3d && gl_comp_2d && gl_tex_2d_ms, "extended texture entry points");

    while (gl_err() != GL_NO_ERROR_VAL) {
    }

    int max2d = 0, max3d = 0, max_layers = 0;
    gl_get_iv(GL_MAX_TEXTURE_SIZE_VAL, &max2d);
    gl_get_iv(GL_MAX_3D_TEXTURE_SIZE_VAL, &max3d);
    gl_get_iv(GL_MAX_ARRAY_TEXTURE_LAYERS_VAL, &max_layers);
    check(max2d >= 1024 && max3d >= 256 && max_layers >= 256, "reported texture dimension limits are positive");

    /* Bound real texture stays untouched while proxy queries run (including with bad pixels pointer). */
    UINT tex = 0;
    gl_gen_tex(1, &tex);
    gl_bind_tex(GL_TEXTURE_2D_VAL, tex);
    unsigned char real_px[4 * 4 * 4] = {};
    gl_tex_2d(GL_TEXTURE_2D_VAL, 0, GL_RGBA8_VAL, 4, 4, 0, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, real_px);
    check(gl_err() == GL_NO_ERROR_VAL, "real 4x4 texture upload succeeds");

    const void *bad_ptr = (const void *)(ULONG_PTR)0x1;
    gl_tex_2d(GL_PROXY_TEXTURE_2D_VAL, 0, GL_RGBA_VAL, 256, 256, 0, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, bad_ptr);
    check(gl_err() == GL_NO_ERROR_VAL, "GL_PROXY_TEXTURE_2D 256x256 with unmapped pixels pointer emits no error");

    int w = -1, h_val = -1, fmt = -1, rbits = -1, abits = -1;
    float fw = -1.0f;
    gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_VAL, 0, GL_TEXTURE_WIDTH_VAL, &w);
    gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_VAL, 0, GL_TEXTURE_HEIGHT_VAL, &h_val);
    gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_VAL, 0, GL_TEXTURE_INTERNAL_FORMAT_VAL, &fmt);
    gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_VAL, 0, GL_TEXTURE_RED_SIZE_VAL, &rbits);
    gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_VAL, 0, GL_TEXTURE_ALPHA_SIZE_VAL, &abits);
    gl_get_lvl_fv(GL_PROXY_TEXTURE_2D_VAL, 0, GL_TEXTURE_WIDTH_VAL, &fw);
    check(w == 256 && h_val == 256 && fmt == GL_RGBA_VAL && rbits == 8 && abits == 8 && fw == 256.0f,
          "GL_PROXY_TEXTURE_2D level 0 reports 256x256 RGBA metadata");

    /* Mipmap levels are tracked independently. */
    gl_tex_2d(GL_PROXY_TEXTURE_2D_VAL, 1, GL_RGB_VAL, 128, 128, 0, GL_RGB_VAL, GL_UNSIGNED_BYTE_VAL, bad_ptr);
    check(gl_err() == GL_NO_ERROR_VAL, "GL_PROXY_TEXTURE_2D level 1 succeeds");
    gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_VAL, 1, GL_TEXTURE_WIDTH_VAL, &w);
    gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_VAL, 1, GL_TEXTURE_ALPHA_SIZE_VAL, &abits);
    check(w == 128 && abits == 0, "GL_PROXY_TEXTURE_2D level 1 reports 128 and 0 alpha bits for GL_RGB");

    /* Oversized proxy clears only the queried level to zero without error. */
    gl_tex_2d(GL_PROXY_TEXTURE_2D_VAL, 0, GL_RGBA8_VAL, max2d * 2, max2d * 2, 0, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL,
              bad_ptr);
    check(gl_err() == GL_NO_ERROR_VAL, "oversized GL_PROXY_TEXTURE_2D sets no GL error");
    gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_VAL, 0, GL_TEXTURE_WIDTH_VAL, &w);
    gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_VAL, 0, GL_TEXTURE_HEIGHT_VAL, &h_val);
    gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_VAL, 0, GL_TEXTURE_INTERNAL_FORMAT_VAL, &fmt);
    gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_VAL, 0, GL_TEXTURE_RED_SIZE_VAL, &rbits);
    check(w == 0 && h_val == 0 && fmt == 0 && rbits == 0, "oversized GL_PROXY_TEXTURE_2D level 0 clears to zero");

    gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_VAL, 1, GL_TEXTURE_WIDTH_VAL, &w);
    check(w == 128, "GL_PROXY_TEXTURE_2D level 1 stays intact after level 0 overflow");

    /* Bound real texture must still be 4x4. */
    gl_get_lvl_iv(GL_TEXTURE_2D_VAL, 0, GL_TEXTURE_WIDTH_VAL, &w);
    gl_get_lvl_iv(GL_TEXTURE_2D_VAL, 0, GL_TEXTURE_HEIGHT_VAL, &h_val);
    check(w == 4 && h_val == 4, "bound real GL_TEXTURE_2D remains 4x4");

    /* Negative dimension raises GL_INVALID_VALUE. */
    gl_tex_2d(GL_PROXY_TEXTURE_2D_VAL, 0, GL_RGBA8_VAL, -1, 64, 0, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, 0);
    check(gl_err() == GL_INVALID_VALUE_VAL, "negative proxy width emits GL_INVALID_VALUE");

    /* Format/type mismatch raises GL_INVALID_OPERATION. */
    gl_tex_2d(GL_PROXY_TEXTURE_2D_VAL, 0, GL_R32UI_VAL, 64, 64, 0, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, 0);
    check(gl_err() == GL_INVALID_OPERATION_VAL, "integer/non-integer proxy mismatch emits GL_INVALID_OPERATION");

    /* Cubemap proxy requires square faces; non-square clears to zero without error. */
    gl_tex_2d(GL_PROXY_TEXTURE_CUBE_MAP_VAL, 0, GL_RGBA8_VAL, 64, 32, 0, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, 0);
    check(gl_err() == GL_NO_ERROR_VAL, "non-square proxy cubemap emits no error");
    gl_get_lvl_iv(GL_PROXY_TEXTURE_CUBE_MAP_VAL, 0, GL_TEXTURE_WIDTH_VAL, &w);
    check(w == 0, "non-square proxy cubemap clears width to zero");
    gl_tex_2d(GL_PROXY_TEXTURE_CUBE_MAP_VAL, 0, GL_RGBA8_VAL, 64, 64, 0, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, 0);
    gl_get_lvl_iv(GL_PROXY_TEXTURE_CUBE_MAP_VAL, 0, GL_TEXTURE_WIDTH_VAL, &w);
    check(gl_err() == GL_NO_ERROR_VAL && w == 64, "square proxy cubemap reports width 64");

    /* 1D, 3D, 2D_ARRAY, RECTANGLE, compressed, and multisample proxies. */
    gl_tex_1d(GL_PROXY_TEXTURE_1D_VAL, 0, GL_RGBA8_VAL, 512, 0, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, bad_ptr);
    gl_get_lvl_iv(GL_PROXY_TEXTURE_1D_VAL, 0, GL_TEXTURE_WIDTH_VAL, &w);
    check(gl_err() == GL_NO_ERROR_VAL && w == 512, "GL_PROXY_TEXTURE_1D reports 512");

    gl_tex_2d(GL_PROXY_TEXTURE_RECTANGLE_VAL, 0, GL_RGBA8_VAL, 300, 200, 0, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, 0);
    gl_get_lvl_iv(GL_PROXY_TEXTURE_RECTANGLE_VAL, 0, GL_TEXTURE_WIDTH_VAL, &w);
    gl_get_lvl_iv(GL_PROXY_TEXTURE_RECTANGLE_VAL, 0, GL_TEXTURE_HEIGHT_VAL, &h_val);
    check(gl_err() == GL_NO_ERROR_VAL && w == 300 && h_val == 200, "GL_PROXY_TEXTURE_RECTANGLE reports 300x200");

    gl_tex_2d(GL_PROXY_TEXTURE_1D_ARRAY_VAL, 0, GL_RGBA8_VAL, 256, 32, 0, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, 0);
    gl_get_lvl_iv(GL_PROXY_TEXTURE_1D_ARRAY_VAL, 0, GL_TEXTURE_HEIGHT_VAL, &h_val);
    check(gl_err() == GL_NO_ERROR_VAL && h_val == 32, "GL_PROXY_TEXTURE_1D_ARRAY reports 32 layers");

    if (gl_tex_3d) {
        int d = 0;
        gl_tex_3d(GL_PROXY_TEXTURE_3D_VAL, 0, GL_RGBA8_VAL, 64, 32, 16, 0, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, bad_ptr);
        gl_get_lvl_iv(GL_PROXY_TEXTURE_3D_VAL, 0, GL_TEXTURE_DEPTH_VAL, &d);
        check(gl_err() == GL_NO_ERROR_VAL && d == 16, "GL_PROXY_TEXTURE_3D reports depth 16");

        gl_tex_3d(GL_PROXY_TEXTURE_3D_VAL, 0, GL_RGBA8_VAL, max3d * 2, 16, 16, 0, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, 0);
        gl_get_lvl_iv(GL_PROXY_TEXTURE_3D_VAL, 0, GL_TEXTURE_DEPTH_VAL, &d);
        check(gl_err() == GL_NO_ERROR_VAL && d == 0, "oversized GL_PROXY_TEXTURE_3D clears depth to zero");

        gl_tex_3d(GL_PROXY_TEXTURE_2D_ARRAY_VAL, 0, GL_RGBA8_VAL, 128, 128, 12, 0, GL_RGBA_VAL, GL_UNSIGNED_BYTE_VAL, 0);
        gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_ARRAY_VAL, 0, GL_TEXTURE_DEPTH_VAL, &d);
        check(gl_err() == GL_NO_ERROR_VAL && d == 12, "GL_PROXY_TEXTURE_2D_ARRAY reports 12 layers");
    }

    if (gl_comp_2d) {
        int comp = 0;
        gl_comp_2d(GL_PROXY_TEXTURE_2D_VAL, 0, GL_COMPRESSED_RGBA_S3TC_DXT5_VAL, 128, 128, 0, 16384, bad_ptr);
        gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_VAL, 0, GL_TEXTURE_WIDTH_VAL, &w);
        gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_VAL, 0, GL_TEXTURE_COMPRESSED_VAL, &comp);
        check(gl_err() == GL_NO_ERROR_VAL && w == 128 && comp == 1, "compressed GL_PROXY_TEXTURE_2D reports 128 and compressed");
    }

    if (gl_tex_2d_ms) {
        int samp = 0;
        gl_tex_2d_ms(GL_PROXY_TEXTURE_2D_MULTISAMPLE_VAL, 4, GL_RGBA8_VAL, 64, 64, 1);
        gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_MULTISAMPLE_VAL, 0, GL_TEXTURE_SAMPLES_VAL, &samp);
        check(gl_err() == GL_NO_ERROR_VAL && samp == 4, "GL_PROXY_TEXTURE_2D_MULTISAMPLE reports 4 samples");
        gl_tex_2d_ms(GL_PROXY_TEXTURE_2D_MULTISAMPLE_VAL, 64, GL_RGBA8_VAL, 64, 64, 1);
        gl_get_lvl_iv(GL_PROXY_TEXTURE_2D_MULTISAMPLE_VAL, 0, GL_TEXTURE_SAMPLES_VAL, &samp);
        check(gl_err() == GL_NO_ERROR_VAL && samp == 0, "oversampled GL_PROXY_TEXTURE_2D_MULTISAMPLE clears to zero");
    }

    gl_bind_tex(GL_TEXTURE_2D_VAL, 0);
    gl_del_tex(1, &tex);
    wgl_current(0, 0);
    wgl_delete(rc);
    ReleaseDC(h, dc);
    DestroyWindow(h);

    if (!failures) {
        DWORD written;
        WriteFile(GetStdHandle((DWORD)-11), "GL PROXY TEXTURE REGRESSION PASS\r\n", 34, &written, 0);
    }
    ExitProcess(failures ? 1 : 0);
}
