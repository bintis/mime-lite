#include <mime/win32/winsock2.h>
#include <mime/win32/winbase.h>
#include <mime/ntapi.h>

/*
 * Freestanding x64/x86 loopback-only Batch 13B regression for TCP half-close:
 * FIN with unread payload (IPv4/IPv6), FD_READ/FD_CLOSE ordering, WSAPoll masks,
 * native AFD_POLL_DISCONNECT and AFD_POLL_ABORT after FIN, overlapped zero-length
 * EOF, and local SD_RECEIVE shutdown isolation. Links kernel32, ws2_32, ntdll.
 */

#undef memset
void *memset(void *dst, int value, SIZE_T size)
{
    volatile unsigned char *out = dst;
    while (size--)
        *out++ = (unsigned char)value;
    return dst;
}

static void line(const char *prefix, const char *label)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD bytes;
    WriteFile(out, prefix, (DWORD)lstrlenA(prefix), &bytes, 0);
    WriteFile(out, label, (DWORD)lstrlenA(label), &bytes, 0);
    WriteFile(out, "\r\n", 2, &bytes, 0);
}

static void check(BOOL valid, const char *label)
{
    line(valid ? "PASS " : "FAIL ", label);
    if (!valid)
        ExitProcess(1);
}

typedef struct {
    SOCKET sender, receiver;
} Pair;

static Pair loopback(int family)
{
    SOCKADDR_STORAGE address;
    memset(&address, 0, sizeof(address));
    INT length;
    if (family == AF_INET) {
        SOCKADDR_IN *a = (SOCKADDR_IN *)&address;
        a->sin_family = AF_INET;
        a->sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
        length = sizeof(*a);
    } else {
        SOCKADDR_IN6 *a = (SOCKADDR_IN6 *)&address;
        a->sin6_family = AF_INET6;
        ((unsigned char *)&a->sin6_addr)[15] = 1;
        length = sizeof(*a);
    }
    SOCKET listening = socket(family, SOCK_STREAM, IPPROTO_TCP);
    check(listening != INVALID_SOCKET && bind(listening, (SOCKADDR *)&address, length) == 0 &&
          listen(listening, 1) == 0 && getsockname(listening, (SOCKADDR *)&address, &length) == 0,
          "start loopback TCP listener");
    SOCKET sender = socket(family, SOCK_STREAM, IPPROTO_TCP);
    check(sender != INVALID_SOCKET && connect(sender, (SOCKADDR *)&address, length) == 0,
          "connect loopback TCP stream");
    SOCKET receiver = accept(listening, 0, 0);
    closesocket(listening);
    check(receiver != INVALID_SOCKET, "accept loopback TCP stream");
    return (Pair){sender, receiver};
}

static void finish(Pair pair)
{
    if (pair.receiver != INVALID_SOCKET)
        closesocket(pair.receiver);
    if (pair.sender != INVALID_SOCKET)
        closesocket(pair.sender);
}

static void wait_event(WSAEVENT event, const char *message)
{
    check(WSAWaitForMultipleEvents(1, &event, FALSE, 900, FALSE) == WSA_WAIT_EVENT_0, message);
}

static WSANETWORKEVENTS enum_events(SOCKET socket, WSAEVENT event)
{
    WSANETWORKEVENTS result;
    check(WSAEnumNetworkEvents(socket, event, &result) == 0, "read event flags");
    return result;
}

static void buffered_event(int family, BOOL with_read)
{
    Pair pair = loopback(family);
    WSAEVENT event = WSACreateEvent();
    check(event != WSA_INVALID_EVENT &&
          WSAEventSelect(pair.receiver, event, FD_CLOSE | (with_read ? FD_READ : 0)) == 0, "register event mask");
    check(send(pair.sender, "abc", 3, 0) == 3, "send buffered payload");
    if (with_read) {
        wait_event(event, "data wakes FD_READ");
        WSANETWORKEVENTS got = enum_events(pair.receiver, event);
        check(got.lNetworkEvents == FD_READ, "FD_READ precedes FIN and has no FD_CLOSE");
    } else {
        check(WSAWaitForMultipleEvents(1, &event, FALSE, 40, FALSE) == WSA_WAIT_TIMEOUT,
              "data does not wake FD_CLOSE-only waiter");
    }
    check(shutdown(pair.sender, SD_SEND) == 0, "send FIN without closing reverse direction");
    wait_event(event, "FIN wakes FD_CLOSE before queued data is drained");
    WSANETWORKEVENTS got = enum_events(pair.receiver, event);
    check(got.lNetworkEvents == FD_CLOSE && got.iErrorCode[FD_CLOSE_BIT] == 0, "one graceful FD_CLOSE");
    u_long bytes = 0;
    check(ioctlsocket(pair.receiver, FIONREAD, &bytes) == 0 && bytes == 3, "FIN keeps all queued bytes");
    char data[3];
    check(recv(pair.receiver, data, 2, MSG_PEEK) == 2 && data[0] == 'a' && data[1] == 'b',
          "MSG_PEEK preserves payload");
    check(recv(pair.receiver, data, 3, 0) == 3 && data[2] == 'c', "read all queued payload");
    check(recv(pair.receiver, data, 1, 0) == 0, "payload is followed by EOF");
    if (with_read) {
        got = enum_events(pair.receiver, event);
        check(!(got.lNetworkEvents & FD_CLOSE), "reading data does not repeat FD_CLOSE");
    }
    check(WSAWaitForMultipleEvents(1, &event, FALSE, 40, FALSE) == WSA_WAIT_TIMEOUT,
          "EOF does not repeat FD_CLOSE or fabricate FD_READ");
    check(send(pair.receiver, "r", 1, 0) == 1 && recv(pair.sender, data, 1, 0) == 1 && data[0] == 'r',
          "reverse direction still carries data");
    finish(pair);
    WSACloseEvent(event);
}

