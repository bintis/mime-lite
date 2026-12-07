#include "tool.h"

/*
 * The 32-bit feature entrypoints live in SysWOW64, but their implementation is the native System32 program.
 * Keep the caller's raw argument tail so quoting and whitespace survive the forwarding hop.
 */
int tool_main(void)
{
    WCHAR self[MAX_PATH], path[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, self, MAX_PATH);
    if (!length || length >= MAX_PATH)
        return GetLastError();

    const WCHAR *name = self + length;
    while (name > self && name[-1] != L'\\')
        name--;

    UINT root = GetSystemWindowsDirectoryW(path, MAX_PATH);
    if (!root)
        return GetLastError();
    if (root >= MAX_PATH)
        return ERROR_FILENAME_EXCED_RANGE;
    int written = _snwprintf(path + root, MAX_PATH - root, L"\\Sysnative\\%ls", name);
    if (written < 0 || (UINT)written >= MAX_PATH - root)
        return ERROR_FILENAME_EXCED_RANGE;

    TU_STR line = {};
    tu_str_format(&line, L"\"%s\"", path);
    if (*tu_tail)
        tu_str_format(&line, L" %s", tu_tail);

    STARTUPINFOW startup = {sizeof(startup)};
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION process;
    if (!CreateProcessW(path, (WCHAR *)tu_str_text(&line), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup,
                        &process)) {
        DWORD error = GetLastError();
        tu_str_free(&line);
        return error;
    }
    tu_str_free(&line);

    CloseHandle(process.hThread);
    if (WaitForSingleObject(process.hProcess, INFINITE) != WAIT_OBJECT_0) {
        DWORD error = GetLastError();
        CloseHandle(process.hProcess);
        return error ? error : ERROR_GEN_FAILURE;
    }
    DWORD code = ERROR_GEN_FAILURE;
    if (!GetExitCodeProcess(process.hProcess, &code))
        code = GetLastError();
    CloseHandle(process.hProcess);
    return (int)code;
}
