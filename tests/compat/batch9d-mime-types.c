#include <mime/win32/winbase.h>

typedef BOOL (WINAPI *MIME_EXTENSION)(LPCWSTR, LPWSTR, UINT);
static unsigned failures;

static void check(BOOL ok, const char *what)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(output, what, lstrlenA(what), nullptr, nullptr);
    WriteFile(output, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static BOOL matches(MIME_EXTENSION lookup, LPCWSTR type, LPCWSTR expected)
{
    WCHAR path[32];
    return lookup(type, path, 32) && !lstrcmpW(path, expected);
}

void mainCRTStartup(void)
{
    HMODULE shlwapi = LoadLibraryW(L"shlwapi.dll");
    MIME_EXTENSION lookup = (MIME_EXTENSION)GetProcAddress(shlwapi, MAKEINTRESOURCEA(331));
    check(lookup != nullptr, "MIME lookup ordinal available");
    if (!lookup)
        ExitProcess(1);

    check(matches(lookup, L"Application/JSON", L".json"), "JSON extension is case insensitive");
    check(matches(lookup, L"application/pdf", L".pdf"), "PDF default extension");
    check(matches(lookup, L"video/webm", L".webm"), "WebM default extension");
    WCHAR missing[8] = L"keep";
    check(!lookup(L"application/x-mime-regression-unknown", missing, 8) && !lstrcmpW(missing, L"keep"),
          "unknown type leaves output unchanged");

    static const WCHAR key_name[] = L"Software\\Classes\\MIME\\Database\\Content Type\\application/pdf";
    HKEY key;
    DWORD disposition = 0;
    LONG err = RegCreateKeyExW(HKEY_CURRENT_USER, key_name, 0, nullptr, 0, KEY_READ | KEY_WRITE,
                               nullptr, &key, &disposition);
    check(err == ERROR_SUCCESS, "open disposable user override");
    if (!err) {
        static const WCHAR extension[] = L".mimefixture";
        BYTE prior[256];
        DWORD prior_type = 0, prior_size = sizeof(prior);
        LONG old = RegQueryValueExW(key, L"Extension", nullptr, &prior_type, prior, &prior_size);
        check(old == ERROR_SUCCESS || old == ERROR_FILE_NOT_FOUND, "read previous override");
        if (old == ERROR_SUCCESS || old == ERROR_FILE_NOT_FOUND) {
            check(!RegSetValueExW(key, L"Extension", 0, REG_SZ, (const BYTE *)extension, sizeof(extension)),
                  "set user extension override");
            check(matches(lookup, L"application/pdf", extension), "user extension takes precedence");
            check(!RegDeleteValueW(key, L"Extension"), "remove test override");
            check(matches(lookup, L"application/pdf", L".pdf"), "machine default visible without user value");
            if (old == ERROR_SUCCESS)
                check(!RegSetValueExW(key, L"Extension", 0, prior_type, prior, prior_size), "restore previous extension");
        }
        RegCloseKey(key);
        if (disposition == REG_CREATED_NEW_KEY)
            RegDeleteKeyW(HKEY_CURRENT_USER, key_name);
    }
    ULONG count = failures;
    check(!count, "BATCH9D MIME TYPES REGRESSION PASS");
    ExitProcess(count != 0);
}
