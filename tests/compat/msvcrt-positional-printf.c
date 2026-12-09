#include <mime/win32/winbase.h>
#include <stdarg.h>

int _fltused = 0x9875;

typedef void(__cdecl *INVALID_HANDLER)(const WCHAR *, const WCHAR *, const WCHAR *, UINT, ULONG_PTR);
typedef int(__cdecl *STDIO_VSWPRINTF_P)(ULONGLONG, WCHAR *, SIZE_T, const WCHAR *, void *, va_list);
typedef int(__cdecl *STDIO_VSPRINTF_P)(ULONGLONG, char *, SIZE_T, const char *, void *, va_list);

static LONG g_invalid_count = 0;

static void write_str(HANDLE out, const char *s)
{
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(out, s, n, &w, nullptr);
}

static void fail(HANDLE out, const char *msg)
{
    write_str(out, "FAIL: ");
    write_str(out, msg);
    write_str(out, "\n");
    ExitProcess(1);
}

static void __cdecl test_invalid_handler(const WCHAR *expr, const WCHAR *func, const WCHAR *file, UINT line,
                                         ULONG_PTR reserved)
{
    (void)expr;
    (void)func;
    (void)file;
    (void)line;
    (void)reserved;
    InterlockedIncrement(&g_invalid_count);
}

static int call_w(STDIO_VSWPRINTF_P fn, ULONGLONG opts, WCHAR *buf, SIZE_T sz, const WCHAR *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = fn(opts, buf, sz, fmt, nullptr, ap);
    va_end(ap);
    return r;
}

static int call_a(STDIO_VSPRINTF_P fn, ULONGLONG opts, char *buf, SIZE_T sz, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = fn(opts, buf, sz, fmt, nullptr, ap);
    va_end(ap);
    return r;
}

static int wstr_eq(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

void mainCRTStartup(void)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    HMODULE ucrt = LoadLibraryA("ucrtbase.dll");
    HMODULE apiset = LoadLibraryA("api-ms-win-crt-stdio-l1-1-0.dll");
    if (!ucrt || !apiset)
        fail(out, "LoadLibrary ucrtbase / api-ms-win-crt-stdio failed");

    INVALID_HANDLER(__cdecl * set_handler)(INVALID_HANDLER) =
        (INVALID_HANDLER(__cdecl *)(INVALID_HANDLER))(void *)GetProcAddress(ucrt, "_set_invalid_parameter_handler");
    STDIO_VSWPRINTF_P fn_w = (STDIO_VSWPRINTF_P)(void *)GetProcAddress(apiset, "__stdio_common_vswprintf_p");
    STDIO_VSPRINTF_P fn_a = (STDIO_VSPRINTF_P)(void *)GetProcAddress(apiset, "__stdio_common_vsprintf_p");
    if (!set_handler || !fn_w || !fn_a)
        fail(out, "GetProcAddress failed");

    INVALID_HANDLER prev = set_handler(test_invalid_handler);

    /* Count-only calls (NULL buffer, size 0) matching SimLabCore.dll's _vscwprintf_p usage. */
    if (call_w(fn_w, 2, nullptr, 0, L"%0.17g %ls", 1.5, L"viz") != 7 || g_invalid_count != 0)
        fail(out, "wide count-only (options=2, NULL, 0) failed");

    if (call_w(fn_w, 0, nullptr, 0, L"%2$ls %1$d", 42, L"ok") != 5 || g_invalid_count != 0)
        fail(out, "wide count-only positional failed");

    WCHAR wbuf[32];
    if (call_w(fn_w, 0, wbuf, 32, L"%0.17g %ls", 1.5, L"viz") != 7 || !wstr_eq(wbuf, L"1.5 viz") ||
        g_invalid_count != 0)
        fail(out, "wide format write failed");

    if (call_w(fn_w, 2, wbuf, 4, L"%2$ls %1$d", 42, L"hello") != 8 || wbuf[3] != 0 || g_invalid_count != 0)
        fail(out, "wide snprintf-mode truncation failed");

    wbuf[0] = L'x';
    if (call_w(fn_w, 0, wbuf, 4, L"%2$ls %1$d", 42, L"hello") != -1 || wbuf[0] != 0 || g_invalid_count != 1)
        fail(out, "wide small buffer ERANGE check failed");

    /* Narrow count-only and formatting. */
    if (call_a(fn_a, 2, nullptr, 0, "%0.17g %s", 1.5, "viz") != 7 || g_invalid_count != 1)
        fail(out, "narrow count-only failed");

    char abuf[32];
    if (call_a(fn_a, 0, abuf, 32, "%2$s %1$d", 42, "ok") != 5 || !str_eq(abuf, "ok 42") || g_invalid_count != 1)
        fail(out, "narrow positional format failed");

    if (call_a(fn_a, 2, abuf, 4, "%2$s %1$d", 42, "hello") != 8 || abuf[3] != 0 || g_invalid_count != 1)
        fail(out, "narrow snprintf-mode truncation failed");

    /* Invalid parameter cases must still invoke the invalid parameter handler. */
    if (call_w(fn_w, 0, wbuf, 0, L"hi") != -1 || g_invalid_count != 2)
        fail(out, "wide non-null buf size=0 options=0 did not trigger invalid handler");

    if (call_w(fn_w, 2, nullptr, 4, L"hi") != -1 || g_invalid_count != 3)
        fail(out, "wide null buf size>0 did not trigger invalid handler");

    if (call_a(fn_a, 2, nullptr, 4, "hi") != -1 || g_invalid_count != 4)
        fail(out, "narrow null buf size>0 did not trigger invalid handler");

    set_handler(prev);
    write_str(out, "MSVCRT POSITIONAL PRINTF PASS\n");
    ExitProcess(0);
}
