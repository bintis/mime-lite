/* Normal runner: kernel32, ntdll, ws2_32. No registry, file or drive writes.
 * For the clock fixtures boot a disposable guest with process-local TZ=Africa/Cairo or TZ=Etc/UTC;
 * set MIME_BATCH7B_ZONE=C or U, respectively, in the guest to assert that fixture really loaded.
 * Never change a running machine's zone. Set MIME_BATCH7B_DRIVE in the guest to one prepared D..Y letter.
 * Private state fixture: add -DBATCH7B_SOCKET_STATE -I include -emit-llvm to the usual compile flags;
 * opt -passes=internalize,globaldce -internalize-public-api-list=mainCRTStartup state.bc -o state.obj
 * keeps just the test entry and its dependencies. Link that object with kernel32 only.
 * FX stores connreset privately and does not yet use it to translate AFD receive errors.
 */
#ifdef BATCH7B_SOCKET_STATE
#include "../../guest/ws2_32/socket.c"
#else
#include <mime/win32/winsock2.h>
#include <mime/win32/winbase.h>
#include <mime/ntapi.h>
#endif

static void print(const char *text)
{
    DWORD n = 0, wrote;
    while (text[n])
        n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, n, &wrote, nullptr);
}

static void require(BOOL ok, const char *label)
{
    if (!ok) {
        print("FAIL batch7b: ");
        print(label);
        print("\r\n");
        ExitProcess(1);
    }
}

#ifdef BATCH7B_SOCKET_STATE
void mainCRTStartup(void)
{
    WS_SOCKET udp = {.type = SOCK_DGRAM, .connreset = TRUE};
    BYTE off[4] = {0, 0xff, 0xff, 0xff}, on = 0x80;
    require(!udp_reset_ioctl(&udp, SIO_UDP_CONNRESET, off, sizeof(off)) && !udp.connreset,
            "CONNRESET ignores trailing nonzero bytes");
    require(!udp_reset_ioctl(&udp, SIO_UDP_NETRESET, &on, 1) && !udp.connreset, "NETRESET cannot enable resets");
    require(!udp_reset_ioctl(&udp, SIO_UDP_CONNRESET, &on, 1) && udp.connreset, "one nonzero byte enables resets");
    require(!udp_reset_ioctl(&udp, SIO_UDP_NETRESET, off, sizeof(off)) && udp.connreset, "NETRESET cannot disable resets");
    require(udp_reset_ioctl(&udp, SIO_UDP_CONNRESET, off, 0) == WSAEFAULT && udp.connreset, "bad size preserves state");
    udp.type = SOCK_STREAM;
    require(udp_reset_ioctl(&udp, SIO_UDP_CONNRESET, off, 1) == WSAEINVAL && udp.connreset, "bad type preserves state");
    print("BATCH7B PRIVATE SOCKET STATE REGRESSION PASS\r\n");
    ExitProcess(0);
}
#else

/* The PE has no CRT. */
#undef memset
void *memset(void *dest, int value, SIZE_T size)
{
    volatile BYTE *p = dest;
    for (SIZE_T i = 0; i < size; i++)
        p[i] = (BYTE)value;
    return dest;
}

static BOOL filled(const BYTE *p, ULONG n, BYTE value)
{
    for (ULONG i = 0; i < n; i++)
        if (p[i] != value)
            return FALSE;
    return TRUE;
}

static void socket_ioctl(SOCKET s, DWORD code, BYTE *input, DWORD size, int error)
{
    DWORD returned = 0xcccccccc;
    int ret = WSAIoctl(s, code, input, size, nullptr, 0, &returned, nullptr, nullptr);
    require(error ? ret == SOCKET_ERROR && WSAGetLastError() == error : ret == 0, "reset IOCTL result / WSA error");
    require(returned == 0, "reset IOCTL returns no data");
}

static void sockets_test(void)
{
    WSADATA data;
    require(!WSAStartup(MAKEWORD(2, 2), &data), "WSAStartup");
    SOCKET udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP), tcp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    require(udp != INVALID_SOCKET && tcp != INVALID_SOCKET, "create sockets");
    DWORD codes[] = {SIO_UDP_CONNRESET, SIO_UDP_NETRESET};
    BYTE on = 0x80, off[4] = {0, 0xaa, 0xbb, 0xcc};
    for (ULONG i = 0; i < 2; i++) {
        print(i ? "UDP NETRESET\r\n" : "UDP CONNRESET\r\n");
        socket_ioctl(udp, codes[i], &on, 0, WSAEFAULT);
        socket_ioctl(udp, codes[i], nullptr, 1, WSAEFAULT);
        socket_ioctl(udp, codes[i], &on, 1, 0);
        socket_ioctl(udp, codes[i], off, sizeof(off), 0);
        socket_ioctl(tcp, codes[i], &on, 0, WSAEFAULT);
        socket_ioctl(tcp, codes[i], nullptr, 4, WSAEFAULT);
        socket_ioctl(tcp, codes[i], &on, 1, WSAEINVAL);
        socket_ioctl(tcp, codes[i], off, sizeof(off), WSAEINVAL);
    }
    closesocket(tcp);
    closesocket(udp);
    WSACleanup();
}

