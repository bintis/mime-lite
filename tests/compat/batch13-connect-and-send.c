#include <mime/win32/winsock2.h>
#include <mime/win32/winbase.h>
#include <mime/ntapi.h>

/*
 * Freestanding x64/x86 loopback-only Batch 13 closure regression:
 * - Non-blocking partial send > AFD_CHUNK (64 KiB) returns partial byte count
 *   instead of WSAEWOULDBLOCK and preserves stream integrity.
 * - Immediate connect failures (TCP port 0, TCP/UDP unspecified addr, ConnectEx)
 *   set ConnectFailed, wake blocked select(exceptfds), report WSAPoll POLLERR|POLLHUP
 *   and native AFD_POLL_CONNECT_FAIL, while preserving SYS-64 UDP 0.0.0.0:0/AF_UNSPEC
 *   disconnect and clearing ConnectFailed on subsequent connect.
 * - TCP connect refused, zero-length blocking recv (data & EOF), and concurrent
 *   socket close / thread exit stress.
 * Links kernel32, ws2_32, ntdll.
 */

#undef memset
void *memset(void *dst, int value, SIZE_T size)
{
    volatile unsigned char *out = dst;
    while (size--)
        *out++ = (unsigned char)value;
    return dst;
}

#undef memcpy
void *memcpy(void *dst, const void *src, SIZE_T size)
{
    volatile unsigned char *d = dst;
    const unsigned char *s = src;
    while (size--)
        *d++ = *s++;
    return dst;
}

static BOOL g_failed = FALSE;

static void print(const char *s)
{
    DWORD n = 0, wrote;
    while (s[n])
        n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &wrote, nullptr);
}

static void check(BOOL ok, const char *label)
{
    print(ok ? "PASS " : "FAIL ");
    print(label);
    print("\r\n");
    if (!ok)
        g_failed = TRUE;
}

typedef struct {
    SOCKET rx;
    SOCKET tx;
} Pair;

static BOOL make_tcp_pair(Pair *p)
{
    p->rx = INVALID_SOCKET;
    p->tx = INVALID_SOCKET;
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    SOCKADDR_IN sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof(sa);
    if (listener == INVALID_SOCKET ||
        bind(listener, (struct sockaddr *)&sa, len) != 0 ||
        listen(listener, 2) != 0 ||
        getsockname(listener, (struct sockaddr *)&sa, &len) != 0) {
        if (listener != INVALID_SOCKET)
            closesocket(listener);
        return FALSE;
    }
    p->tx = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (p->tx == INVALID_SOCKET || connect(p->tx, (struct sockaddr *)&sa, len) != 0) {
        closesocket(listener);
        if (p->tx != INVALID_SOCKET)
            closesocket(p->tx);
        p->tx = INVALID_SOCKET;
        return FALSE;
    }
    p->rx = accept(listener, nullptr, nullptr);
    closesocket(listener);
    if (p->rx == INVALID_SOCKET) {
        closesocket(p->tx);
        p->tx = INVALID_SOCKET;
        return FALSE;
    }
    return TRUE;
}

/* 1. Non-blocking partial send > 64 KiB must return partial count, not WSAEWOULDBLOCK. */
static unsigned char g_send_buf[2 * 1024 * 1024];
static unsigned char g_recv_buf[65536];

