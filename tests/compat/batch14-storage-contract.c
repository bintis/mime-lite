/* Batch14: Windows 11 fixed-width storage ABI, guards, virtual GPT consistency and volume identity. */
#include <mime/ntapi.h>
#include <mime/win32/winbase.h>
WINBASEAPI BOOL WINAPI GetVolumeNameForVolumeMountPointW(LPCWSTR mount_point, LPWSTR volume_name, DWORD length);
static unsigned failures;
static void check(BOOL ok, const char *s) {
    DWORD w;
    const char *p = ok ? "PASS " : "FAIL ";
    WriteFile(GetStdHandle((DWORD)-11), p, 5, &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), s, lstrlenA(s), &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &w, 0);
    failures += !ok;
}
static ULONGLONG u64(const BYTE *p) {
    ULONGLONG x;
    memcpy(&x, p, 8);
    return x;
}
static ULONG u32(const BYTE *p) {
    ULONG x;
    memcpy(&x, p, 4);
    return x;
}
static BOOL filled(const BYTE *p, ULONG n, BYTE v) {
    for (ULONG i = 0; i < n; i++)
        if (p[i] != v)
            return FALSE;
    return TRUE;
}
static NTSTATUS ctl(HANDLE h, ULONG code, const void *in, ULONG ni, void *out, ULONG no, ULONG_PTR *n) {
    IO_STATUS_BLOCK io = {};
    NTSTATUS st = NtDeviceIoControlFile(h, 0, 0, 0, &io, code, (void *)in, ni, out, no);
    if (n)
        *n = io.Information;
    check(st == io.Status, "IOCTL agrees with IOSB");
    return st;
}
static HANDLE open(const WCHAR *path) {
    return CreateFileW(path, GENERIC_READ, 7, 0, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, 0);
}
static ULONG crc(const BYTE *p, ULONG n) {
    ULONG c = ~0u;
    for (ULONG i = 0; i < n; i++) {
        c ^= p[i];
        for (ULONG j = 0; j < 8; j++)
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}
static void volume(WCHAR letter, ULONG disk, BYTE *saved) {
    WCHAR path[] = L"\\\\.\\C:";
    path[4] = letter;
    HANDLE h = open(path);
    check(h != INVALID_HANDLE_VALUE, "open volume");
    if (h == INVALID_HANDLE_VALUE)
        return;
    const ULONG codes[] = {0x70050, 0x70048, 0x70000, 0x700a0, 0x56001c, 0x560038, 0x2d1080, 0x560000, 0x7405c};
    const ULONG sizes[] = {192, 144, 24, 32, 20, 8, 12, 32, 8};
    alignas(8) BYTE out[224], layout[192], partition[144], extent[32], number[12];
    ULONG_PTR n = 0;
    for (ULONG i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
        const ULONG lengths[] = {0, 1, sizes[i] - 1, sizes[i], sizes[i] + 8};
        for (ULONG j = 0; j < 5; j++) {
            memset(out, 0xa5, sizeof(out));
            NTSTATUS st = ctl(h, codes[i], 0, 0, out, lengths[j], &n);
            BOOL fits = lengths[j] >= sizes[i];
            check(st == (fits ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL) && n == sizes[i],
                  "fixed IOCTL size/status/required length");
            check(filled(out + (fits ? sizes[i] : 0), sizeof(out) - (fits ? sizes[i] : 0), 0xa5),
                  "short output untouched and output guard preserved");
        }
    }
    check(ctl(h, 0x70050, 0, 0, layout, sizeof(layout), &n) == 0, "layout query");
    check(ctl(h, 0x70048, 0, 0, partition, sizeof(partition), &n) == 0, "partition query");
    check(u32(layout) == 1 && u32(layout + 4) == 1 && u32(layout + 40) == 128 && !memcmp(layout + 48, partition, 144),
          "GPT layout and partition identical");
    check(!u32(partition + 4) && !partition[28] && !partition[29] && u64(partition + 8) == 34ull * 512 &&
              u64(partition + 16) > 0,
          "GPT padding flags and data bounds");
    check(ctl(h, 0x2d1080, 0, 0, number, sizeof(number), &n) == 0 && u32(number + 4) == disk &&
              u32(number + 8) == u32(partition + 24),
          "device and partition numbers agree");
    check(ctl(h, 0x560000, 0, 0, extent, sizeof(extent), &n) == 0 && u32(extent) == 1 && u32(extent + 8) == disk &&
              u64(extent + 16) == u64(partition + 8) && u64(extent + 24) == u64(partition + 16),
          "extent and GPT bounds agree");
    BYTE mgr[20];
    check(ctl(h, 0x56001c, 0, 0, mgr, 20, &n) == 0 && u32(mgr) == disk && !memcmp(mgr + 4, L"VOLMGR  ", 16),
          "volume manager number ABI");
    ULONGLONG attrs = ~0ull;
    check(ctl(h, 0x560038, 0, 0, &attrs, 8, &n) == 0 && attrs == u64(partition + 64), "GPT attributes agree");
    WCHAR name[80];
    check(GetVolumeNameForVolumeMountPointW(letter == L'C' ? L"C:\\" : L"Z:\\", name, 80),
          "existing volume GUID alias");
    WCHAR expected[80] = L"\\\\?\\Volume{4d696d65-0000-0043-0000-000000000043}\\";
    if (letter == L'Z')
        lstrcpyW(expected, L"\\\\?\\Volume{4d696d65-0000-005a-0000-00000000005a}\\");
    check(!lstrcmpW(name, expected), "existing mount-manager volume GUID is unchanged");
    BYTE capacity[8];
    check(ctl(h, 0x7405c, 0, 0, capacity, 8, &n) == 0 && u64(capacity) == u64(partition + 16),
          "filesystem volume length retained");
    ULONG input[2] = {0, 0};
    memset(out, 0, sizeof(out));
    check(ctl(h, 0x2d1400, input, 8, out, sizeof(out), &n) == 0 && n >= 36 && u32(out + 4) == n,
          "separate property input/output buffers");
    check(ctl(h, 0x2d1400, input, 7, out, sizeof(out), &n) == STATUS_INFO_LENGTH_MISMATCH && n == 0,
          "short property input");
    input[1] = 9;
    check(ctl(h, 0x2d1400, input, 8, out, sizeof(out), &n) == STATUS_INVALID_PARAMETER, "unsupported query type");
    check(ctl(h, 0x70050, 0, 0, (void *)1, 192, &n) == STATUS_ACCESS_VIOLATION, "invalid output is rejected");
    if (saved)
        memcpy(saved, layout, 192);
    CloseHandle(h);
    h = open(path);
    memset(out, 0, sizeof(out));
    check(ctl(h, 0x70050, 0, 0, out, 192, &n) == 0 && !memcmp(out, layout, 192), "layout/GUID stable after reopen");
    CloseHandle(h);
}
static void raw(const BYTE *layout) {
    HANDLE h = open(L"\\\\.\\PhysicalDrive0");
    check(h != INVALID_HANDLE_VALUE, "open virtual raw disk");
    if (h == INVALID_HANDLE_VALUE)
        return;
    alignas(8) BYTE sectors[17408], backup[512], length[8];
    DWORD n = 0;
    ULONG_PTR count;
    check(ReadFile(h, sectors, sizeof(sectors), &n, 0) && n == sizeof(sectors), "read primary GPT sectors");
    BYTE *header = sectors + 512, *part = sectors + 1024;
    ULONG stored = u32(header + 16);
    memset(header + 16, 0, 4);
    check(crc(header, 92) == stored, "primary GPT header CRC");
    memcpy(header + 16, &stored, 4);
    check(!memcmp(header, "EFI PART", 8) && u64(header + 24) == 1 && u64(header + 40) == 34, "primary GPT header ABI");
    check(!memcmp(header + 56, layout + 8, 16) && !memcmp(part + 16, layout + 96, 16),
          "raw and IOCTL disk/partition GUIDs agree");
    check(u64(part + 32) * 512 == u64(layout + 56) && (u64(part + 40) - u64(part + 32) + 1) * 512 == u64(layout + 64),
          "raw and IOCTL partition bounds agree");
    check(crc(part, 16384) == u32(header + 88) && filled(part + 128, 16384 - 128, 0),
          "only backed data partition and entry CRC");
    check(ctl(h, 0x7405c, 0, 0, length, 8, &count) == 0 && u64(header + 32) == u64(length) / 512 - 1,
          "raw disk capacity includes GPT metadata");
    LARGE_INTEGER at = {.QuadPart = (LONGLONG)(u64(length) - 512)};
    check(SetFilePointerEx(h, at, 0, FILE_BEGIN) && ReadFile(h, backup, 512, &n, 0) && n == 512, "backup GPT read");
    stored = u32(backup + 16);
    memset(backup + 16, 0, 4);
    check(crc(backup, 92) == stored && u64(backup + 32) == 1 && u64(backup + 24) == u64(header + 32) &&
              u32(backup + 88) == u32(header + 88),
          "backup header bounds and CRC");
    CloseHandle(h);
}
void mainCRTStartup(void) {
    BYTE c[192], z[192];
    volume(L'C', 0, c);
    volume(L'Z', 1, z);
    check(memcmp(c + 8, z + 8, 16) && memcmp(c + 96, z + 96, 16), "C/Z disk and partition identities distinct");
    raw(c);
    const WCHAR *paths[] = {L"C:\\", L"C:\\Windows\\System32\\kernel32.dll"};
    BYTE out[192];
    ULONG_PTR n;
    for (ULONG i = 0; i < 2; i++) {
        HANDLE h = open(paths[i]);
        check(h != INVALID_HANDLE_VALUE, "open directory/file");
        if (h != INVALID_HANDLE_VALUE) {
            check(ctl(h, 0x70050, 0, 0, out, sizeof(out), &n) == STATUS_INVALID_PARAMETER && n == 0,
                  "directory/file is not volume handle");
            CloseHandle(h);
        }
    }
    check(!failures, "REGRESSION PASS");
    ExitProcess(!!failures);
}
