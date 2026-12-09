#include <mime/nt.h>
#include <mime/win32/winbase.h>
#include <mime/win32/imm.h>
#include <mime/win32/winsock2.h>

extern DWORD WINAPI GetModuleFileNameExW(HANDLE process, HMODULE module, LPWSTR name, DWORD size);
extern DWORD WINAPI GetModuleBaseNameW(HANDLE process, HMODULE module, LPWSTR name, DWORD size);
extern HANDLE WINAPI WTSOpenServerW(LPWSTR name);
extern void WINAPI WTSCloseServer(HANDLE server);
extern BOOL WINAPI WTSWaitSystemEvent(HANDLE server, DWORD mask, DWORD *flags);

#define WTS_EVENT_NONE 0x00000000u
#define WTS_EVENT_ALL 0x7fffffffu
#define WTS_EVENT_FLUSH 0x80000000u

#undef memset
void *memset(void *dst, int c, SIZE_T n)
{
    volatile unsigned char *p = (volatile unsigned char *)dst;
    while (n--)
        *p++ = (unsigned char)c;
    return dst;
}

static void write_str(const char *s)
{
    DWORD len = 0;
    while (s[len])
        len++;
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, len, &written, nullptr);
}

static int fail(const char *msg)
{
    write_str("FAIL: ");
    write_str(msg);
    write_str("\n");
    return 1;
}

static BOOL wcs_eq_ci(const WCHAR *a, const WCHAR *b)
{
    while (*a && *b) {
        WCHAR ca = *a++, cb = *b++;
        if (ca >= L'A' && ca <= L'Z') ca += L'a' - L'A';
        if (cb >= L'A' && cb <= L'Z') cb += L'a' - L'A';
        if (ca != cb)
            return FALSE;
    }
    return *a == 0 && *b == 0;
}

typedef struct WTS_WAIT_CTX {
    HANDLE server;
    DWORD flags;
    BOOL ok;
    DWORD err;
} WTS_WAIT_CTX;

static DWORD WINAPI wts_wait_thread(LPVOID param)
{
    WTS_WAIT_CTX *ctx = (WTS_WAIT_CTX *)param;
    ctx->flags = 0xdeadbeefu;
    ctx->ok = WTSWaitSystemEvent(ctx->server, WTS_EVENT_ALL, &ctx->flags);
    ctx->err = GetLastError();
    return 0;
}

static int test_limited_module_name(void)
{
    WCHAR self_path[MAX_PATH * 2];
    DWORD self_len = GetModuleFileNameW(nullptr, self_path, MAX_PATH * 2);
    if (!self_len)
        return fail("GetModuleFileNameW(NULL)");

    /* Spawn a child copy of ourselves with --child so we test cross-process PROCESS_QUERY_LIMITED_INFORMATION. */
    WCHAR cmd[MAX_PATH * 2 + 32];
    DWORD i = 0;
    cmd[i++] = L'"';
    for (DWORD j = 0; j < self_len; j++)
        cmd[i++] = self_path[j];
    const WCHAR *arg = L"\" --child";
    while (*arg)
        cmd[i++] = *arg++;
    cmd[i] = 0;

    STARTUPINFOW si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
        return fail("CreateProcessW child");

    HANDLE limited = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pi.dwProcessId);
    if (!limited) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return fail("OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)");
    }

    WCHAR got_path[MAX_PATH * 2] = {};
    DWORD got_len = GetModuleFileNameExW(limited, nullptr, got_path, MAX_PATH * 2);
    WCHAR got_base[MAX_PATH] = {};
    DWORD base_len = GetModuleBaseNameW(limited, nullptr, got_base, MAX_PATH);

    /* Truncation check: buffer of 8 WCHARs should return 7 and NUL-terminate. */
    WCHAR trunc[8] = {};
    DWORD trunc_len = GetModuleFileNameExW(limited, nullptr, trunc, 8);

    CloseHandle(limited);
    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (!got_len || !wcs_eq_ci(got_path, self_path))
        return fail("GetModuleFileNameExW(limited, NULL) mismatch");
    if (trunc_len != 7 || trunc[7] != 0)
        return fail("GetModuleFileNameExW(limited, NULL) truncation");

    const WCHAR *expected_base = self_path;
    for (const WCHAR *p = self_path; *p; p++)
        if (*p == L'\\' || *p == L'/')
            expected_base = p + 1;
    if (!base_len || !wcs_eq_ci(got_base, expected_base))
        return fail("GetModuleBaseNameW(limited, NULL) mismatch");

    return 0;
}

static int test_imm_font_a(void)
{
    HIMC himc = ImmCreateContext();
    if (!himc)
        return fail("ImmCreateContext");
    LOGFONTA setf = {};
    setf.lfHeight = -16;
    setf.lfWeight = 700;
    const char *face = "Consolas";
    for (int i = 0; face[i]; i++)
        setf.lfFaceName[i] = face[i];

    if (!ImmSetCompositionFontA(himc, &setf)) {
        ImmDestroyContext(himc);
        return fail("ImmSetCompositionFontA");
    }
    LOGFONTA getf = {};
    if (!ImmGetCompositionFontA(himc, &getf)) {
        ImmDestroyContext(himc);
        return fail("ImmGetCompositionFontA");
    }
    ImmDestroyContext(himc);
    if (getf.lfHeight != -16 || getf.lfWeight != 700)
        return fail("ImmGetCompositionFontA metrics mismatch");
    for (int i = 0; face[i]; i++)
        if (getf.lfFaceName[i] != face[i])
            return fail("ImmGetCompositionFontA face mismatch");
    return 0;
}

