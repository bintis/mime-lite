#include <mime/ntapi.h>
#include <mime/win32/winbase.h>

static unsigned failures;
static void check(BOOL ok, const char *what)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(output, what, lstrlenA(what), nullptr, nullptr);
    WriteFile(output, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static BOOL key_path(HANDLE key, WCHAR out[128])
{
    struct { ULONG bytes; WCHAR text[128]; } name;
    if (!NT_SUCCESS(NtQueryKey(key, 3, &name, sizeof(name), nullptr)) || name.bytes >= sizeof(name.text) ||
        name.bytes % sizeof(WCHAR))
        return FALSE;
    ULONG i = 0;
    for (; i < name.bytes / sizeof(WCHAR); i++)
        out[i] = name.text[i];
    out[i] = 0;
    return TRUE;
}

static void reopen(HKEY root, REGSAM view, LPCWSTR original)
{
    WCHAR path[128];
    HKEY copy = nullptr;
    LONG err = RegOpenKeyExW(root, L"", 0, KEY_READ | view, &copy);
    check(!err && copy && key_path(copy, path) && !lstrcmpiW(path, original),
          "Win32 empty open retains the original physical key");
    if (copy)
        RegCloseKey(copy);

    const UNICODE_STRING blank = {0, 0, nullptr};
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, (PUNICODE_STRING)&blank, OBJ_CASE_INSENSITIVE, root, nullptr);
    HANDLE opened = nullptr;
    NTSTATUS status = NtOpenKey(&opened, KEY_READ | view, &attributes);
    check(NT_SUCCESS(status) && opened && key_path(opened, path) && !lstrcmpiW(path, original),
          "native empty open retains the original physical key");
    if (opened)
        NtClose(opened);
}

void mainCRTStartup(void)
{
    HKEY native = nullptr, wow = nullptr;
    WCHAR path64[128], path32[128];
    LONG err64 = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE", 0, KEY_READ | KEY_WOW64_64KEY, &native);
    LONG err32 = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE", 0, KEY_READ | KEY_WOW64_32KEY, &wow);
    BOOL distinct = !err64 && !err32 && key_path(native, path64) && key_path(wow, path32) &&
                    lstrcmpiW(path64, path32);
    check(distinct, "explicit software views open distinct keys");
    if (distinct) {
        reopen(native, KEY_WOW64_32KEY, path64);
        reopen(wow, KEY_WOW64_64KEY, path32);
        HKEY out = nullptr;
        check(RegOpenKeyExW(native, L"", 0, KEY_READ | KEY_WOW64_64KEY | KEY_WOW64_32KEY, &out) ==
                  ERROR_INVALID_PARAMETER && !out,
              "Win32 still rejects conflicting view flags");
    }
    if (wow)
        RegCloseKey(wow);
    if (native)
        RegCloseKey(native);
    ULONG count = failures;
    check(!count, "BATCH9F REGISTRY VIEW REGRESSION PASS");
    ExitProcess(count != 0);
}
