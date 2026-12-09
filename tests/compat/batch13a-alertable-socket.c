#include <mime/win32/winsock2.h>
#include <mime/win32/winbase.h>

/*
 * Freestanding x64/x86 loopback-only regression; imports kernel32 + ws2_32.
 * Default: all cases. Optional single argument: recv, recv-timeout, select,
 * poll, events, close, wildcard. Partial runs print MODE PASS, not REGRESSION PASS.
 *
 * Microsoft recv/select/WSAPoll remarks permit APC interruption of their
 * alertable waits, but explicitly make a second BLOCKING Winsock call from
 * that APC undefined. We test only synchronous, NONBLOCKING queries there
 * (FIONREAD and SO_RCVBUF); not recursive blocking Winsock support.
 *
 * The remote-any-address rejection is deliberately retained, not an upstream
 * parity test. Microsoft connect and ConnectEx error tables specify
 * WSAEADDRNOTAVAIL for an all-zero remote address:
 * https://learn.microsoft.com/windows/win32/api/winsock2/nf-winsock2-connect
 * https://learn.microsoft.com/windows/win32/api/mswsock/nc-mswsock-lpfn_connectex
 * Both address families use valid bound sockets, a nonzero ephemeral remote
 * port, and (for ConnectEx) a real OVERLAPPED and event.
 *
 * Workers own their callbacks/stack until joined. There is no TerminateThread,
 * infinite join, detached worker, APC pumping after an operation, or CRT.
 * On an unrecoverably stuck worker we fail and exit the PROCESS before freeing
 * anything it can reference. A process watchdog also bounds broken setup/APIs.
 */

#undef memset
void *memset(void *dst, int byte, SIZE_T count)
{
    volatile UCHAR *p = dst;
    for (SIZE_T i = 0; i < count; i++) p[i] = (UCHAR)byte;
    return dst;
}

#undef memcpy
void *memcpy(void *dst, const void *src, SIZE_T count)
{
    volatile UCHAR *d = dst;
    const UCHAR *s = src;
    for (SIZE_T i = 0; i < count; i++) d[i] = s[i];
    return dst;
}

static BOOL failed;
static HANDLE watchdog_stop;

static void print(const char *s)
{
    DWORD n = 0, wrote;
    while (s[n]) n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &wrote, nullptr);
}

static void number(DWORD n)
{
    char buf[11];
    int i = 10;
    buf[i] = 0;
    do { buf[--i] = (char)('0' + n % 10); n /= 10; } while (n);
    print(buf + i);
}

static void check(BOOL ok, const char *name)
{
    print(ok ? "PASS " : "FAIL "); print(name); print("\r\n");
    if (!ok) failed = TRUE;
}

static void fatal(const char *name)
{
    check(FALSE, name);
    /* Do not unwind into cleanup while an I/O or callback can reference it. */
    ExitProcess(1);
}

static DWORD WINAPI watchdog_proc(LPVOID unused)
{
    (void)unused;
    if (WaitForSingleObject(watchdog_stop, 45000) != WAIT_OBJECT_0)
        fatal("45-second process watchdog (no worker resources freed)");
    return 0;
}

static void join(HANDLE worker)
{
    if (WaitForSingleObject(worker, 3500) != WAIT_OBJECT_0)
        fatal("bounded worker join (no worker resources freed)");
    CloseHandle(worker);
}

typedef struct { SOCKET rx, tx; } PAIR;

static void close_pair(PAIR *p)
{
    if (p->rx != INVALID_SOCKET) closesocket(p->rx);
    if (p->tx != INVALID_SOCKET) closesocket(p->tx);
    p->rx = p->tx = INVALID_SOCKET;
}