typedef struct {
    WSAPOLLFD poll;
    HANDLE entered;
    int result;
} PollWait;

static DWORD WINAPI poll_worker(void *arg)
{
    PollWait *wait = arg;
    SetEvent(wait->entered);
    wait->result = WSAPoll(&wait->poll, 1, 700);
    return 0;
}

static void poll_masks(void)
{
    Pair pair = loopback(AF_INET);
    check(send(pair.sender, "abc", 3, 0) == 3, "send data before starting disconnect-only poll");
    WSAPOLLFD poll = {.fd = pair.receiver, .events = POLLRDNORM};
    check(WSAPoll(&poll, 1, 700) == 1 && poll.revents == POLLRDNORM, "ordinary buffered data is readable");
    PollWait wait = {.poll = {.fd = pair.receiver}, .entered = CreateEventW(0, FALSE, FALSE, 0)};
    HANDLE thread = CreateThread(0, 0, poll_worker, &wait, 0, 0);
    check(thread && WaitForSingleObject(wait.entered, 900) == WAIT_OBJECT_0 &&
          WaitForSingleObject(thread, 40) == WAIT_TIMEOUT, "disconnect-only poll waits with data queued");
    check(shutdown(pair.sender, SD_SEND) == 0, "close peer write side");
    check(WaitForSingleObject(thread, 900) == WAIT_OBJECT_0 && wait.result == 1 && wait.poll.revents == POLLHUP,
          "pending WSAPoll sees POLLHUP before draining bytes");
    CloseHandle(thread);
    CloseHandle(wait.entered);
    poll.events = POLLRDNORM | POLLWRNORM;
    check(WSAPoll(&poll, 1, 0) == 1 && poll.revents == (POLLHUP | POLLRDNORM | POLLWRNORM),
          "WSAPoll reports FIN, queued data and writable reverse direction together");
    char data[3];
    check(recv(pair.receiver, data, 3, 0) == 3, "drain queued data");
    check(WSAPoll(&poll, 1, 0) == 1 && poll.revents == (POLLHUP | POLLWRNORM),
          "WSAPoll keeps POLLHUP and stops reporting normal data after drain");
    fd_set read_list;
    FD_ZERO(&read_list);
    FD_SET(pair.receiver, &read_list);
    struct timeval no_wait = {0, 0};
    check(select(0, &read_list, 0, 0, &no_wait) == 1 && FD_ISSET(pair.receiver, &read_list) &&
          recv(pair.receiver, data, 1, 0) == 0, "select still allows blocking recv to read EOF");
    finish(pair);
}

#define IOCTL_AFD_NATIVE_POLL 0x12024
#define AFD_POLL_DISCONNECT 0x08
#define AFD_POLL_ABORT 0x10

typedef struct {
    LONGLONG timeout;
    ULONG count, unique;
    ULONG_PTR socket;
    ULONG flags;
    NTSTATUS status;
} NativePoll;

