#include <mime/win32/winbase.h>

static const WCHAR settings_path[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings";
static const WCHAR policy_cache[] = L"Software\\Policies\\Microsoft\\Windows\\CurrentVersion\\Internet Settings\\Cache";
static const WCHAR proxy[] = L"127.0.0.1:18929";
static unsigned failures;

static void check(BOOL ok, const char *name)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(output, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(output, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static BOOL dword_is(HKEY key, const WCHAR *name, DWORD expected)
{
    DWORD type = 0, value = 0, length = sizeof(value);
    return !RegQueryValueExW(key, name, nullptr, &type, (BYTE *)&value, &length) &&
           length == sizeof(value) && type == REG_DWORD && value == expected;
}

static BOOL set_dword(HKEY key, const WCHAR *name, DWORD value)
{
    return !RegSetValueExW(key, name, 0, REG_DWORD, (const BYTE *)&value, sizeof(value));
}

static void seed_settings(void)
{
    HKEY key;
    BOOL opened = !RegOpenKeyExW(HKEY_CURRENT_USER, settings_path, 0, KEY_READ | KEY_WRITE, &key);
    check(opened, "open settings in the disposable profile");
    if (!opened)
        return;
    check(set_dword(key, L"SecureProtocols", 0x800) && set_dword(key, L"ProxyEnable", 1) &&
              !RegSetValueExW(key, L"ProxyServer", 0, REG_SZ, (const BYTE *)proxy, sizeof(proxy)),
          "persist existing TLS and proxy selections before upgrade");
    RegCloseKey(key);
}

static void verify_settings(void)
{
    HKEY key;
    BOOL opened = !RegOpenKeyExW(HKEY_CURRENT_USER, settings_path, 0, KEY_READ, &key);
    check(opened, "open Internet Settings after upgrade");
    if (opened) {
        check(dword_is(key, L"SecureProtocols", 0x800) && dword_is(key, L"ProxyEnable", 1),
              "persisted user settings take precedence over the ROM defaults");
        check(dword_is(key, L"EnableNegotiate", 1) && dword_is(key, L"CertificateRevocation", 1),
              "new settings are visible when the profile had no override");
        WCHAR configured[RTL_NUMBER_OF(proxy)] = {};
        DWORD bytes = sizeof(configured), type = 0;
        check(!RegQueryValueExW(key, L"ProxyServer", nullptr, &type, (BYTE *)configured, &bytes) &&
                  type == REG_SZ && bytes == sizeof(proxy) && !lstrcmpW(configured, proxy),
              "legacy proxy server remains intact");
        RegCloseKey(key);
    }
    BOOL user_cache = !RegOpenKeyExW(HKEY_CURRENT_USER, policy_cache, 0, KEY_READ, &key);
    check(user_cache, "user Internet policy cache exists");
    if (user_cache)
        RegCloseKey(key);
    BOOL machine_cache = !RegOpenKeyExW(HKEY_LOCAL_MACHINE, policy_cache, 0, KEY_READ, &key);
    check(machine_cache, "machine Internet policy cache exists");
    if (machine_cache)
        RegCloseKey(key);
}

void mainCRTStartup(void)
{
    LPCWSTR args = GetCommandLineW();
    LPCWSTR last = args + lstrlenW(args);
    while (last > args && last[-1] != L' ')
        last--;
    if (!lstrcmpW(last, L"seed"))
        seed_settings();
    else
        verify_settings();
    unsigned count = failures;
    check(!count, "BATCH9C INTERNET DEFAULTS REGRESSION PASS");
    ExitProcess(count ? 1 : 0);
}