static void test_nonblocking_partial_send(void)
{
    Pair p;
    if (!make_tcp_pair(&p)) {
        check(FALSE, "partial send pair setup");
        return;
    }
    int small = 8192;
    setsockopt(p.tx, SOL_SOCKET, SO_SNDBUF, (const char *)&small, sizeof(small));
    setsockopt(p.rx, SOL_SOCKET, SO_RCVBUF, (const char *)&small, sizeof(small));
    u_long nb = 1;
    ioctlsocket(p.tx, FIONBIO, &nb);
    int rcv_tmo = 2000;
    setsockopt(p.rx, SOL_SOCKET, SO_RCVTIMEO, (const char *)&rcv_tmo, sizeof(rcv_tmo));

    for (SIZE_T i = 0; i < sizeof(g_send_buf); i++)
        g_send_buf[i] = (unsigned char)((i * 131 + 17) & 0xFF);

    /* Send 2 MiB on a small-buffer non-blocking socket: must return partial > 0, < 2 MiB. */
    int first = send(p.tx, (const char *)g_send_buf, (int)sizeof(g_send_buf), 0);
    BOOL saw_partial = first > 0 && first < (int)sizeof(g_send_buf);
    SIZE_T total_sent = first > 0 ? (SIZE_T)first : 0;

    /* Next send while full should eventually hit WSAEWOULDBLOCK. */
    BOOL saw_wouldblock = FALSE;
    for (int round = 0; round < 64 && total_sent < sizeof(g_send_buf); round++) {
        int r = send(p.tx, (const char *)(g_send_buf + total_sent),
                     (int)(sizeof(g_send_buf) - total_sent), 0);
        if (r > 0) {
            total_sent += (SIZE_T)r;
        } else if (r == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
            saw_wouldblock = TRUE;
            break;
        } else {
            break;
        }
    }

    /* Drain exactly total_sent bytes from peer and verify byte-for-byte integrity. */
    SIZE_T total_recvd = 0;
    BOOL content_ok = TRUE;
    while (total_recvd < total_sent) {
        SIZE_T want = total_sent - total_recvd;
        if (want > sizeof(g_recv_buf))
            want = sizeof(g_recv_buf);
        int nr = recv(p.rx, (char *)g_recv_buf, (int)want, 0);
        if (nr <= 0) {
            content_ok = FALSE;
            break;
        }
        for (int i = 0; i < nr; i++) {
            if (g_recv_buf[i] != g_send_buf[total_recvd + (SIZE_T)i]) {
                content_ok = FALSE;
                break;
            }
        }
        total_recvd += (SIZE_T)nr;
    }

    closesocket(p.tx);
    closesocket(p.rx);
    check(saw_partial && saw_wouldblock && total_recvd == total_sent && content_ok,
          "non-blocking large send returns partial byte count and preserves stream");
}

typedef struct {
    SOCKET sock;
    HANDLE entered;
    int result;
    BOOL in_except;
    DWORD elapsed;
} SelectExceptWait;

static DWORD WINAPI select_except_proc(LPVOID arg)
{
    SelectExceptWait *w = (SelectExceptWait *)arg;
    fd_set efds;
    FD_ZERO(&efds);
    FD_SET(w->sock, &efds);
    struct timeval tv = {1, 500000};
    DWORD t0 = GetTickCount();
    SetEvent(w->entered);
    w->result = select(0, nullptr, nullptr, &efds, &tv);
    w->elapsed = GetTickCount() - t0;
    w->in_except = w->result > 0 && FD_ISSET(w->sock, &efds);
    return 0;
}

#define IOCTL_AFD_NATIVE_POLL 0x12024
#define AFD_POLL_CONNECT_FAIL 0x100

typedef struct {
    LONGLONG timeout;
    ULONG count, unique;
    ULONG_PTR socket;
    ULONG flags;
    NTSTATUS status;
} NativePollOne;

static const GUID k_connectex_guid = {0x25a207b9, 0xddf3, 0x4660,
                                      {0x8e, 0xe9, 0x76, 0xe5, 0x8c, 0x74, 0x06, 0x3e}};
typedef BOOL (WSAAPI *CONNECTEX_FN)(SOCKET, const struct sockaddr *, int, PVOID, DWORD,
                                    LPDWORD, LPWSAOVERLAPPED);