/* Read the PE ABI by byte offset, not through the kernel's output structs. */
static ULONGLONG word_at(const BYTE *p, unsigned size)
{
    ULONGLONG n = 0;
    while (size)
        n = (n << 8) | p[--size];
    return n;
}

static void check_rule(const BYTE *p, const SYSTEMTIME *s)
{
    WORD fields[] = {s->wYear, s->wMonth, s->wDay, s->wHour, s->wMinute, s->wSecond, s->wMilliseconds, s->wDayOfWeek};
    for (ULONG i = 0; i < 8; i++)
        require(word_at(p + 2 * i, 2) == fields[i], "NT rule is TIME_FIELDS, not SYSTEMTIME");
}

static void check_string(const BYTE *p, const WCHAR *w, unsigned limit)
{
    for (unsigned i = 0; i < limit; i++) {
        require(word_at(p + 2 * i, 2) == w[i], "time zone name");
        if (!w[i])
            return;
    }
}

static void nt_zone(BOOL dynamic, const TIME_ZONE_INFORMATION *tz, const DYNAMIC_TIME_ZONE_INFORMATION *dtz)
{
    ULONG klass = dynamic ? 102 : 44, size = dynamic ? 432 : 172, got = 0xcccccccc;
    alignas(8) BYTE buf[440];
    memset(buf, 0xa5, sizeof(buf));
    print(dynamic ? "NT dynamic zone (102)\r\n" : "NT current zone (44)\r\n");
    NTSTATUS status = NtQuerySystemInformation(klass, buf, size - 1, &got);
    require(status == STATUS_INFO_LENGTH_MISMATCH && got == size && filled(buf, sizeof(buf), 0xa5),
            "short NT time zone query reports size without copying");
    got = 0xcccccccc;
    require(NtQuerySystemInformation(klass, buf, size, &got) == STATUS_SUCCESS && got == size &&
            filled(buf + size, sizeof(buf) - size, 0xa5), "exact NT time zone size / guard");
    require((LONG)word_at(buf, 4) == tz->Bias && (LONG)word_at(buf + 84, 4) == tz->StandardBias &&
            (LONG)word_at(buf + 168, 4) == tz->DaylightBias, "biases at NT offsets");
    check_string(buf + 4, tz->StandardName, 32);
    check_string(buf + 88, tz->DaylightName, 32);
    check_rule(buf + 68, &tz->StandardDate);
    check_rule(buf + 152, &tz->DaylightDate);
    if (dynamic) {
        check_string(buf + 172, dtz->TimeZoneKeyName, 128);
        require(buf[428] == dtz->DynamicDaylightTimeDisabled, "NT dynamic disabled flag");
    }
    memset(buf, 0xa5, sizeof(buf));
    got = 0xcccccccc;
    status = NtQuerySystemInformation(klass, buf, size + 4, &got);
    require(status == (dynamic ? STATUS_SUCCESS : STATUS_INFO_LENGTH_MISMATCH) && got == size &&
            (dynamic ? filled(buf + size, sizeof(buf) - size, 0xa5) : filled(buf, sizeof(buf), 0xa5)),
            "oversized NT query: FX exact-size current zone, capacity-based dynamic zone");
    if (dynamic) {
        check_rule(buf + 68, &tz->StandardDate);
        check_rule(buf + 152, &tz->DaylightDate);
    }
}

static void seasonal(const TIME_ZONE_INFORMATION *tz, WORD month, WORD local_hour)
{
    SYSTEMTIME utc = {.wYear = 2026, .wMonth = month, .wDay = 15, .wHour = 12, .wMinute = 34, .wMilliseconds = 567};
    SYSTEMTIME local, back;
    FILETIME f, from_local, local_file;
    require(SystemTimeToTzSpecificLocalTime(tz, &utc, &local) && local.wYear == utc.wYear && local.wMonth == month &&
            local.wDay == utc.wDay && local.wHour == local_hour && local.wMinute == 34 && local.wMilliseconds == 567,
            "UTC to local uses the expected seasonal offset");
    require(TzSpecificLocalTimeToSystemTime(tz, &local, &back) && back.wYear == utc.wYear && back.wMonth == month &&
            back.wDay == utc.wDay && back.wHour == 12 && back.wMinute == 34 && back.wMilliseconds == 567,
            "local to UTC round trip");
    require(SystemTimeToFileTime(&utc, &f) && FileTimeToLocalFileTime(&f, &local_file) &&
            LocalFileTimeToFileTime(&local_file, &from_local) && from_local.dwLowDateTime == f.dwLowDateTime &&
            from_local.dwHighDateTime == f.dwHighDateTime, "file time round trip");
}

