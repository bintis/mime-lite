#include <mime/win32/shellapi.h>

static unsigned failures;

static void check(BOOL ok, const char *name)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, name, lstrlenA(name), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

void mainCRTStartup(void)
{
    HMODULE shell = LoadLibraryW(L"shell32.dll");
    typeof(SHGetLocalizedName) *localized = shell ? (void *)GetProcAddress(shell, "SHGetLocalizedName") : nullptr;
    check(localized != nullptr, "SHGetLocalizedName export");
    if (!localized)
        ExitProcess(1);

    WCHAR base[MAX_PATH], dir[MAX_PATH], file[MAX_PATH], ini[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, base, MAX_PATH);
    if (!n || n >= MAX_PATH - 32)
        ExitProcess(2);
    while (n && base[n - 1] != L'\\')
        n--;
    base[n] = 0;
    if (!GetTempFileNameW(base, L"loc", 0, dir) || !DeleteFileW(dir) || !CreateDirectoryW(dir, nullptr))
        ExitProcess(2);
    lstrcpyW(file, dir);
    lstrcatW(file, L"\\name.txt");
    lstrcpyW(ini, dir);
    lstrcatW(ini, L"\\desktop.ini");
    HANDLE f = CreateFileW(file, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(f != INVALID_HANDLE_VALUE, "fixture file");
    if (f != INVALID_HANDLE_VALUE)
        CloseHandle(f);

    WCHAR module[64] = L"unchanged";
    int id = 99;
    check(localized(file, module, 64, &id) == HRESULT_FROM_WIN32(ERROR_RESOURCE_NAME_NOT_FOUND) &&
              !lstrcmpW(module, L"unchanged") && id == 99,
          "missing metadata returns an error without altering outputs");
    check(WritePrivateProfileStringW(L"LocalizedFileNames", L"name.txt", L"@%SystemRoot%\\example.dll,-123", ini) &&
              WritePrivateProfileStringW(L".ShellClassInfo", L"LocalizedResourceName", L"@example,folder.dll,-456", ini),
          "write desktop.ini fixture");
    check(localized(file, module, 64, &id) == S_OK &&
              !lstrcmpW(module, L"%SystemRoot%\\example.dll") && id == 123,
          "file resource module and positive ID");
    check(localized(dir, module, 64, &id) == S_OK && !lstrcmpW(module, L"example,folder.dll") && id == 456,
          "folder resource module containing a comma");
    check(localized(file, module, 4, &id) == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) &&
              !lstrcmpW(module, L"example,folder.dll") && id == 456,
          "short buffer leaves outputs alone");
    check(localized(nullptr, module, 64, &id) == E_INVALIDARG && localized(file, module, 64, nullptr) == E_INVALIDARG,
          "reject invalid arguments");
    check(WritePrivateProfileStringW(L"LocalizedFileNames", L"name.txt", L"@example.dll,-2147483648", ini) &&
              localized(file, module, 64, &id) == HRESULT_FROM_WIN32(ERROR_RESOURCE_NAME_NOT_FOUND),
          "reject out-of-range resource ID");
    check(DeleteFileW(ini) && DeleteFileW(file) && RemoveDirectoryW(dir), "fixture cleanup");
    check(!failures, "SHELL LOCALIZED NAME REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