/* 2. Immediate connect failures wake blocked select(exceptfds), set WSAPoll/native poll, and clear on next connect. */
static void test_immediate_connect_failures(void)
{
    /* (a) TCP connect to 127.0.0.1:0 wakes blocked select(exceptfds) immediately. */
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    SelectExceptWait w;
    memset(&w, 0, sizeof(w));
    w.sock = s;
    w.entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE th = CreateThread(nullptr, 0, select_except_proc, &w, 0, nullptr);
    WaitForSingleObject(w.entered, 1000);
    Sleep(50);

    SOCKADDR_IN port0;
    memset(&port0, 0, sizeof(port0));
    port0.sin_family = AF_INET;
    port0.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    port0.sin_port = 0;
    int rc = connect(s, (struct sockaddr *)&port0, sizeof(port0));
    int err = WSAGetLastError();
    DWORD jw = WaitForSingleObject(th, 1000);
    CloseHandle(th);
    CloseHandle(w.entered);
    check(rc == SOCKET_ERROR && err == WSAEADDRNOTAVAIL && jw == WAIT_OBJECT_0 &&
          w.result == 1 && w.in_except && w.elapsed < 900,
          "TCP connect(127.0.0.1:0) fails WSAEADDRNOTAVAIL and wakes blocked select(exceptfds)");

    /* WSAPoll reports POLLERR|POLLHUP and native AFD poll reports AFD_POLL_CONNECT_FAIL. */
    WSAPOLLFD pfd = {s, POLLWRNORM, 0};
    int pr = WSAPoll(&pfd, 1, 0);
    NativePollOne np = {.timeout = 0, .count = 1, .socket = s, .flags = AFD_POLL_CONNECT_FAIL};
    IO_STATUS_BLOCK iosb = {0};
    ULONG n = 16 + sizeof(ULONG_PTR) + 8;
    NTSTATUS nst = NtDeviceIoControlFile((HANDLE)s, nullptr, nullptr, nullptr, &iosb,
                                         IOCTL_AFD_NATIVE_POLL, &np, n, &np, n);
    check(pr == 1 && (pfd.revents & (POLLERR | POLLHUP)) == (POLLERR | POLLHUP) &&
          nst == STATUS_SUCCESS && np.count == 1 && (np.flags & AFD_POLL_CONNECT_FAIL) &&
          np.status != STATUS_SUCCESS,
          "failed TCP connect reports WSAPoll POLLERR|POLLHUP and native connect-error poll");

    /* Subsequent valid connect clears ConnectFailed. */
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    SOCKADDR_IN lsa;
    memset(&lsa, 0, sizeof(lsa));
    lsa.sin_family = AF_INET;
    lsa.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    int lsz = sizeof(lsa);
    bind(listener, (struct sockaddr *)&lsa, lsz);
    listen(listener, 1);
    getsockname(listener, (struct sockaddr *)&lsa, &lsz);
    int rc2 = connect(s, (struct sockaddr *)&lsa, lsz);
    SOCKET acc = accept(listener, nullptr, nullptr);
    pfd.events = POLLWRNORM;
    pfd.revents = 0;
    int pr2 = WSAPoll(&pfd, 1, 0);
    check(rc2 == 0 && acc != INVALID_SOCKET && pr2 == 1 && pfd.revents == POLLWRNORM,
          "subsequent valid TCP connect clears ConnectFailed state");
    if (acc != INVALID_SOCKET)
        closesocket(acc);
    closesocket(listener);
    closesocket(s);

    /* (b) ConnectEx to 127.0.0.1:0 fails synchronously with WSAEADDRNOTAVAIL and sets ConnectFailed. */
    SOCKET cex = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED);
    SOCKADDR_IN local;
    memset(&local, 0, sizeof(local));
    local.sin_family = AF_INET;
    local.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    bind(cex, (struct sockaddr *)&local, sizeof(local));
    CONNECTEX_FN fn = nullptr;
    DWORD bytes = 0;
    WSAIoctl(cex, SIO_GET_EXTENSION_FUNCTION_POINTER, (LPVOID)&k_connectex_guid,
             sizeof(k_connectex_guid), &fn, sizeof(fn), &bytes, nullptr, nullptr);
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    BOOL cr = fn ? fn(cex, (struct sockaddr *)&port0, sizeof(port0), nullptr, 0, &bytes, &ov) : TRUE;
    int cerr = cr ? 0 : WSAGetLastError();
    WSAPOLLFD cpfd = {cex, POLLWRNORM, 0};
    int cpr = WSAPoll(&cpfd, 1, 0);
    CloseHandle(ov.hEvent);
    closesocket(cex);
    check(!cr && cerr == WSAEADDRNOTAVAIL && cpr == 1 &&
          (cpfd.revents & (POLLERR | POLLHUP)) == (POLLERR | POLLHUP),
          "ConnectEx(127.0.0.1:0) fails WSAEADDRNOTAVAIL and sets ConnectFailed");

    /* (c) UDP connect to 0.0.0.0:12345 fails WSAEADDRNOTAVAIL, wakes select(exceptfds),
     * reports POLLWRNORM|POLLERR|POLLHUP; UDP connect(0.0.0.0:0) still disconnects cleanly! */
    SOCKET u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    memset(&w, 0, sizeof(w));
    w.sock = u;
    w.entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    th = CreateThread(nullptr, 0, select_except_proc, &w, 0, nullptr);
    WaitForSingleObject(w.entered, 1000);
    Sleep(50);

    SOCKADDR_IN any_port;
    memset(&any_port, 0, sizeof(any_port));
    any_port.sin_family = AF_INET;
    any_port.sin_addr.S_un.S_addr = 0;
    any_port.sin_port = htons(12345);
    int urc = connect(u, (struct sockaddr *)&any_port, sizeof(any_port));
    int uerr = WSAGetLastError();
    jw = WaitForSingleObject(th, 1000);
    CloseHandle(th);
    CloseHandle(w.entered);
    WSAPOLLFD upfd = {u, POLLWRNORM, 0};
    int upr = WSAPoll(&upfd, 1, 0);
    check(urc == SOCKET_ERROR && uerr == WSAEADDRNOTAVAIL && jw == WAIT_OBJECT_0 &&
          w.result == 1 && w.in_except && w.elapsed < 900 &&
          upr == 1 && (upfd.revents & (POLLWRNORM | POLLERR | POLLHUP)) == (POLLWRNORM | POLLERR | POLLHUP),
          "UDP connect(0.0.0.0:12345) fails WSAEADDRNOTAVAIL, wakes select(exceptfds), and keeps POLLWRNORM|POLLERR|POLLHUP");

    /* SYS-64 UDP disconnect via 0.0.0.0:0 must still succeed and clear ConnectFailed! */
    SOCKADDR_IN zero_all;
    memset(&zero_all, 0, sizeof(zero_all));
    zero_all.sin_family = AF_INET;
    int drc = connect(u, (struct sockaddr *)&zero_all, sizeof(zero_all));
    upfd.events = POLLWRNORM;
    upfd.revents = 0;
    int dpr = WSAPoll(&upfd, 1, 0);
    closesocket(u);
    check(drc == 0 && dpr == 1 && upfd.revents == POLLWRNORM,
          "UDP connect(0.0.0.0:0) still disconnects cleanly and clears ConnectFailed");
}

