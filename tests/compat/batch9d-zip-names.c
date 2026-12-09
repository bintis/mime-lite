#include <mime/win32/shlfolder.h>
#include <mime/win32/shobjidl.h>
#include <mime/win32/shlwapi.h>
#include <mime/win32/winbase.h>

static unsigned failures;

static void check(BOOL ok, const char *label)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, label, lstrlenA(label), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static BOOL get_name(IShellFolder *folder, PCUITEMID_CHILD item, SHGDNF flags, WCHAR *name)
{
    STRRET ret = {};
    return folder->lpVtbl->GetDisplayNameOf(folder, item, flags, &ret) == S_OK &&
           StrRetToBufW(&ret, item, name, MAX_PATH) == S_OK;
}

static PITEMID_CHILD entry(IShellFolder *folder, LPCWSTR raw_name, LPCWSTR shown, LPCWSTR full_path)
{
    WCHAR raw[MAX_PATH], name[MAX_PATH];
    lstrcpyW(raw, raw_name);
    PITEMID_CHILD item = nullptr;
    check(folder->lpVtbl->ParseDisplayName(folder, nullptr, nullptr, raw, nullptr, &item, nullptr) == S_OK && item,
          "archive parses actual entry by filename");
    if (!item)
        return nullptr;
    check(get_name(folder, item, SHGDN_NORMAL, name) && !lstrcmpW(name, shown), "normal archive display name");
    check(get_name(folder, item, SHGDN_INFOLDER, name) && !lstrcmpW(name, shown), "in-folder archive display name");
    check(get_name(folder, item, SHGDN_FORPARSING, name) && !lstrcmpiW(name, full_path),
          "absolute parsing name includes archive and subfolder path");
    BOOL parsed = get_name(folder, item, SHGDN_FORPARSING | SHGDN_INFOLDER, name) && !lstrcmpW(name, raw_name);
    check(parsed, "relative parsing name retains the extension");
    if (parsed) {
        PITEMID_CHILD again = nullptr;
        HRESULT hr = folder->lpVtbl->ParseDisplayName(folder, nullptr, nullptr, name, nullptr, &again, nullptr);
        check(hr == S_OK && again && folder->lpVtbl->CompareIDs(folder, 0, item, again) == S_OK,
              "relative parsing name round-trips to the same entry");
        CoTaskMemFree(again);
    }
    return item;
}

void mainCRTStartup(void)
{
    check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED) == S_OK, "initialize COM");
    WCHAR zip[MAX_PATH], path[MAX_PATH];
    GetModuleFileNameW(nullptr, zip, ARRAYSIZE(zip));
    WCHAR *leaf = zip + lstrlenW(zip);
    while (leaf > zip && leaf[-1] != L'\\')
        --leaf;
    lstrcpyW(leaf, L"batch9-zip-names.zip");

    const WCHAR *settings = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    HKEY key = nullptr;
    DWORD hide = 1;
    check(!RegCreateKeyExW(HKEY_CURRENT_USER, settings, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) &&
          !RegSetValueExW(key, L"HideFileExt", 0, REG_DWORD, (const BYTE *)&hide, sizeof(hide)),
          "enable hiding known extensions in isolated profile");

    PIDLIST_ABSOLUTE id = nullptr;
    IShellFolder *desktop = nullptr, *archive = nullptr;
    check(SHParseDisplayName(zip, nullptr, &id, 0, nullptr) == S_OK && id &&
          SHGetDesktopFolder(&desktop) == S_OK && desktop &&
          desktop->lpVtbl->BindToObject(desktop, id, nullptr, &IID_IShellFolder, (void **)&archive) == S_OK && archive,
          "normal shell namespace binds real ZIP to folder");
    if (archive) {
        lstrcpyW(path, zip);
        lstrcatW(path, L"\\Note.txt");
        CoTaskMemFree(entry(archive, L"Note.txt", L"Note", path));
        lstrcpyW(path, zip);
        lstrcatW(path, L"\\Unknown.mime9none");
        CoTaskMemFree(entry(archive, L"Unknown.mime9none", L"Unknown.mime9none", path));
        lstrcpyW(path, zip);
        lstrcatW(path, L"\\Records.txt");
        PITEMID_CHILD child = entry(archive, L"Records.txt", L"Records.txt", path);
        if (child) {
            IShellFolder *subfolder = nullptr;
            check(archive->lpVtbl->BindToObject(archive, child, nullptr, &IID_IShellFolder,
                                                (void **)&subfolder) == S_OK && subfolder,
                  "dotted directory binds as a folder");
            if (subfolder) {
                lstrcatW(path, L"\\Résumé.txt");
                CoTaskMemFree(entry(subfolder, L"Résumé.txt", L"Résumé", path));
                subfolder->lpVtbl->Release(subfolder);
            }
            CoTaskMemFree(child);
        }
        if (key) {
            hide = 0;
            check(!RegSetValueExW(key, L"HideFileExt", 0, REG_DWORD, (const BYTE *)&hide, sizeof(hide)),
                  "show known extensions in isolated profile");
            lstrcpyW(path, zip);
            lstrcatW(path, L"\\Note.txt");
            CoTaskMemFree(entry(archive, L"Note.txt", L"Note.txt", path));
        }
        archive->lpVtbl->Release(archive);
    }
    if (key)
        RegCloseKey(key);
    if (desktop)
        desktop->lpVtbl->Release(desktop);
    CoTaskMemFree(id);
    CoUninitialize();
    check(!failures, "BATCH9D ZIP NAMES REGRESSION PASS");
    ExitProcess(failures != 0);
}