static void time_test(void)
{
    TIME_ZONE_INFORMATION tz;
    DYNAMIC_TIME_ZONE_INFORMATION dtz;
    require(GetTimeZoneInformation(&tz) != TIME_ZONE_ID_INVALID && GetDynamicTimeZoneInformation(&dtz) != TIME_ZONE_ID_INVALID,
            "Win32 registry-backed zone queries");
    WCHAR fixture[2];
    DWORD n = GetEnvironmentVariableW(L"MIME_BATCH7B_ZONE", fixture, 2);
    if (n) {
        require(n == 1 && (fixture[0] == L'C' || fixture[0] == L'U'), "expected Cairo (C) or UTC (U) fixture");
        if (fixture[0] == L'C') {
            check_string((const BYTE *)dtz.TimeZoneKeyName, L"Egypt Standard Time", 128);
            require(tz.Bias == -120 && tz.DaylightBias == -60 && tz.StandardDate.wMonth && tz.DaylightDate.wMonth &&
                    tz.StandardDate.wDayOfWeek == 5 && tz.DaylightDate.wDayOfWeek == 5, "Cairo Friday transitions loaded");
            seasonal(nullptr, 1, 14);
            seasonal(nullptr, 7, 15);
        } else {
            check_string((const BYTE *)dtz.TimeZoneKeyName, L"UTC", 128);
            require(!tz.Bias && !tz.StandardDate.wMonth && !tz.DaylightDate.wMonth, "UTC no-DST fixture loaded");
            seasonal(nullptr, 1, 12);
            seasonal(nullptr, 7, 12);
        }
    } else {
        print("Current zone only; separate Cairo and UTC fixture runs required for coverage\r\n");
    }
    nt_zone(FALSE, &tz, &dtz);
    nt_zone(TRUE, &tz, &dtz);
    TIME_ZONE_INFORMATION explicit = {.Bias = 300, .DaylightBias = -60,
                                     .StandardDate = {.wMonth = 11, .wDay = 1, .wHour = 2},
                                     .DaylightDate = {.wMonth = 3, .wDay = 2, .wHour = 2}};
    seasonal(&explicit, 1, 7);
    seasonal(&explicit, 7, 8);
    explicit.DaylightDate.wMonth = explicit.StandardDate.wMonth = 0;
    seasonal(&explicit, 7, 7);
}

static void disk_ioctl(HANDLE h, ULONG code, void *out, ULONG length, NTSTATUS expected, ULONG bytes)
{
    IO_STATUS_BLOCK io = {.Status = STATUS_PENDING, .Information = ~(ULONG_PTR)0};
    NTSTATUS status = NtDeviceIoControlFile(h, nullptr, nullptr, nullptr, &io, code, nullptr, 0, out, length);
    require(status == expected && io.Status == expected && io.Information == bytes, "volume IOCTL status / byte count");
}

static void volume(WCHAR drive, ULONG expected_disk)
{
    WCHAR path[] = L"\\\\.\\C:";
    path[4] = drive;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    require(h != INVALID_HANDLE_VALUE, "open read-only volume");
    alignas(8) BYTE ext[40];
    ULONG dev[3];
    ULONGLONG capacity;
    disk_ioctl(h, 0x2d1080, dev, sizeof(dev), STATUS_SUCCESS, 12); /* IOCTL_STORAGE_GET_DEVICE_NUMBER */
    disk_ioctl(h, 0x7405c, &capacity, sizeof(capacity), STATUS_SUCCESS, 8); /* IOCTL_DISK_GET_LENGTH_INFO */
    require(dev[1] == expected_disk && capacity > 0, "independent device number / capacity");
    memset(ext, 0xa5, sizeof(ext));
    const ULONG sizes[] = {28, 31, 32};
    for (ULONG i = 0; i < 3; i++) {
        BOOL fits = sizes[i] == 32;
        disk_ioctl(h, 0x560000, ext, sizes[i], fits ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL, 32);
        if (!fits)
            require(filled(ext, sizeof(ext), 0xa5), "no partial extent on short output");
    }
    require(word_at(ext, 4) == 1 && word_at(ext + 8, 4) == dev[1] && word_at(ext + 16, 8) == 34ull * 512 &&
            word_at(ext + 24, 8) == capacity && filled(ext + 32, 8, 0xa5), "extent count / disk / offset / length / guard");
    CloseHandle(h);
}

void mainCRTStartup(void)
{
    sockets_test();
    time_test();
    volume(L'C', 0);
    WCHAR drive[2];
    DWORD n = GetEnvironmentVariableW(L"MIME_BATCH7B_DRIVE", drive, 2);
    if (n) {
        require(n == 1 && drive[0] >= L'D' && drive[0] <= L'Y', "isolated mapped drive must be a D..Y letter");
        volume(drive[0], drive[0] - L'A');
    } else {
        print("GAP mapped volume: supply MIME_BATCH7B_DRIVE on an isolated mapping\r\n");
    }
    print("BATCH7B ABI REGRESSION PASS\r\n");
    ExitProcess(0);
}
#endif
