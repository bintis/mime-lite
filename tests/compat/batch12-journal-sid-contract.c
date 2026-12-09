#include <mime/win32/winbase.h>

#ifndef ERROR_CHILD_MUST_BE_VOLATILE
#define ERROR_CHILD_MUST_BE_VOLATILE 1021L
#endif
#ifndef DACL_SECURITY_INFORMATION
#define DACL_SECURITY_INFORMATION 0x00000004u
#endif
#ifndef READ_CONTROL
#define READ_CONTROL 0x00020000u
#endif
#ifndef WRITE_DAC
#define WRITE_DAC 0x00040000u
#endif

WINBASEAPI LSTATUS WINAPI RegGetKeySecurity(HKEY key, DWORD info, PVOID sd, PDWORD length);
WINBASEAPI LSTATUS WINAPI RegSetKeySecurity(HKEY key, DWORD info, PVOID sd);

static unsigned failures;
static const WCHAR key_path[] = L"Software\\MimeBatch12JournalSidContract";
static const WCHAR deleted_subkey_path[] = L"Software\\MimeBatch12JournalSidContract\\DeletedChild";
static const WCHAR volatile_parent_path[] = L"Software\\MimeBatch12JournalVolatileParent";
static const WCHAR value_name[] = L"Persisted";
static const WCHAR deleted_value_name[] = L"TransientValue";

static void check(BOOL ok, const char *label)
{
    DWORD n = 0, written;
    while (label[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), label, n, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &written, 0);
    failures += !ok;
}

static PCWSTR phase_argument(void)
{
    PCWSTR p = GetCommandLineW();
    while (*p && *p != L' ' && *p != L'\t') {
        if (*p++ == L'"')
            while (*p && *p++ != L'"')
                ;
    }
    while (*p == L' ' || *p == L'\t')
        p++;
    return p;
}

static BOOL write_value(DWORD value)
{
    HKEY key = 0;
    DWORD disposition = 0;
    LSTATUS status = RegCreateKeyExW(HKEY_CURRENT_USER, key_path, 0, 0, REG_OPTION_NON_VOLATILE,
                                     KEY_SET_VALUE | KEY_QUERY_VALUE | READ_CONTROL | WRITE_DAC, 0, &key, &disposition);
    if (status != ERROR_SUCCESS)
        return FALSE;
    status = RegSetValueExW(key, value_name, 0, REG_DWORD, (const BYTE *)&value, sizeof(value));
    if (status == ERROR_SUCCESS)
        status = RegFlushKey(key);
    RegCloseKey(key);
    return status == ERROR_SUCCESS;
}

static BOOL exercise_all_journal_ops_under_old_sid(void)
{
    HKEY key = 0;
    DWORD disposition = 0;
    LSTATUS status = RegCreateKeyExW(HKEY_CURRENT_USER, key_path, 0, 0, REG_OPTION_NON_VOLATILE,
                                     KEY_SET_VALUE | KEY_QUERY_VALUE | READ_CONTROL | WRITE_DAC, 0, &key, &disposition);
    if (status != ERROR_SUCCESS)
        return FALSE;

    /* SET_SECURITY record on old SID key */
    BYTE sd[4096];
    DWORD sd_len = sizeof(sd);
    LSTATUS sec_status = RegGetKeySecurity(key, DACL_SECURITY_INFORMATION, sd, &sd_len);
    if (sec_status == ERROR_SUCCESS)
        sec_status = RegSetKeySecurity(key, DACL_SECURITY_INFORMATION, sd);

    /* SET_VALUE + DELETE_VALUE records on old SID key */
    DWORD tmp = 0x55AA1234;
    LSTATUS val_status = RegSetValueExW(key, deleted_value_name, 0, REG_DWORD, (const BYTE *)&tmp, sizeof(tmp));
    if (val_status == ERROR_SUCCESS)
        val_status = RegDeleteValueW(key, deleted_value_name);

    /* CREATE_KEY + DELETE_KEY records on old SID subkey */
    HKEY child = 0;
    LSTATUS child_status = RegCreateKeyExW(HKEY_CURRENT_USER, deleted_subkey_path, 0, 0, REG_OPTION_NON_VOLATILE,
                                           KEY_SET_VALUE, 0, &child, &disposition);
    if (child_status == ERROR_SUCCESS) {
        RegCloseKey(child);
        child_status = RegDeleteKeyW(HKEY_CURRENT_USER, deleted_subkey_path);
    }

    RegFlushKey(key);
    RegCloseKey(key);
    return sec_status == ERROR_SUCCESS && val_status == ERROR_SUCCESS && child_status == ERROR_SUCCESS;
}

