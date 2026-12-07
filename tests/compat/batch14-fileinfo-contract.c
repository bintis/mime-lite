#include <mime/ntapi.h>
#include <mime/win32/winbase.h>
static unsigned failures;
static void check(BOOL ok, const char *s) {
    DWORD w;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), s, lstrlenA(s), &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &w, 0);
    failures += !ok;
}
static BOOL filled(const BYTE *p, ULONG n, BYTE v) {
    for (ULONG i = 0; i < n; i++)
        if (p[i] != v)
            return FALSE;
    return TRUE;
}
static NTSTATUS query(HANDLE h, ULONG klass, void *out, ULONG len, ULONG_PTR *n) {
    IO_STATUS_BLOCK io = {};
    NTSTATUS st = NtQueryInformationFile(h, &io, out, len, (FILE_INFORMATION_CLASS)klass);
    if (n)
        *n = io.Information;
    return st;
}
static void test(HANDLE h, BOOL directory) {
    alignas(8) BYTE out[128];
    ULONG_PTR n = 0;
    const ULONG classes[] = {71, 74, 75, 76, 77};
    const ULONG lens[] = {0, 1, 3, 4, 8, 15, 16, 103, 104, 128};
    for (ULONG i = 0; i < 5; i++)
        for (ULONG j = 0; j < 10; j++) {
            memset(out, 0xa5, sizeof(out));
            NTSTATUS st = query(h, classes[i], out, lens[j], &n);
            ULONG need = classes[i] == 77 ? 104 : 4;
            NTSTATUS expected = classes[i] == 75 ? STATUS_INVALID_PARAMETER
                                : lens[j] < need ? STATUS_INFO_LENGTH_MISMATCH
                                                 : STATUS_SUCCESS;
            check(st == expected, "information class length/status");
            if (st == 0) {
                ULONG count = classes[i] == 74 ? (lens[j] < 16 ? 4 : 16) : need;
                check(n == count && filled(out + count, sizeof(out) - count, 0xa5), "written bytes and guard");
                if (classes[i] != 77)
                    check(filled(out, count, 0), "no unsupported reserve/case/known-folder capability");
            } else
                check(!n && filled(out, sizeof(out), 0xa5), "failure leaves output unchanged");
        }
    FILE_STAT_BASIC_INFORMATION st;
    FILE_STAT_INFORMATION old;
    FILE_ID_INFORMATION id;
    FILE_STANDARD_INFORMATION standard;
    check(query(h, 77, &st, sizeof(st), &n) == 0 && n == 104, "stat basic ABI");
    check(query(h, 68, &old, sizeof(old), 0) == 0 && query(h, 59, &id, sizeof(id), 0) == 0 &&
              query(h, 5, &standard, sizeof(standard), 0) == 0,
          "existing metadata query");
    check(st.FileId.QuadPart == old.FileId.QuadPart && st.EndOfFile.QuadPart == standard.EndOfFile.QuadPart &&
              st.AllocationSize.QuadPart == standard.AllocationSize.QuadPart &&
              st.NumberOfLinks == standard.NumberOfLinks,
          "stat metadata matches existing queries");
    check(st.VolumeSerialNumber.QuadPart == (LONGLONG)id.VolumeSerialNumber && !memcmp(st.FileId128, id.FileId, 16),
          "volume serial and 128-bit file ID agree");
    FILE_FS_DEVICE_INFORMATION device;
    IO_STATUS_BLOCK vio;
    check(NtQueryVolumeInformationFile(h, &vio, &device, sizeof(device), FileFsDeviceInformation) == 0 &&
              st.DeviceType == device.DeviceType && st.DeviceCharacteristics == device.Characteristics,
          "stat device information matches volume query");
    check(st.DeviceType == 7 && !st.Reserved && !!(st.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == directory,
          "device, flags and directory metadata");
    check(query(h, 77, (void *)1, 104, &n) == STATUS_ACCESS_VIOLATION, "bad stat output rejected");
}
void mainCRTStartup(void) {
    WCHAR path[MAX_PATH];
    GetTempPathW(MAX_PATH, path);
    lstrcatW(path, L"mime-batch14-info.tmp");
    HANDLE f = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 7, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
    check(f != INVALID_HANDLE_VALUE, "create recoverable fixture");
    if (f != INVALID_HANDLE_VALUE) {
        BYTE data[4096] = {1, 2, 3};
        DWORD n;
        check(WriteFile(f, data, sizeof(data), &n, 0) && n == sizeof(data), "fixture write");
        test(f, FALSE);
        CloseHandle(f);
        HANDLE limited = NULL;
        WCHAR native[MAX_PATH + 4] = L"\\??\\";
        lstrcatW(native, path);
        UNICODE_STRING name = {(USHORT)(lstrlenW(native) * 2), (USHORT)(lstrlenW(native) * 2), native};
        OBJECT_ATTRIBUTES oa = {sizeof(oa), NULL, &name, OBJ_CASE_INSENSITIVE, NULL, NULL};
        IO_STATUS_BLOCK openio;
        NTSTATUS opened = NtOpenFile(&limited, SYNCHRONIZE, &oa, &openio, 7, FILE_SYNCHRONOUS_IO_NONALERT);
        check(opened == 0, "native open without read-attributes");
        if (opened == 0) {
            BYTE denied[104];
            ULONG_PTR count;
            check(query(limited, 71, denied, 4, &count) == STATUS_ACCESS_DENIED &&
                      query(limited, 74, denied, 4, &count) == STATUS_ACCESS_DENIED,
                  "case/reserve queries enforce FILE_READ_ATTRIBUTES");
            check(query(limited, 77, denied, 104, &count) == 0, "stat basic requires no extra right");
            CloseHandle(limited);
        }
        DeleteFileW(path);
    }
    HANDLE dir = CreateFileW(L"C:\\Windows", FILE_READ_ATTRIBUTES, 7, 0, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, 0);
    check(dir != INVALID_HANDLE_VALUE, "directory attributes handle");
    if (dir != INVALID_HANDLE_VALUE) {
        test(dir, TRUE);
        CloseHandle(dir);
    }
    HANDLE rom = CreateFileW(L"C:\\Windows\\System32\\kernel32.dll", FILE_READ_ATTRIBUTES, 7, 0, OPEN_EXISTING, 0, 0);
    if (rom != INVALID_HANDLE_VALUE) {
        test(rom, FALSE);
        CloseHandle(rom);
    }
    check(!failures, "REGRESSION PASS");
    ExitProcess(!!failures);
}