static BOOL make_pair(PAIR *p)
{
    SOCKET listener = INVALID_SOCKET;
    SOCKADDR_IN a;
    int len = sizeof(a);
    BOOL ok = FALSE;
    p->rx = p->tx = INVALID_SOCKET;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET ||
        bind(listener, (struct sockaddr *)&a, sizeof(a)) != 0 ||
        listen(listener, 1) != 0 ||
        getsockname(listener, (struct sockaddr *)&a, &len) != 0 || !a.sin_port)
        goto out;
    p->tx = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (p->tx == INVALID_SOCKET || connect(p->tx, (struct sockaddr *)&a, len) != 0)
        goto out;
    p->rx = accept(listener, nullptr, nullptr);
    if (p->rx == INVALID_SOCKET) goto out;
    /* Single-byte sends cannot fill these initially empty loopback streams.
     * Still give setup/cleanup receives a finite fallback timeout. */
    int ms = 2200;
    ok = setsockopt(p->rx, SOL_SOCKET, SO_RCVTIMEO, (char *)&ms, sizeof(ms)) == 0 &&
         setsockopt(p->tx, SOL_SOCKET, SO_SNDTIMEO, (char *)&ms, sizeof(ms)) == 0;
 out:
    if (listener != INVALID_SOCKET) closesocket(listener);
    if (!ok) close_pair(p);
    check(ok, "ephemeral loopback TCP pair setup");
    return ok;
}

enum { OP_RECV, OP_SELECT, OP_POLL };
enum { DEADLINE_MS = 500, DEADLINE_MAX_MS = 1100 };

typedef struct {
    SOCKET rx;
    int op;
    BOOL hold, followup;
    HANDLE ready, entered, query_gate, queried, leave, returned, resume;
    volatile LONG calls, query_failures;
    int result, error;
    DWORD elapsed;
    LONG calls_at_return;
    BOOL no_readiness, fresh_receives;
    char byte;
} WAIT_CASE;

static void CALLBACK query_apc(ULONG_PTR arg)
{
    WAIT_CASE *c = (WAIT_CASE *)arg;
    InterlockedIncrement(&c->calls);
    if (!SetEvent(c->entered)) InterlockedIncrement(&c->query_failures);
    if (c->hold && WaitForSingleObject(c->query_gate, 1800) != WAIT_OBJECT_0)
        InterlockedIncrement(&c->query_failures);

    /* Unlike SO_TYPE (which can be cached), these traverse the synchronous
     * socket-query path. Neither query waits for network data or consumes it. */
    u_long available = 0;
    int size = 0, len = sizeof(size);
    if (ioctlsocket(c->rx, FIONREAD, &available) != 0 ||
        getsockopt(c->rx, SOL_SOCKET, SO_RCVBUF, (char *)&size, &len) != 0 ||
        len != sizeof(size) || size <= 0)
        InterlockedIncrement(&c->query_failures);
    if (!SetEvent(c->queried)) InterlockedIncrement(&c->query_failures);
    if (c->hold && WaitForSingleObject(c->leave, 1800) != WAIT_OBJECT_0)
        InterlockedIncrement(&c->query_failures);
}

static DWORD WINAPI wait_proc(LPVOID arg)
{
    WAIT_CASE *c = arg;
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(c->rx, &fds);
    struct timeval tv = {0, DEADLINE_MS * 1000};
    WSAPOLLFD pollfd = {c->rx, POLLRDNORM, 0};
    DWORD begin = GetTickCount();
    SetEvent(c->ready);
    if (c->op == OP_RECV)
        c->result = recv(c->rx, &c->byte, 1, 0);
    else if (c->op == OP_SELECT)
        c->result = select(0, &fds, nullptr, nullptr, &tv);
    else
        c->result = WSAPoll(&pollfd, 1, DEADLINE_MS);
    c->error = c->result == SOCKET_ERROR ? WSAGetLastError() : 0;
    c->elapsed = GetTickCount() - begin;
    /* Do not call SleepEx or any alertable wait here. Delivery AFTER the
     * operation must never make a nonalertable Winsock implementation pass. */
    c->calls_at_return = c->calls;
    c->no_readiness = c->op == OP_SELECT ? fds.fd_count == 0 : pollfd.revents == 0;
    SetEvent(c->returned);
    if (c->followup) {
        c->fresh_receives = WaitForSingleObject(c->resume, 2200) == WAIT_OBJECT_0;
        if (c->fresh_receives) {
            /* Same receiving thread: exercise its cached event immediately
             * after timeout, without an intervening synchronous Winsock API. */
            for (int i = 0; i < 2; i++) {
                char got = 0;
                int nr = recv(c->rx, &got, 1, 0);
                if (nr != 1 || got != 'A' + i) c->fresh_receives = FALSE;
            }
        }
    }
    return 0;
}

static void destroy_case(WAIT_CASE *c)
{
    if (c->ready) CloseHandle(c->ready);
    if (c->entered) CloseHandle(c->entered);
    if (c->query_gate) CloseHandle(c->query_gate);
    if (c->queried) CloseHandle(c->queried);
    if (c->leave) CloseHandle(c->leave);
    if (c->returned) CloseHandle(c->returned);
    if (c->resume) CloseHandle(c->resume);
}

