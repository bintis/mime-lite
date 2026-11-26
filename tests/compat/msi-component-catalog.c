#include <mime/win32/winbase.h>
#include <mime/win32/msi.h>

static const WCHAR component[] = L"{A281C640-5F27-4C92-A040-79B0B68362E8}";
static const WCHAR product[] = L"{C159A023-A441-4DA8-9A91-40845713A59D}";
static const WCHAR packed_product[] = L"320A951C144A8AD4A919044875315AD9";
static const WCHAR native_catalog[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Installer\\UserData\\S-1-5-18\\Components\\"
    L"046C182A72F529C40A04970B6B38268E";
static const WCHAR legacy_catalog[] =
    L"Software\\Classes\\Installer\\Components\\046C182A72F529C40A04970B6B38268E";
static unsigned failures;

static void check(BOOL ok, const char *label)
{
    if (ok)
        return;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, label, lstrlenA(label), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures++;
}

static BOOL register_component(HKEY root, const WCHAR *catalog, REGSAM view, const WCHAR *filename, DWORD bytes)
{
    HKEY key;
    DWORD disposition;
    if (RegCreateKeyExW(root, catalog, 0, nullptr, 0, KEY_SET_VALUE | view, nullptr, &key, &disposition))
        return FALSE;
    if (disposition != REG_CREATED_NEW_KEY) {
        RegCloseKey(key);
        return FALSE;
    }
    LSTATUS error = RegSetValueExW(key, packed_product, 0, REG_SZ, (const BYTE *)filename, bytes);
    RegCloseKey(key);
    if (error)
        RegDeleteKeyExW(root, catalog, view, 0);
    return !error;
}

void mainCRTStartup(void)
{
    WCHAR filename[MAX_PATH], found[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, filename, ARRAYSIZE(filename));
    BOOL native = length && length < ARRAYSIZE(filename) &&
                  register_component(HKEY_LOCAL_MACHINE, native_catalog, KEY_WOW64_64KEY,
                                     filename, (length + 1) * sizeof(WCHAR));
    check(native, "register isolated component in UserData");
    if (native) {
        check(MsiEnumClientsW(component, 0, found) == ERROR_SUCCESS && !lstrcmpiW(found, product),
              "enumerate client from UserData");
        check(MsiGetProductCodeW(component, found) == ERROR_SUCCESS && !lstrcmpiW(found, product),
              "find owning product in UserData");
        DWORD size = ARRAYSIZE(found);
        check(MsiGetComponentPathW(product, component, found, &size) == INSTALLSTATE_LOCAL &&
              !lstrcmpiW(found, filename) && size == length, "read component path from UserData");

        BOOL legacy = register_component(HKEY_CURRENT_USER, legacy_catalog, 0, filename, (length + 1) * sizeof(WCHAR));
        check(legacy, "register duplicate legacy component");
        if (legacy) {
            check(MsiEnumClientsW(component, 0, found) == ERROR_SUCCESS && !lstrcmpiW(found, product) &&
                  MsiEnumClientsW(component, 1, found) == ERROR_NO_MORE_ITEMS, "duplicate client appears only once");
            check(!RegDeleteKeyExW(HKEY_CURRENT_USER, legacy_catalog, 0, 0), "delete legacy fixture");
        }
        check(!RegDeleteKeyExW(HKEY_LOCAL_MACHINE, native_catalog, KEY_WOW64_64KEY, 0), "delete UserData fixture");
    }
    if (!failures) {
        static const char pass[] = "REGRESSION PASS MSI component catalog\r\n";
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), pass, sizeof(pass) - 1, nullptr, nullptr);
    }
    ExitProcess(failures != 0);
}
