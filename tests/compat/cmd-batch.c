/* Run plain batch files through the real command interpreter. */
#include <mime/win32/winbase.h>

static unsigned failures;

static void out(const char *s)
{
    DWORD n = 0, written;
    while (s[n]) n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &written, NULL);
}

static void check(BOOL ok, const char *label)
{
    if (!ok) failures++;
    out(ok ? "PASS " : "FAIL ");
    out(label);
    out("\r\n");
}

static void append(WCHAR *path, const WCHAR *suffix)
{
    while (*path) path++;
    while ((*path++ = *suffix++)) {}
}

static BOOL run(const WCHAR *path, const char *contents, DWORD size, DWORD *code)
{
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return FALSE;
    DWORD written;
    BOOL ok = WriteFile(f, contents, size, &written, NULL) && written == size;
    CloseHandle(f);
    if (ok) {
        WCHAR exe[MAX_PATH], command[MAX_PATH * 2 + 32];
        command[0] = 0;
        append(command, L"cmd.exe /D /S /C \"\"");
        append(command, path);
        append(command, L"\"\"");
        UINT n = GetSystemDirectoryW(exe, MAX_PATH);
        ok = n && n < MAX_PATH - 8;
        if (ok) {
            append(exe, L"\\cmd.exe");
            STARTUPINFOW si = {.cb = sizeof(si)};
            PROCESS_INFORMATION pi;
            ok = CreateProcessW(exe, command, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
            if (ok) {
                if (WaitForSingleObject(pi.hProcess, 15000) == WAIT_OBJECT_0) {
                    ok = GetExitCodeProcess(pi.hProcess, code);
                } else {
                    TerminateProcess(pi.hProcess, 1);
                    WaitForSingleObject(pi.hProcess, 5000);
                    ok = FALSE;
                }
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
        }
    }
    DeleteFileW(path);
    return ok;
}

static BOOL matches(const WCHAR *path, const char *expected, DWORD size)
{
    char bytes[80];
    DWORD got;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return FALSE;
    BOOL ok = ReadFile(f, bytes, sizeof(bytes), &got, NULL) && got == size;
    CloseHandle(f);
    for (DWORD i = 0; ok && i < size; i++)
        ok = bytes[i] == expected[i];
    return ok;
}

void mainCRTStartup(void)
{
    WCHAR temp[MAX_PATH], dir[MAX_PATH], batch[MAX_PATH], bat[MAX_PATH], text[MAX_PATH], page[MAX_PATH];
    batch[0] = bat[0] = text[0] = page[0] = 0;
    DWORD n = GetTempPathW(MAX_PATH, temp);
    if (!n || n >= MAX_PATH - 32 || !GetTempFileNameW(temp, L"mcb", 0, dir) ||
        !DeleteFileW(dir) || !CreateDirectoryW(dir, NULL)) {
        check(FALSE, "create private fixture directory");
        ExitProcess(1);
    }
    append(batch, dir); append(batch, L"\\probe.cmd");
    append(bat, dir); append(bat, L"\\probe.bat");
    append(text, dir); append(text, L"\\text.txt");
    append(page, dir); append(page, L"\\page.txt");

    DWORD code;
    static const char blank[] = "@echo off\r\n\r\n \t\r\ncall :status\r\n\r\n"
        "if not errorlevel 7 exit /b 91\r\nif errorlevel 8 exit /b 92\r\n"
        "if 1==1 (\r\n\r\n    \t\r\n    exit /b 71\r\n\r\n)\r\nexit /b 93\r\n"
        ":status\r\nexit /b 7\r\n";
    check(run(batch, blank, sizeof(blank) - 1, &code) && code == 71, "CRLF .cmd: blanks in and outside blocks preserve flow and ERRORLEVEL");
    static const char only_blank[] = "\n \t\n\n";
    check(run(bat, only_blank, sizeof(only_blank) - 1, &code) && code == 0, "LF .bat: a blank-only file is a no-op");
    static const char invalid[] = "@echo off\r\nif 1==1\r\nexit /b 0\r\n";
    check(run(batch, invalid, sizeof(invalid) - 1, &code) && code != 0, "a missing IF body is still rejected");

    UINT in = GetConsoleCP(), out_cp = GetConsoleOutputCP();
    static const char utf8[] = "@echo off\r\nchcp 437 >nul || exit /b 80\r\n"
        "chcp 65001 >nul || exit /b 81\r\nchcp 99999999999999999999 >nul 2>nul && exit /b 82\r\n"
        "chcp 437 extra >nul 2>nul && exit /b 83\r\nchcp 0 >nul 2>nul && exit /b 84\r\n"
        "chcp >\"%~dp0page.txt\" || exit /b 85\r\n"
        ">\"%~dp0text.txt\" echo \xe4\xb8\xad\xe6\x96\x87\r\n";
    check(run(batch, utf8, sizeof(utf8) - 1, &code) && code == 0, "CHCP sets both code pages and rejects malformed values");
    check(GetConsoleCP() == 65001 && GetConsoleOutputCP() == 65001, "CHCP changes the shared console code pages");
    if (in) SetConsoleCP(in);
    if (out_cp) SetConsoleOutputCP(out_cp);
    static const char expected_page[] = "Active code page: 65001\r\n";
    static const char expected_text[] = "\xe4\xb8\xad\xe6\x96\x87\r\n";
    check(matches(page, expected_page, sizeof(expected_page) - 1), "CHCP query reports the active page after invalid changes");
    check(matches(text, expected_text, sizeof(expected_text) - 1), "following batch lines decode and redirected output encodes as UTF-8");
    DeleteFileW(page);
    DeleteFileW(text);
    check(RemoveDirectoryW(dir), "remove fixtures");
    out(failures ? "CMD BATCH REGRESSION FAIL\r\n" : "CMD BATCH REGRESSION PASS\r\n");
    ExitProcess(failures != 0);
}