static int test_wts_wait_system_event(void)
{
    DWORD flags = 0x12345678u;
    if (WTSWaitSystemEvent(nullptr, WTS_EVENT_NONE, nullptr) || GetLastError() != ERROR_INVALID_PARAMETER)
        return fail("WTSWaitSystemEvent(NULL flags)");
    if (!WTSWaitSystemEvent(nullptr, WTS_EVENT_NONE, &flags) || flags != 0)
        return fail("WTSWaitSystemEvent(WTS_EVENT_NONE)");
    if (WTSWaitSystemEvent((HANDLE)(ULONG_PTR)0x1234, WTS_EVENT_ALL, &flags) || GetLastError() != ERROR_INVALID_HANDLE)
        return fail("WTSWaitSystemEvent(invalid server)");

    /* Blocking wait on WTS_CURRENT_SERVER_HANDLE woken by WTS_EVENT_FLUSH. */
    WTS_WAIT_CTX ctx = {.server = nullptr};
    HANDLE th = CreateThread(nullptr, 0, wts_wait_thread, &ctx, 0, nullptr);
    if (!th)
        return fail("CreateThread wts flush");
    if (WaitForSingleObject(th, 80) != WAIT_TIMEOUT) {
        CloseHandle(th);
        return fail("WTSWaitSystemEvent did not block");
    }
    DWORD flush_flags = 99;
    if (!WTSWaitSystemEvent(nullptr, WTS_EVENT_FLUSH, &flush_flags) || flush_flags != 0) {
        CloseHandle(th);
        return fail("WTSWaitSystemEvent(WTS_EVENT_FLUSH)");
    }
    if (WaitForSingleObject(th, 3000) != WAIT_OBJECT_0) {
        CloseHandle(th);
        return fail("WTSWaitSystemEvent waiter did not wake on flush");
    }
    CloseHandle(th);
    if (!ctx.ok || ctx.flags != WTS_EVENT_NONE)
        return fail("WTSWaitSystemEvent waiter flush result");

    /* Blocking wait on opened server woken by WTSCloseServer. */
    HANDLE srv = WTSOpenServerW(nullptr);
    if (srv == INVALID_HANDLE_VALUE)
        return fail("WTSOpenServerW");
    WTS_WAIT_CTX ctx2 = {.server = srv};
    HANDLE th2 = CreateThread(nullptr, 0, wts_wait_thread, &ctx2, 0, nullptr);
    if (!th2) {
        WTSCloseServer(srv);
        return fail("CreateThread wts close");
    }
    if (WaitForSingleObject(th2, 80) != WAIT_TIMEOUT) {
        WTSCloseServer(srv);
        CloseHandle(th2);
        return fail("WTSWaitSystemEvent(srv) did not block");
    }
    WTSCloseServer(srv);
    if (WaitForSingleObject(th2, 3000) != WAIT_OBJECT_0) {
        CloseHandle(th2);
        return fail("WTSWaitSystemEvent(srv) waiter did not wake on close");
    }
    CloseHandle(th2);
    if (ctx2.ok || ctx2.err != ERROR_INVALID_HANDLE)
        return fail("WTSWaitSystemEvent(srv) close error");
    return 0;
}

typedef struct AFD_RECV_INFO_TEST {
    LPWSABUF BufferArray;
    ULONG BufferCount;
    ULONG AfdFlags;
    ULONG TdiFlags;
} AFD_RECV_INFO_TEST;

typedef struct AFD_RECV_DATAGRAM_INFO_TEST {
    LPWSABUF BufferArray;
    ULONG BufferCount;
    ULONG AfdFlags;
    ULONG TdiFlags;
    PVOID Address;
    PULONG AddressLength;
} AFD_RECV_DATAGRAM_INFO_TEST;

