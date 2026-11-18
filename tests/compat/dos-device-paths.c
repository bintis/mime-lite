#include <mime/win32/winbase.h>

static unsigned failures;

static void check(BOOL ok, const char *text)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, text, lstrlenA(text), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

void mainCRTStartup(void)
{
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW(L"C:\\NUL", &fd);
    check(find != INVALID_HANDLE_VALUE && fd.dwFileAttributes != INVALID_FILE_ATTRIBUTES,
          "FindFirstFileW(C:\\NUL) succeeds");
    if (find != INVALID_HANDLE_VALUE) {
        check(!FindNextFileW(find, &fd) && GetLastError() == ERROR_NO_MORE_FILES,
              "FindNextFileW on DOS device reports ERROR_NO_MORE_FILES");
        check(FindClose(find), "FindClose on DOS device succeeds");
    }

    find = FindFirstFileW(L"NUL", &fd);
    check(find != INVALID_HANDLE_VALUE, "FindFirstFileW(NUL) succeeds");
    if (find != INVALID_HANDLE_VALUE)
        FindClose(find);

    find = FindFirstFileW(L"C:\\no_such_dir_mime_test\\NUL", &fd);
    check(find == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PATH_NOT_FOUND,
          "FindFirstFileW fails when parent directory is missing");
    if (find != INVALID_HANDLE_VALUE)
        FindClose(find);

    find = FindFirstFileW(L"\\\\?\\C:\\NUL", &fd);
    check(find == INVALID_HANDLE_VALUE, "verbatim \\\\?\\ prefix does not match DOS device");
    if (find != INVALID_HANDLE_VALUE)
        FindClose(find);

    DWORD attrs = GetFileAttributesW(L"C:\\NUL");
    check(attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY),
          "GetFileAttributesW(C:\\NUL) reports valid non-directory attributes");

    HANDLE nul = CreateFileW(L"C:\\NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_EXISTING, 0, nullptr);
    check(nul != INVALID_HANDLE_VALUE && GetFileType(nul) == FILE_TYPE_CHAR,
          "CreateFileW(C:\\NUL) opens character NUL device");
    if (nul != INVALID_HANDLE_VALUE)
        CloseHandle(nul);

    if (!failures)
        check(TRUE, "REGRESSION PASS dos-device-paths");
    ExitProcess(failures ? 1 : 0);
}