static HANDLE start_case(WAIT_CASE *c, SOCKET rx, int op, BOOL hold, BOOL followup)
{
    memset(c, 0, sizeof(*c));
    c->rx = rx; c->op = op; c->hold = hold; c->followup = followup;
    c->ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    c->entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    c->query_gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    c->queried = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    c->leave = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    c->returned = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    c->resume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE worker = nullptr;
    if (c->ready && c->entered && c->query_gate && c->queried && c->leave && c->returned && c->resume)
        worker = CreateThread(nullptr, 0, wait_proc, c, 0, nullptr);
    if (!worker) {
        check(FALSE, "wait worker/events setup");
        destroy_case(c);
        return nullptr;
    }
    if (WaitForSingleObject(c->ready, 1000) != WAIT_OBJECT_0)
        fatal("worker ready handshake");
    return worker;
}

static BOOL queue_probe(HANDLE worker, WAIT_CASE *c)
{
    BOOL ok = QueueUserAPC(query_apc, worker, (ULONG_PTR)c) != 0;
    check(ok, "queue APC to real worker thread handle");
    return ok;
}

static void details(WAIT_CASE *c)
{
    print("  result=");
    if (c->result < 0) print("-");
    number(c->result < 0 ? (DWORD)-c->result : (DWORD)c->result);
    print(" error="); number(c->error);
    print(" elapsed_ms="); number(c->elapsed);
    print(" apcs_in_call="); number(c->calls_at_return);
    print(" callback_failures="); number(c->query_failures); print("\r\n");
}

static void test_delivery(BOOL held, BOOL data_first)
{
    PAIR p;
    if (!make_pair(&p)) return;
    WAIT_CASE c;
    HANDLE worker = start_case(&c, p.rx, OP_RECV, held, FALSE);
    if (!worker) { close_pair(&p); return; }
    BOOL pending = WaitForSingleObject(worker, 60) == WAIT_TIMEOUT;
    BOOL queued = pending && queue_probe(worker, &c);
    BOOL entered = queued && WaitForSingleObject(c.entered, 700) == WAIT_OBJECT_0;
    BOOL sent = FALSE, queried, stayed_pending = TRUE;
    const char token = data_first ? 'C' : 'N';

    if (held && entered && data_first) {
        /* The sender runs while the APC is gated, not on the receiving thread.
         * Make data available BEFORE the nested query can reset a cached event.
         * The small nonalertable scheduling grace allows AFD to finish the IRP. */
        sent = send(p.tx, &token, 1, 0) == 1;
        Sleep(80);
    }
    SetEvent(c.query_gate);
    queried = entered && WaitForSingleObject(c.queried, 700) == WAIT_OBJECT_0;
    SetEvent(c.leave);
    if (!data_first) {
        /* A nested query completing must not falsely complete the outer recv. */
        stayed_pending = WaitForSingleObject(worker, 100) == WAIT_TIMEOUT;
    }
    if (!sent) sent = send(p.tx, &token, 1, 0) == 1;
    join(worker);
    BOOL ok = pending && entered && queried && stayed_pending && sent &&
              c.result == 1 && c.byte == token && c.calls_at_return == 1 &&
              c.query_failures == 0;
    details(&c);
    check(ok, !held ? "blocking recv delivers APC, resumes, and receives fresh data" :
          data_first ? "completion during APC survives subsequent nested synchronous queries" :
                       "nested synchronous query cannot falsely signal outer recv");
    destroy_case(&c);
    close_pair(&p);
}

