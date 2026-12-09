/* Standalone: run with --probe. The only protocol handler this test registers is itself.
 * No project/application files, real protocol registrations, IPC or UI are involved. */
#include <mime/win32/shellapi.h>

#define SCHEME L"mime-compat-argv-probe"
#define BLOCK L"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
static const WCHAR key_path[] = L"Software\\Classes\\" SCHEME;
static const WCHAR short_uri[] = SCHEME L"://local/check?data=%7B%22a%22%3A1%7D&end=short";
static const WCHAR long_uri[] = SCHEME L"://local/check?data=%7B%22text%22%3A%22" BLOCK BLOCK BLOCK BLOCK
                                L"%22%7D&end=long";
static_assert(RTL_NUMBER_OF(long_uri) > 301, "the tail must lie beyond the process log's 300 WCHAR preview");

enum { SHORT_SEEN = 17, LONG_SEEN, DOUBLE_QUOTE, WRONG_ARGC, WRONG_URI };

static BOOL same(PCWSTR a, PCWSTR b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void say(PCSTR message)
{
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), message, lstrlenA(message), &written, nullptr);
}

static DWORD handler(PCWSTR raw, int argc, WCHAR **argv)
{
    /* Distinguish a malformed executable/argument boundary from a damaged URI payload. */
    if (*raw == L'"') {
        for (raw++; *raw && *raw != L'"'; raw++) {}
        if (*raw && raw[1] == L'"') return DOUBLE_QUOTE;
    }
    if (argc != 2) return WRONG_ARGC;
    if (same(argv[1], short_uri)) return SHORT_SEEN;
    if (same(argv[1], long_uri)) return LONG_SEEN;
    return WRONG_URI;
}

static BOOL launch(PCWSTR uri, DWORD expected)
{
    SHELLEXECUTEINFOW info = {.cbSize = sizeof(info), .fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC,
                              .lpVerb = L"open", .lpFile = uri, .nShow = SW_HIDE};
    if (!ShellExecuteExW(&info) || !info.hProcess) {
        say("FAIL: ShellExecuteExW did not return a handler process\r\n");
        return FALSE;
    }
    DWORD code = 0;
    BOOL exited = WaitForSingleObject(info.hProcess, 5000) == WAIT_OBJECT_0 && GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hProcess);
    if (!exited) say("FAIL: no handler exit status within timeout\r\n");
    else if (code == DOUBLE_QUOTE) say("FAIL: adjacent quotes after executable in raw GetCommandLineW\r\n");
    else if (code == WRONG_ARGC) say("FAIL: expected one URI argument\r\n");
    else if (code != expected) say("FAIL: handler did not receive the exact expected URI through its final character\r\n");
    return exited && code == expected;
}

static BOOL probe(void)
{
    WCHAR image[MAX_PATH], command[MAX_PATH + 10];
    DWORD n = GetModuleFileNameW(nullptr, image, RTL_NUMBER_OF(image));
    if (!n || n >= RTL_NUMBER_OF(image)) return FALSE;
    lstrcpyW(command, L"\"");
    lstrcatW(command, image);
    lstrcatW(command, L"\" \"%1\"");

    HKEY key, verb;
    DWORD disposition;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key_path, 0, nullptr, REG_OPTION_VOLATILE, KEY_WRITE, nullptr, &key,
                        &disposition)) return FALSE;
    if (disposition != REG_CREATED_NEW_KEY) {
        RegCloseKey(key);
        say("FAIL: private test protocol already exists; left untouched\r\n");
        return FALSE;
    }
    BOOL ok = !RegSetValueExW(key, L"URL Protocol", 0, REG_SZ, (const BYTE *)L"", sizeof(WCHAR)) &&
              !RegCreateKeyExW(key, L"shell\\open\\command", 0, nullptr, REG_OPTION_VOLATILE, KEY_SET_VALUE, nullptr,
                               &verb, nullptr);
    if (ok) {
        ok = !RegSetValueExW(verb, nullptr, 0, REG_SZ, (const BYTE *)command, (lstrlenW(command) + 1) * sizeof(WCHAR));
        RegCloseKey(verb);
    }
    RegCloseKey(key);
    if (ok) {
        say("short URI\r\n");
        BOOL short_ok = launch(short_uri, SHORT_SEEN);
        say("long URI\r\n");
        ok = launch(long_uri, LONG_SEEN) && short_ok;
    } else say("FAIL: could not register private protocol command\r\n");
    if (RegDeleteTreeW(HKEY_CURRENT_USER, key_path)) {
        say("FAIL: could not remove private protocol\r\n");
        return FALSE;
    }
    return ok;
}

void mainCRTStartup(void)
{
    PCWSTR raw = GetCommandLineW();
    int argc = 0;
    WCHAR **argv = CommandLineToArgvW(raw, &argc);
    if (!argv) ExitProcess(1);
    DWORD code;
    /* Only an explicit parent invocation may register a handler; lost child arguments cannot recurse. */
    if (argc == 2 && same(argv[1], L"--probe")) {
        code = probe() ? 0 : 1;
        say(code ? "REGRESSION FAIL\r\n" : "REGRESSION PASS\r\n");
    } else code = handler(raw, argc, argv);
    LocalFree(argv);
    ExitProcess(code);
}