/* 3. TCP connect refused sets ConnectFailed and reports in select(exceptfds) / WSAPoll. */
static void test_connect_refused(void)
{
    /* Grab an ephemeral port and close it immediately so nothing listens on it. */
    SOCKET tmp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    SOCKADDR_IN dead;
    memset(&dead, 0, sizeof(dead));
    dead.sin_family = AF_INET;
    dead.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    int dlen = sizeof(dead);
    bind(tmp, (struct sockaddr *)&dead, dlen);
    getsockname(tmp, (struct sockaddr *)&dead, &dlen);
    closesocket(tmp);

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    int rc = connect(s, (struct sockaddr *)&dead, dlen);
    int err = rc == SOCKET_ERROR ? WSAGetLastError() : 0;
    BOOL refused_ok = FALSE;
    if (rc == SOCKET_ERROR && err == WSAEWOULDBLOCK) {
        fd_set efds;
        FD_ZERO(&efds);
        FD_SET(s, &efds);
        struct timeval tv = {2, 0};
        int sr = select(0, nullptr, nullptr, &efds, &tv);
        int so_err = 0, so_len = sizeof(so_err);
        getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&so_err, &so_len);
        refused_ok = sr == 1 && FD_ISSET(s, &efds) && so_err == WSAECONNREFUSED;
    } else if (rc == SOCKET_ERROR && err == WSAECONNREFUSED) {
        fd_set efds;
        FD_ZERO(&efds);
        FD_SET(s, &efds);
        struct timeval tv = {0, 0};
        int sr = select(0, nullptr, nullptr, &efds, &tv);
        refused_ok = sr == 1 && FD_ISSET(s, &efds);
    }
    closesocket(s);
    check(refused_ok, "TCP connect refused reports exceptfds and WSAECONNREFUSED");
}

/* 4. Zero-length blocking recv wakes on incoming data without consuming it, and on EOF. */
typedef struct {
    SOCKET rx;
    HANDLE entered;
    int result;
    int error;
} ZeroRecvWait;