static BOOL read_value(DWORD *value)
{
    HKEY key = 0;
    LSTATUS status = RegOpenKeyExW(HKEY_CURRENT_USER, key_path, 0, KEY_QUERY_VALUE, &key);
    if (status != ERROR_SUCCESS)
        return FALSE;
    DWORD type = 0, size = sizeof(*value);
    status = RegQueryValueExW(key, value_name, 0, &type, (BYTE *)value, &size);
    RegCloseKey(key);
    return status == ERROR_SUCCESS && type == REG_DWORD && size == sizeof(*value);
}

static void check_volatile_parent_rule(void)
{
    HKEY vparent = 0, child = 0;
    DWORD disp = 0;
    RegDeleteKeyW(HKEY_CURRENT_USER, volatile_parent_path);
    LSTATUS st = RegCreateKeyExW(HKEY_CURRENT_USER, volatile_parent_path, 0, 0, REG_OPTION_VOLATILE,
                                 KEY_CREATE_SUB_KEY | KEY_QUERY_VALUE, 0, &vparent, &disp);
    check(st == ERROR_SUCCESS && vparent != 0, "create volatile parent key");
    if (st == ERROR_SUCCESS && vparent) {
        LSTATUS nonvol = RegCreateKeyExW(vparent, L"NonVolatileChild", 0, 0, REG_OPTION_NON_VOLATILE,
                                         KEY_QUERY_VALUE, 0, &child, &disp);
        if (nonvol == ERROR_SUCCESS && child)
            RegCloseKey(child);
        check(nonvol == ERROR_CHILD_MUST_BE_VOLATILE,
              "non-volatile child under volatile parent returns ERROR_CHILD_MUST_BE_VOLATILE");
        RegCloseKey(vparent);
        RegDeleteKeyW(HKEY_CURRENT_USER, volatile_parent_path);
    }
}

void mainCRTStartup(void)
{
    PCWSTR phase = phase_argument();
    if (!*phase) {
        /* Default standalone mode for tests/compat/run.py --run */
        check_volatile_parent_rule();
        check(write_value(0xB12000FF), "standalone persist value under current SID");
        DWORD val = 0;
        check(read_value(&val) && val == 0xB12000FF, "standalone readback matches");
        RegDeleteKeyW(HKEY_CURRENT_USER, key_path);
    } else if (!lstrcmpiW(phase, L"write-old")) {
        check(write_value(0xB1200001), "persist value under original SID");
        check(exercise_all_journal_ops_under_old_sid(),
              "emit SET_SECURITY, DELETE_VALUE, and DELETE_KEY records under original SID");
    } else if (!lstrcmpiW(phase, L"check-new-and-write")) {
        HKEY key = 0;
        LSTATUS status = RegOpenKeyExW(HKEY_CURRENT_USER, key_path, 0, KEY_QUERY_VALUE, &key);
        if (status == ERROR_SUCCESS)
            RegCloseKey(key);
        check(status == ERROR_FILE_NOT_FOUND, "old-SID registry path is not visible in replacement SID");
        check_volatile_parent_rule();
        check(write_value(0xB1200002), "persist a new-SID value after stale record replay");
    } else if (!lstrcmpiW(phase, L"verify-new")) {
        DWORD value = 0;
        check(read_value(&value) && value == 0xB1200002, "new-SID journal record replays after stale-SID record");
        HKEY child = 0;
        LSTATUS child_st = RegOpenKeyExW(HKEY_CURRENT_USER, deleted_subkey_path, 0, KEY_QUERY_VALUE, &child);
        if (child_st == ERROR_SUCCESS)
            RegCloseKey(child);
        check(child_st == ERROR_FILE_NOT_FOUND, "stale-SID deleted subkey remains absent");
    } else {
        check(FALSE, "usage: [write-old | check-new-and-write | verify-new]");
    }
    check(!failures, "BATCH12 JOURNAL SID REPLAY CONTRACT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