static void test_deadline(int op)
{
    PAIR p;
    if (!make_pair(&p)) return;
    int ms = DEADLINE_MS;
    if (op == OP_RECV && setsockopt(p.rx, SOL_SOCKET, SO_RCVTIMEO, (char *)&ms, sizeof(ms)) != 0) {
        check(FALSE, "set SO_RCVTIMEO"); close_pair(&p); return;
    }
    WAIT_CASE c;
    HANDLE worker = start_case(&c, p.rx, op, FALSE, op == OP_RECV);
    if (!worker) { close_pair(&p); return; }
    BOOL queue_ok = TRUE;
    /* A bounded stream continues PAST the original deadline. Restarting a
     * fresh 500-ms timeout per APC takes ~1900 ms, outside our 1100-ms ceiling.
     * Stop when the worker exits: no queued APC may outlive its context. */
    for (int i = 0; i < 20; i++) {
        DWORD w = WaitForSingleObject(c.returned, 70);
        if (w == WAIT_OBJECT_0) break;
        if (w != WAIT_TIMEOUT) fatal("APC stream worker wait");
        if (!QueueUserAPC(query_apc, worker, (ULONG_PTR)&c)) {
            /* Returning/exiting can race the timeout check above; it is not a failed APC wait. */
            if (WaitForSingleObject(c.returned, 0) != WAIT_OBJECT_0 &&
                WaitForSingleObject(worker, 0) != WAIT_OBJECT_0)
                queue_ok = FALSE;
            break;
        }
    }
    BOOL followup_sent = TRUE;
    if (op == OP_RECV) {
        if (WaitForSingleObject(c.returned, 2000) != WAIT_OBJECT_0)
            fatal("recv did not return after bounded APC stream");
        SetEvent(c.resume);
        /* Force another pending receive on the SAME thread before supplying
         * bytes, so an already-signaled stale event cannot hide in a fast path. */
        BOOL still_waiting = WaitForSingleObject(worker, 80) == WAIT_TIMEOUT;
        followup_sent = send(p.tx, "AB", 2, 0) == 2 && still_waiting;
    }
    join(worker);
    BOOL timed_out = op == OP_RECV ? c.result == SOCKET_ERROR && c.error == WSAETIMEDOUT :
                                    c.result == 0 && c.no_readiness;
    details(&c);
    print("  queue_ok="); number(queue_ok); print(" no_readiness="); number(c.no_readiness); print("\r\n");
    check(queue_ok && timed_out && c.calls_at_return >= 3 && c.query_failures == 0 &&
          c.elapsed >= 350 && c.elapsed < DEADLINE_MAX_MS,
          op == OP_RECV ? "recv SO_RCVTIMEO fixed deadline across repeated APCs" :
          op == OP_SELECT ? "select APC delivery with fixed timeout and no false readiness" :
                            "WSAPoll APC delivery with fixed timeout and no false readiness");
    if (op == OP_RECV)
        check(followup_sent && c.fresh_receives,
              "same-thread receives after timeout have fresh bytes, no stale completion");
    destroy_case(&c);
    close_pair(&p);
}

static void test_close_blocking_recv(void)
{
    PAIR p;
    if (!make_pair(&p)) return;
    WAIT_CASE c;
    HANDLE worker = start_case(&c, p.rx, OP_RECV, FALSE, FALSE);
    if (!worker) { close_pair(&p); return; }
    BOOL pending = WaitForSingleObject(worker, 60) == WAIT_TIMEOUT;
    BOOL closed = closesocket(p.rx) == 0;
    if (closed) p.rx = INVALID_SOCKET;
    join(worker);
    details(&c);
    check(pending && closed && c.result == SOCKET_ERROR && c.elapsed < 1500 &&
          (c.error == WSAEINTR || c.error == WSA_OPERATION_ABORTED || c.error == WSAENOTSOCK),
          "cross-thread close unblocks synchronous recv with cancellation error, not timeout");
    destroy_case(&c);
    close_pair(&p);
}

typedef struct {
    SOCKET rx;
    HANDLE ready;
    OVERLAPPED ov;
    char byte;
    BOOL pending, completed;
    DWORD flags, transferred, event_wait;
    int error;
} CANCEL_CASE;

static DWORD WINAPI cancel_recv_proc(LPVOID arg)
{
    CANCEL_CASE *c = arg;
    WSABUF buffer = {1, &c->byte};
    int r = WSARecv(c->rx, &buffer, 1, &c->transferred, &c->flags, &c->ov, nullptr);
    c->error = r == SOCKET_ERROR ? WSAGetLastError() : 0;
    c->pending = r == SOCKET_ERROR && c->error == WSA_IO_PENDING;
    SetEvent(c->ready); /* Unlike a before-recv handshake, this PROVES pending I/O. */
    if (c->pending) {
        c->event_wait = WaitForSingleObject(c->ov.hEvent, 2500);
        if (c->event_wait == WAIT_OBJECT_0) {
            c->completed = WSAGetOverlappedResult(c->rx, &c->ov, &c->transferred, FALSE, &c->flags);
            c->error = c->completed ? 0 : WSAGetLastError();
        }
    }
    return 0;
}