static int test_native_afd_recv(void)
{
    WSADATA wsa;
    if (WSAStartup(0x0202, &wsa) != 0)
        return fail("WSAStartup");
    SOCKET rx = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_OVERLAPPED);
    SOCKET tx = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_OVERLAPPED);
    if (rx == INVALID_SOCKET || tx == INVALID_SOCKET)
        return fail("WSASocketW");

    SOCKADDR_IN addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = 0x0100007fu; /* 127.0.0.1 */
    addr.sin_port = 0;
    if (bind(rx, (struct sockaddr *)&addr, sizeof(addr)) != 0)
        return fail("bind rx");
    int namelen = sizeof(addr);
    if (getsockname(rx, (struct sockaddr *)&addr, &namelen) != 0)
        return fail("getsockname rx");

    /* 1. Zero-byte overlapped IOCTL_AFD_RECEIVE (0x12017) with TDI_RECEIVE_PEEK (like libuv). */
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    char dummy = 0;
    WSABUF zbuf = {.len = 0, .buf = &dummy};
    AFD_RECV_INFO_TEST ri = {&zbuf, 1, 0x2u, 0x20u | 0x80u};
    IO_STATUS_BLOCK iosb = {};
    NTSTATUS st = NtDeviceIoControlFile((HANDLE)rx, ev, nullptr, nullptr, &iosb, 0x12017u, &ri, sizeof(ri), nullptr, 0);
    if (st != STATUS_PENDING) {
        CloseHandle(ev);
        closesocket(rx);
        closesocket(tx);
        return fail("IOCTL_AFD_RECEIVE 0-byte did not pend");
    }

    const char msg[] = "oaf-ping";
    if (sendto(tx, msg, 8, 0, (struct sockaddr *)&addr, sizeof(addr)) != 8) {
        CloseHandle(ev);
        closesocket(rx);
        closesocket(tx);
        return fail("sendto");
    }
    if (WaitForSingleObject(ev, 3000) != WAIT_OBJECT_0 || !NT_SUCCESS(iosb.Status)) {
        CloseHandle(ev);
        closesocket(rx);
        closesocket(tx);
        return fail("IOCTL_AFD_RECEIVE 0-byte completion");
    }
    ResetEvent(ev);

    /* 2. IOCTL_AFD_RECEIVE_DATAGRAM (0x1201B) to actually read the datagram and sender address. */
    char data[32] = {};
    WSABUF dbuf = {.len = sizeof(data), .buf = data};
    SOCKADDR_IN from = {};
    ULONG fromlen = sizeof(from);
    AFD_RECV_DATAGRAM_INFO_TEST rdi = {&dbuf, 1, 0x2u, 0x20u, &from, &fromlen};
    IO_STATUS_BLOCK iosb2 = {};
    st = NtDeviceIoControlFile((HANDLE)rx, ev, nullptr, nullptr, &iosb2, 0x1201Bu, &rdi, sizeof(rdi), nullptr, 0);
    if (st == STATUS_PENDING) {
        if (WaitForSingleObject(ev, 3000) != WAIT_OBJECT_0)
            st = STATUS_TIMEOUT;
        else
            st = iosb2.Status;
    }
    CloseHandle(ev);
    closesocket(rx);
    closesocket(tx);
    WSACleanup();

    if (!NT_SUCCESS(st) || iosb2.Information != 8 || from.sin_family != AF_INET || from.sin_addr.s_addr != 0x0100007fu)
        return fail("IOCTL_AFD_RECEIVE_DATAGRAM result");
    for (int i = 0; i < 8; i++)
        if (data[i] != msg[i])
            return fail("IOCTL_AFD_RECEIVE_DATAGRAM payload");
    return 0;
}

static DWORD WINAPI cs_worker_thread(LPVOID param)
{
    CRITICAL_SECTION *cs = (CRITICAL_SECTION *)param;
    EnterCriticalSection(cs);
    LeaveCriticalSection(cs);
    return 0;
}

static int test_unbalanced_leave_cs(void)
{
    CRITICAL_SECTION cs;
    InitializeCriticalSection(&cs);

    /* Unbalanced double LeaveCriticalSection must not underflow LockCount below -1
     * or wedge subsequent EnterCriticalSection callers (repro of pantaConnSDKDll.dll). */
    EnterCriticalSection(&cs);
    LeaveCriticalSection(&cs);
    LeaveCriticalSection(&cs);

    if (!TryEnterCriticalSection(&cs)) {
        DeleteCriticalSection(&cs);
        return fail("TryEnterCriticalSection after double leave");
    }
    LeaveCriticalSection(&cs);
    LeaveCriticalSection(&cs);

    HANDLE th = CreateThread(nullptr, 0, cs_worker_thread, &cs, 0, nullptr);
    if (!th) {
        DeleteCriticalSection(&cs);
        return fail("CreateThread cs_worker_thread");
    }
    DWORD w = WaitForSingleObject(th, 3000);
    CloseHandle(th);
    DeleteCriticalSection(&cs);
    if (w != WAIT_OBJECT_0)
        return fail("EnterCriticalSection wedged after double leave");
    return 0;
}

void mainCRTStartup(void)
{
    LPWSTR cmd = GetCommandLineW();
    for (LPWSTR p = cmd; *p; p++) {
        if (p[0] == L'-' && p[1] == L'-' && p[2] == L'c' && p[3] == L'h' && p[4] == L'i' && p[5] == L'l' && p[6] == L'd') {
            Sleep(10000);
            ExitProcess(0);
        }
    }

    int rc = test_limited_module_name();
    if (!rc) rc = test_imm_font_a();
    if (!rc) rc = test_wts_wait_system_event();
    if (!rc) rc = test_native_afd_recv();
    if (!rc) rc = test_unbalanced_leave_cs();
    if (!rc)
        write_str("REGRESSION PASS\n");
    ExitProcess((UINT)rc);
}