static DWORD WINAPI zero_recv_proc(LPVOID arg)
{
    ZeroRecvWait *z = (ZeroRecvWait *)arg;
    char dummy = 0;
    SetEvent(z->entered);
    z->result = recv(z->rx, &dummy, 0, 0);
    z->error = z->result == SOCKET_ERROR ? WSAGetLastError() : 0;
    return 0;
}

static void test_zero_length_blocking_recv(void)
{
    Pair p;
    if (!make_tcp_pair(&p)) {
        check(FALSE, "zero-length recv pair setup");
        return;
    }
    ZeroRecvWait z = {p.rx, CreateEventW(nullptr, TRUE, FALSE, nullptr), -1, 0};
    HANDLE th = CreateThread(nullptr, 0, zero_recv_proc, &z, 0, nullptr);
    WaitForSingleObject(z.entered, 1000);
    BOOL still_blocked = WaitForSingleObject(th, 50) == WAIT_TIMEOUT;
    send(p.tx, "K", 1, 0);
    DWORD jw = WaitForSingleObject(th, 1000);
    CloseHandle(th);
    CloseHandle(z.entered);
    char ch = 0;
    int nr = recv(p.rx, &ch, 1, 0);
    check(still_blocked && jw == WAIT_OBJECT_0 && z.result == 0 && nr == 1 && ch == 'K',
          "zero-length blocking recv waits for data and leaves byte unread");

    /* Now zero-length recv on FIN/EOF. */
    ZeroRecvWait z2 = {p.rx, CreateEventW(nullptr, TRUE, FALSE, nullptr), -1, 0};
    th = CreateThread(nullptr, 0, zero_recv_proc, &z2, 0, nullptr);
    WaitForSingleObject(z2.entered, 1000);
    still_blocked = WaitForSingleObject(th, 50) == WAIT_TIMEOUT;
    shutdown(p.tx, SD_SEND);
    jw = WaitForSingleObject(th, 1000);
    CloseHandle(th);
    CloseHandle(z2.entered);
    check(still_blocked && jw == WAIT_OBJECT_0 && z2.result == 0,
          "zero-length blocking recv wakes with 0 on peer FIN");
    closesocket(p.tx);
    closesocket(p.rx);
}

/* 5. Concurrent close/exit stress across select, WSAPoll, and blocking recv. */
typedef struct {
    SOCKET s;
    int mode;
    HANDLE entered;
} CloseStress;

static DWORD WINAPI close_stress_proc(LPVOID arg)
{
    CloseStress *cs = (CloseStress *)arg;
    SetEvent(cs->entered);
    if (cs->mode == 0) {
        char b;
        recv(cs->s, &b, 1, 0);
    } else if (cs->mode == 1) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(cs->s, &rfds);
        struct timeval tv = {0, 300000};
        select(0, &rfds, nullptr, nullptr, &tv);
    } else {
        WSAPOLLFD fd = {cs->s, POLLRDNORM, 0};
        WSAPoll(&fd, 1, 300);
    }
    return 0;
}

static void test_concurrent_close_stress(void)
{
    BOOL all_joined = TRUE;
    for (int round = 0; round < 6; round++) {
        Pair p;
        if (!make_tcp_pair(&p)) {
            all_joined = FALSE;
            break;
        }
        CloseStress cs = {p.rx, round % 3, CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        HANDLE th = CreateThread(nullptr, 0, close_stress_proc, &cs, 0, nullptr);
        WaitForSingleObject(cs.entered, 1000);
        Sleep(15);
        closesocket(p.rx);
        closesocket(p.tx);
        if (WaitForSingleObject(th, 2000) != WAIT_OBJECT_0)
            all_joined = FALSE;
        CloseHandle(th);
        CloseHandle(cs.entered);
    }
    check(all_joined, "concurrent socket close during recv/select/WSAPoll exits cleanly");
}

void mainCRTStartup(void)
{
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        print("FAIL WSAStartup\r\n");
        ExitProcess(1);
    }
    test_nonblocking_partial_send();
    test_immediate_connect_failures();
    test_connect_refused();
    test_zero_length_blocking_recv();
    test_concurrent_close_stress();
    WSACleanup();
    if (!g_failed)
        print("REGRESSION PASS\r\n");
    ExitProcess(g_failed ? 1 : 0);
}