static void native_poll_test(BOOL abort_after_fin)
{
    Pair pair = loopback(AF_INET);
    HANDLE event = CreateEventW(0, TRUE, FALSE, 0);
    NativePoll request = {.timeout = -7000000, .count = 1, .socket = pair.receiver,
                          .flags = abort_after_fin ? AFD_POLL_ABORT : AFD_POLL_DISCONNECT};
    IO_STATUS_BLOCK operation = {0};
    ULONG n = 16 + sizeof(ULONG_PTR) + 8;
    if (abort_after_fin) {
        check(shutdown(pair.sender, SD_SEND) == 0, "send FIN before starting abort-only wait");
        u_long enabled = 1;
        check(ioctlsocket(pair.receiver, FIONBIO, &enabled) == 0, "enable nonblocking EOF read");
        WSAPOLLFD fd = {.fd = pair.receiver, .events = POLLRDNORM};
        check(WSAPoll(&fd, 1, 700) == 1 && (fd.revents & POLLHUP), "observe FIN with no buffered payload");
        char consumed;
        check(recv(pair.receiver, &consumed, 1, 0) == 0 && send(pair.receiver, "r", 1, 0) == 1,
              "receive EOF while reverse send still works");
    } else {
        check(send(pair.sender, "abc", 3, 0) == 3, "buffer payload before native AFD poll");
    }
    check(NtDeviceIoControlFile((HANDLE)pair.receiver, event, 0, 0, &operation, IOCTL_AFD_NATIVE_POLL,
                               &request, n, &request, n) == STATUS_PENDING,
          "native AFD poll remains pending");
    check(WaitForSingleObject(event, 40) == WAIT_TIMEOUT, "native poll ignores unrelated readiness");
    if (abort_after_fin) {
        struct linger reset = {.l_onoff = 1, .l_linger = 0};
        check(setsockopt(pair.sender, SOL_SOCKET, SO_LINGER, (const char *)&reset, sizeof(reset)) == 0 &&
              closesocket(pair.sender) == 0, "abort peer after graceful FIN");
        pair.sender = INVALID_SOCKET;
    } else {
        check(shutdown(pair.sender, SD_SEND) == 0, "send FIN while native poll is pending");
    }
    check(WaitForSingleObject(event, 900) == WAIT_OBJECT_0 && operation.Status == STATUS_SUCCESS &&
          request.count == 1 && request.socket == pair.receiver &&
          request.flags == (abort_after_fin ? AFD_POLL_ABORT : AFD_POLL_DISCONNECT),
          abort_after_fin ? "error-only native watch still sees subsequent reset" :
                            "native AFD_POLL_DISCONNECT arrives while data is unread");
    CloseHandle(event);
    finish(pair);
}

static void overlapped_eof(void)
{
    Pair pair = loopback(AF_INET);
    WSAOVERLAPPED operation = {0};
    operation.hEvent = WSACreateEvent();
    WSABUF buffer = {.len = 0, .buf = 0};
    DWORD bytes = 0, flags = 0;
    check(WSARecv(pair.receiver, &buffer, 1, &bytes, &flags, &operation, 0) == SOCKET_ERROR &&
          WSAGetLastError() == WSA_IO_PENDING, "zero-length receive waits before FIN");
    check(shutdown(pair.sender, SD_SEND) == 0, "send FIN to pending receive");
    wait_event(operation.hEvent, "FIN completes pending overlapped receive");
    check(WSAGetOverlappedResult(pair.receiver, &operation, &bytes, FALSE, &flags) && bytes == 0,
          "overlapped receive reports graceful EOF and zero bytes");
    WSACloseEvent(operation.hEvent);
    finish(pair);
}

static void local_shutdown(void)
{
    Pair pair = loopback(AF_INET);
    WSAEVENT event = WSACreateEvent();
    check(WSAEventSelect(pair.receiver, event, FD_CLOSE | FD_READ) == 0 &&
          shutdown(pair.receiver, SD_RECEIVE) == 0, "shut local receive side");
    check(WSAWaitForMultipleEvents(1, &event, FALSE, 80, FALSE) == WSA_WAIT_TIMEOUT,
          "local receive shutdown does not impersonate peer FD_CLOSE");
    check(send(pair.sender, "x", 1, 0) == 1, "peer can still send after local receive shutdown");
    WSAPOLLFD poll = {.fd = pair.receiver, .events = POLLRDNORM};
    check(WSAPoll(&poll, 1, 40) == 0 && poll.revents == 0,
          "local receive shutdown creates no read or hangup poll event");
    poll.events = POLLRDNORM | POLLWRNORM;
    check(WSAPoll(&poll, 1, 0) == 1 && poll.revents == POLLWRNORM,
          "local receive shutdown keeps write readiness");
    WSACloseEvent(event);
    finish(pair);
}

static char parse_mode(void)
{
    const char *p = GetCommandLineA();
    BOOL quoted = FALSE;
    while (*p) {
        if (*p == '"')
            quoted = !quoted;
        else if (!quoted && (*p == ' ' || *p == '\t'))
            break;
        p++;
    }
    while (*p == ' ' || *p == '\t')
        p++;
    return *p;
}

void mainCRTStartup(void)
{
    WSADATA data;
    check(WSAStartup(MAKEWORD(2, 2), &data) == 0, "start Winsock");
    char m = parse_mode();
    if (!m) {
        buffered_event(AF_INET, TRUE);
        buffered_event(AF_INET6, FALSE);
        poll_masks();
        native_poll_test(FALSE);
        native_poll_test(TRUE);
        overlapped_eof();
        local_shutdown();
    } else {
        switch (m) {
        case 'E': buffered_event(AF_INET, TRUE); break;
        case '6': buffered_event(AF_INET6, FALSE); break;
        case 'P': poll_masks(); break;
        case 'N': native_poll_test(FALSE); break;
        case 'R': native_poll_test(TRUE); break;
        case 'O': overlapped_eof(); break;
        case 'L': local_shutdown(); break;
        default: check(FALSE, "invalid test mode"); break;
        }
    }
    WSACleanup();
    line("", "REGRESSION PASS");
    ExitProcess(0);
}
