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
              set_dword(key, L"MigrateProxy", 0) &&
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
        check(dword_is(key, L"SecureProtocols", 0x800) && dword_is(key, L"ProxyEnable", 1) &&
                  dword_is(key, L"MigrateProxy", 0),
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

static BOOL string_is(HKEY key, const WCHAR *name, const WCHAR *expected)
{
    WCHAR value[128] = {};
    DWORD type = 0, length = sizeof(value);
    return !RegQueryValueExW(key, name, nullptr, &type, (BYTE *)value, &length) &&
           type == REG_SZ && length == (lstrlenW(expected) + 1) * sizeof(WCHAR) && !lstrcmpW(value, expected);
}

static BOOL read_key(HKEY base, const WCHAR *path, REGSAM view)
{
    HKEY key;
    if (RegOpenKeyExW(base, path, 0, KEY_READ | view, &key))
        return FALSE;
    RegCloseKey(key);
    return TRUE;
}

static void verify_fresh_view(REGSAM view)
{
    static const struct {
        const WCHAR *Name;
        DWORD Value;
    } defaults[] = {
        {L"CertificateRevocation", 1}, {L"DisableCachingOfSSLPages", 0},
        {L"EnableNegotiate", 1}, {L"MigrateProxy", 1}, {L"PrivacyAdvanced", 1},
        {L"ProxyEnable", 0}, {L"SecureProtocols", 0x2800}, {L"WarnonZoneCrossing", 0}
    };
    static const WCHAR *const keys[] = {L"5.0\\Cache", L"Connections", L"Http Filters\\RPA",
                                       L"P3P\\History", L"Passport"};
    HKEY settings;
    BOOL opened = !RegOpenKeyExW(HKEY_CURRENT_USER, settings_path, 0, KEY_READ | view, &settings);
    check(opened, "fresh Internet Settings opens");
    if (!opened)
        return;
    for (UINT32 i = 0; i < ARRAYSIZE(defaults); ++i)
        check(dword_is(settings, defaults[i].Name, defaults[i].Value), "fresh Internet Settings DWORD default");
    check(string_is(settings, L"IE5_UA_Backup_Flag", L"5.0") &&
          string_is(settings, L"User Agent", L"Mozilla/4.0 (compatible; MSIE 8.0; Win32)"),
          "fresh user agent and backup flag are exact REG_SZ values");
    check(RegQueryValueExW(settings, L"ProxyServer", nullptr, nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND,
          "fresh profile has no configured proxy server");
    for (UINT32 i = 0; i < ARRAYSIZE(keys); ++i)
        check(read_key(settings, keys[i], view), "fresh Internet Settings subkey exists");
    HKEY cache;
    opened = !RegOpenKeyExW(settings, L"Cache", 0, KEY_READ | view, &cache);
    check(opened && dword_is(cache, L"Persistent", 1), "fresh Cache Persistent is DWORD 1");
    if (opened)
        RegCloseKey(cache);
    RegCloseKey(settings);
    check(read_key(HKEY_CURRENT_USER, policy_cache, view) &&
          read_key(HKEY_CURRENT_USER, L"Software\\Policies\\Microsoft\\Windows\\CurrentVersion\\Internet Settings\\5.0\\Cache", view),
          "fresh user policy cache keys exist");
    check(read_key(HKEY_LOCAL_MACHINE, policy_cache, view), "fresh machine policy cache key exists");
}

void mainCRTStartup(void)
{
    LPCWSTR args = GetCommandLineW();
    LPCWSTR last = args + lstrlenW(args);
    while (last > args && last[-1] != L' ')
        last--;
    if (!lstrcmpW(last, L"seed"))
        seed_settings();
    else if (!lstrcmpW(last, L"fresh")) {
        verify_fresh_view(KEY_WOW64_32KEY);
        verify_fresh_view(KEY_WOW64_64KEY);
    } else
        verify_settings();
    unsigned count = failures;
    check(!count, "BATCH9C INTERNET DEFAULTS REGRESSION PASS");
    ExitProcess(count ? 1 : 0);
}