static void test_cancel(BOOL close_it)
{
    PAIR p;
    if (!make_pair(&p)) return;
    CANCEL_CASE c;
    memset(&c, 0, sizeof(c));
    c.rx = p.rx; c.byte = '!';
    c.ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    c.ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE worker = nullptr;
    if (c.ready && c.ov.hEvent) worker = CreateThread(nullptr, 0, cancel_recv_proc, &c, 0, nullptr);
    if (!worker) {
        check(FALSE, "pending receive worker/events setup");
        if (c.ready) CloseHandle(c.ready);
        if (c.ov.hEvent) CloseHandle(c.ov.hEvent);
        close_pair(&p); return;
    }
    if (WaitForSingleObject(c.ready, 1000) != WAIT_OBJECT_0) fatal("pending WSARecv handshake");
    BOOL canceled = FALSE;
    if (c.pending) {
        if (close_it) {
            canceled = closesocket(p.rx) == 0;
            if (canceled) p.rx = INVALID_SOCKET;
        } else {
            canceled = CancelIoEx((HANDLE)p.rx, &c.ov);
        }
    }
    join(worker);
    /* If the event never completed, the IRP can still own the buffers even
     * though the timed worker returned. Do not free them or close its event. */
    if (c.pending && c.event_wait != WAIT_OBJECT_0)
        fatal("receive cancellation did not complete within bounded event wait");
    BOOL abort_error = c.error == WSA_OPERATION_ABORTED || (close_it && c.error == WSAENOTSOCK);
    check(c.pending && canceled && !c.completed && abort_error && c.transferred == 0 && c.byte == '!',
          close_it ? "cross-thread close completes genuinely pending receive with error" :
                     "cross-thread CancelIoEx completes genuinely pending receive with WSA_OPERATION_ABORTED");
    CloseHandle(c.ready); CloseHandle(c.ov.hEvent);
    close_pair(&p);
}

static const GUID connectex_guid = {0x25a207b9, 0xddf3, 0x4660,
                                    {0x8e, 0xe9, 0x76, 0xe5, 0x8c, 0x74, 0x06, 0x3e}};
typedef BOOL (WSAAPI *CONNECTEX_FN)(SOCKET, const struct sockaddr *, int, PVOID, DWORD,
                                  LPDWORD, LPWSAOVERLAPPED);
typedef union { SOCKADDR_IN v4; SOCKADDR_IN6 v6; } ADDRESS;

static void test_wildcard(int family, BOOL extended)
{
    ADDRESS local, remote;
    memset(&local, 0, sizeof(local));
    int len = family == AF_INET ? sizeof(local.v4) : sizeof(local.v6);
    if (family == AF_INET) {
        local.v4.sin_family = AF_INET;
        local.v4.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    } else {
        local.v6.sin6_family = AF_INET6;
        local.v6.sin6_addr.u.Byte[15] = 1;
    }
    SOCKET listener = socket(family, SOCK_STREAM, IPPROTO_TCP);
    SOCKET s = INVALID_SOCKET;
    HANDLE event = nullptr;
    BOOL ok = FALSE, pending = FALSE;
    int error = 0, bound_len = len;
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    if (listener == INVALID_SOCKET || bind(listener, (struct sockaddr *)&local, len) != 0 ||
        listen(listener, 1) != 0 || getsockname(listener, (struct sockaddr *)&local, &bound_len) != 0)
        goto out;
    remote = local;
    if (family == AF_INET) {
        if (!remote.v4.sin_port) goto out;
        remote.v4.sin_addr.S_un.S_addr = 0;
        local.v4.sin_port = 0;
    } else {
        if (!remote.v6.sin6_port) goto out;
        memset(&remote.v6.sin6_addr, 0, sizeof(remote.v6.sin6_addr));
        local.v6.sin6_port = 0;
    }
    s = WSASocketW(family, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED);
    if (s == INVALID_SOCKET || bind(s, (struct sockaddr *)&local, len) != 0) goto out;
    if (extended) {
        CONNECTEX_FN fn = nullptr;
        DWORD bytes = 0;
        if (WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, (LPVOID)&connectex_guid,
                     sizeof(connectex_guid), &fn, sizeof(fn), &bytes, nullptr, nullptr) != 0 || !fn)
            goto out;
        event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!event) goto out;
        ov.hEvent = event;
        BOOL r = fn(s, (struct sockaddr *)&remote, len, nullptr, 0, &bytes, &ov);
        error = r ? 0 : WSAGetLastError();
        pending = !r && error == WSA_IO_PENDING;
        ok = !r && error == WSAEADDRNOTAVAIL;
    } else {
        /* Bound nonblocking TCP connect: a removed guard cannot hang on us. */
        u_long nb = 1;
        if (ioctlsocket(s, FIONBIO, &nb) != 0) goto out;
        int r = connect(s, (struct sockaddr *)&remote, len);
        error = r == SOCKET_ERROR ? WSAGetLastError() : 0;
        ok = r == SOCKET_ERROR && error == WSAEADDRNOTAVAIL;
    }
 out:
    if (s != INVALID_SOCKET) {
        if (closesocket(s) != 0) fatal("wildcard socket cleanup");
        if (pending && WaitForSingleObject(event, 2000) != WAIT_OBJECT_0)
            fatal("unexpected ConnectEx pending operation did not cancel on close");
    }
    if (event) CloseHandle(event);
    if (listener != INVALID_SOCKET) closesocket(listener);
    print("  wildcard_error="); number(error); print("\r\n");
    check(ok, family == AF_INET ?
          (extended ? "IPv4 bound ConnectEx remote any-address => WSAEADDRNOTAVAIL" :
                      "IPv4 bound TCP connect remote any-address => WSAEADDRNOTAVAIL") :
          (extended ? "IPv6 bound ConnectEx remote any-address => WSAEADDRNOTAVAIL" :
                      "IPv6 bound TCP connect remote any-address => WSAEADDRNOTAVAIL"));
}

