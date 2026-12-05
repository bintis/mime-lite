#include <mime/ntrtlsec.h>
#include <mime/win32/winbase.h>

DECLSPEC_IMPORT LSTATUS WINAPI RegGetKeySecurity(HKEY key, SECURITY_INFORMATION info,
                                               PSECURITY_DESCRIPTOR descriptor, LPDWORD size);

static const WCHAR root[] = L"SOFTWARE\\Microsoft\\WindowsRuntime";
static const WCHAR classes[] = L"SOFTWARE\\Microsoft\\WindowsRuntime\\ActivatableClassId";
static const WCHAR servers[] = L"SOFTWARE\\Microsoft\\WindowsRuntime\\Server";
static const WCHAR uri[] = L"SOFTWARE\\Microsoft\\WindowsRuntime\\ActivatableClassId\\Windows.Foundation.Uri";
static const struct {
    BYTE revision, count, authority[6];
    DWORD id[6];
} installer = {1, 6, {0, 0, 0, 0, 0, 5}, {80, 956008885, 3418522649, 1831038044, 1853292631, 2271478464}};
static unsigned failures;

static void check(BOOL ok, const char *name)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(output, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(output, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static void catalog_key(LPCWSTR name, REGSAM view, const char *label)
{
    HKEY key;
    LSTATUS status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, name, 0, KEY_READ | view, &key);
    BOOL valid = !status;
    if (!status) {
        DWORD sd[256], size = sizeof(sd);
        PSID owner = nullptr;
        BOOLEAN defaulted;
        valid = !RegGetKeySecurity(key, OWNER_SECURITY_INFORMATION, sd, &size) &&
                NT_SUCCESS(RtlGetOwnerSecurityDescriptor(sd, &owner, &defaulted)) && owner &&
                RtlEqualSid(owner, (PSID)&installer);
        RegCloseKey(key);
    }
    check(valid, label);
    status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, name, 0, KEY_SET_VALUE | view, &key);
    check(status == ERROR_ACCESS_DENIED, "catalog denies writes by ordinary and administrator accounts");
    if (!status)
        RegCloseKey(key);
}

static void catalog_view(REGSAM view)
{
    catalog_key(root, view, "catalog root is readable and owned by TrustedInstaller");
    catalog_key(classes, view, "class root is readable and owned by TrustedInstaller");
    catalog_key(servers, view, "server root is readable and owned by TrustedInstaller");
    catalog_key(uri, view, "registered Uri inherits TrustedInstaller ownership and read access");
    HKEY key;
    BOOL opened = !RegOpenKeyExW(HKEY_LOCAL_MACHINE, uri, 0, KEY_QUERY_VALUE | view, &key);
    check(opened, "activation can open registered Uri");
    if (opened) {
        WCHAR library[MAX_PATH];
        DWORD bytes = sizeof(library), type = 0;
        check(!RegQueryValueExW(key, L"DllPath", nullptr, &type, (BYTE *)library, &bytes) &&
                  (type == REG_SZ || type == REG_EXPAND_SZ) && bytes > sizeof(WCHAR),
              "activation retains its DllPath in this registry view");
        RegCloseKey(key);
    }
}

void mainCRTStartup(void)
{
    catalog_view(KEY_WOW64_64KEY);
    catalog_view(KEY_WOW64_32KEY);
    unsigned count = failures;
    check(!count, "BATCH9F RUNTIME CATALOG REGRESSION PASS");
    ExitProcess(count ? 1 : 0);
}
