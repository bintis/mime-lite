#include <mime/win32/winbase.h>
#include <mime/win32/shlwapi.h>
#include <mime/win32/shellapi.h>
#include <mime/win32/objbase.h>

static unsigned failures;

static void check(BOOL ok, const char *message)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(output, message, lstrlenA(message), nullptr, nullptr);
    WriteFile(output, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static void perceived(LPCWSTR extension, PERCEIVED expected_type, PERCEIVEDFLAG expected_flags,
                      LPCWSTR expected_name, const char *message)
{
    PERCEIVED type;
    PERCEIVEDFLAG flags;
    LPWSTR name = nullptr;
    HRESULT hr = AssocGetPerceivedType(extension, &type, &flags, &name);
    check(hr == S_OK && type == expected_type && flags == expected_flags && name &&
          !lstrcmpW(name, expected_name), message);
    CoTaskMemFree(name);
}

static BOOL create_key(const WCHAR *name, HKEY *key)
{
    DWORD action;
    LONG err = RegCreateKeyExW(HKEY_CURRENT_USER, name, 0, nullptr, 0, KEY_SET_VALUE, nullptr, key, &action);
    if (err)
        return FALSE;
    if (action == REG_CREATED_NEW_KEY)
        return TRUE;
    RegCloseKey(*key);
    return FALSE;
}

static BOOL set_string(HKEY key, LPCWSTR name, LPCWSTR value)
{
    return !RegSetValueExW(key, name, 0, REG_SZ, (const BYTE *)value, (lstrlenW(value) + 1) * sizeof(WCHAR));
}

static void display_name(LPCWSTR file, LPCWSTR expected, const char *message)
{
    SHFILEINFOW info;
    info.szDisplayName[0] = 0;
    check(SHGetFileInfoW(file, FILE_ATTRIBUTE_NORMAL, &info, sizeof(info),
                        SHGFI_USEFILEATTRIBUTES | SHGFI_DISPLAYNAME) &&
          !lstrcmpW(info.szDisplayName, expected), message);
}

void mainCRTStartup(void)
{
    static const WCHAR jpg[] = L"Software\\Classes\\.JPG";
    static const WCHAR extra[] = L"Software\\Classes\\SystemFileAssociations\\.mimeb9fixture";
    HKEY key;
    DWORD action;
    LONG err = RegCreateKeyExW(HKEY_CURRENT_USER, jpg, 0, nullptr, 0, KEY_QUERY_VALUE | KEY_SET_VALUE,
                               nullptr, &key, &action);
    check(!err, "open a disposable JPG override");
    if (!err) {
        BYTE saved[128];
        DWORD type, size = sizeof(saved);
        LONG old = RegQueryValueExW(key, L"PerceivedType", nullptr, &type, saved, &size);
        check(old == ERROR_FILE_NOT_FOUND || old == ERROR_SUCCESS, "read existing JPG override");
        if (old == ERROR_FILE_NOT_FOUND || old == ERROR_SUCCESS) {
            check(set_string(key, L"PerceivedType", L"audio"), "set conflicting user override");
            perceived(L".JPG", PERCEIVED_TYPE_IMAGE,
                      PERCEIVEDFLAG_HARDCODED | PERCEIVEDFLAG_NATIVESUPPORT | PERCEIVEDFLAG_GDIPLUS,
                      L"image", "built-in image type precedes user override");
            if (old == ERROR_SUCCESS)
                RegSetValueExW(key, L"PerceivedType", 0, type, saved, size);
            else
                RegDeleteValueW(key, L"PerceivedType");
        }
        RegCloseKey(key);
        if (action == REG_CREATED_NEW_KEY)
            RegDeleteKeyW(HKEY_CURRENT_USER, jpg);
    }

    BOOL made = create_key(extra, &key);
    check(made, "create disposable SystemFileAssociations key");
    if (made) {
        check(set_string(key, L"PerceivedType", L"text"), "set fallback perceived type");
        perceived(L".mimeb9fixture", PERCEIVED_TYPE_TEXT,
                  PERCEIVEDFLAG_SOFTCODED | PERCEIVEDFLAG_NATIVESUPPORT, L"text",
                  "SystemFileAssociations fallback recognizes a standard kind");
        check(set_string(key, L"PerceivedType", L"mime-custom"), "set custom perceived type");
        perceived(L".mimeb9fixture", PERCEIVED_TYPE_CUSTOM, PERCEIVEDFLAG_SOFTCODED, L"mime-custom",
                  "custom perceived type preserves its name");
        check(set_string(key, L"AlwaysShowExt", L""), "set AlwaysShowExt");
        display_name(L"sample.mimeb9fixture", L"sample.mimeb9fixture", "AlwaysShowExt keeps the suffix");
        check(set_string(key, L"NeverShowExt", L""), "set NeverShowExt");
        display_name(L"sample.mimeb9fixture", L"sample", "NeverShowExt overrides AlwaysShowExt");
        display_name(L".mimeb9fixture", L".mimeb9fixture", "extension-only name is preserved");
        RegCloseKey(key);
        RegDeleteKeyW(HKEY_CURRENT_USER, extra);
    }
    PERCEIVED type;
    PERCEIVEDFLAG flags;
    check(AssocGetPerceivedType(L".lnk", &type, &flags, nullptr) == E_FAIL,
          "shortcuts have no perceived type");
    display_name(L"sample.url", L"sample", "registered internet shortcut class hides its suffix");
    unsigned count = failures;
    check(!count, "BATCH9D ASSOCIATIONS REGRESSION PASS");
    ExitProcess(count != 0);
}