static BOOL equal(const char *s, const char *word)
{
    while (*s && *s == *word) { s++; word++; }
    return !*s && !*word;
}

static int mode(void)
{
    const char *p = GetCommandLineA();
    BOOL quoted = FALSE;
    /* Skip only argv[0], allowing its ordinary quoted Windows path. */
    while (*p) {
        if (*p == '"') quoted = !quoted;
        else if (!quoted && (*p == ' ' || *p == '\t')) break;
        p++;
    }
    while (*p == ' ' || *p == '\t') p++;
    if (!*p || equal(p, "all")) return 0;
    if (equal(p, "recv")) return 1;
    if (equal(p, "recv-timeout")) return 2;
    if (equal(p, "select")) return 3;
    if (equal(p, "poll")) return 4;
    if (equal(p, "events")) return 5;
    if (equal(p, "close")) return 6;
    if (equal(p, "wildcard")) return 7;
    return -1;
}

void mainCRTStartup(void)
{
    int selected = mode();
    if (selected < 0) {
        print("FAIL usage: batch13a-alertable-socket [all|recv|recv-timeout|select|poll|events|close|wildcard]\r\n");
        ExitProcess(2);
    }
    watchdog_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!watchdog_stop) fatal("watchdog event setup");
    HANDLE watchdog = CreateThread(nullptr, 0, watchdog_proc, nullptr, 0, nullptr);
    if (!watchdog) fatal("watchdog thread setup");
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) fatal("WSAStartup");
    if (!selected || selected == 1) test_delivery(FALSE, FALSE);
    if (!selected || selected == 2) test_deadline(OP_RECV);
    if (!selected || selected == 3) test_deadline(OP_SELECT);
    if (!selected || selected == 4) test_deadline(OP_POLL);
    if (!selected || selected == 5) {
        test_delivery(TRUE, TRUE);
        test_delivery(TRUE, FALSE);
    }
    if (!selected || selected == 6) {
        test_close_blocking_recv(); test_cancel(TRUE); test_cancel(FALSE);
    }
    if (!selected || selected == 7) {
        test_wildcard(AF_INET, FALSE); test_wildcard(AF_INET, TRUE);
        test_wildcard(AF_INET6, FALSE); test_wildcard(AF_INET6, TRUE);
    }
    check(WSACleanup() == 0, "WSACleanup");
    if (!SetEvent(watchdog_stop)) fatal("stop watchdog");
    join(watchdog);
    CloseHandle(watchdog_stop);
    if (!failed) print(selected ? "MODE PASS\r\n" : "REGRESSION PASS\r\n");
    ExitProcess(failed ? 1 : 0);
}
