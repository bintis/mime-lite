#include <mime/win32/winsock2.h>
#include <mime/win32/winbase.h>

/* Standalone loopback probe; link kernel32 and ws2_32. No external network or fixtures. */
typedef int (WSAAPI *RECV_MSG)(SOCKET, LPWSAMSG, LPDWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
static const GUID recv_msg_guid = {0xF689D7C8, 0x6F1F, 0x436B, {0x8A, 0x53, 0xE5, 0x4F, 0xE3, 0x51, 0xC3, 0x22}};

/* WSACMSGHDR has a native-size length followed by two INTs. */
enum { HEADER = sizeof(SIZE_T) + 2 * sizeof(INT), GUARD = 0xcc };
typedef union { SIZE_T align; UCHAR bytes[144]; } CONTROL;

#undef memset
void *memset(void *dst, int byte, SIZE_T count)
{
    volatile UCHAR *p = dst;
    for (SIZE_T i = 0; i < count; i++)
        p[i] = (UCHAR)byte;
    return dst;
}

static void print(const char *text)
{
    DWORD length = 0, wrote;
    while (text[length])
        length++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, length, &wrote, nullptr);
}

static void require(BOOL ok, const char *label)
{
    if (!ok) {
        print("FAIL WSARecvMsg: ");
        print(label);
        print("\r\n");
        ExitProcess(1);
    }
}

static void option(SOCKET sock, int level, int name, int value)
{
    int got = -1, len = sizeof(got);
    require(setsockopt(sock, level, name, (const char *)&value, sizeof(value)) == 0, "set socket option");
    require(getsockopt(sock, level, name, (char *)&got, &len) == 0 && len == sizeof(got) && got == value,
            "query socket option");
}

static SIZE_T number(const UCHAR *p, SIZE_T count)
{
    SIZE_T value = 0;
    while (count)
        value = (value << 8) | p[--count];
    return value;
}

static void check_control(const CONTROL *control, ULONG length, BOOL v6)
{
    const int types[] = {IP_PKTINFO, IP_ECN, v6 ? IPV6_HOPLIMIT : IP_TTL, v6 ? IPV6_TCLASS : IP_TOS};
    const SIZE_T addr = v6 ? 16 : 4, align = sizeof(SIZE_T);
    SIZE_T at = 0, ecn = 0;
    require(length <= sizeof(control->bytes), "control length is bounded");
    for (int i = 0; i < 4; i++) {
        SIZE_T size = i ? sizeof(INT) : addr + sizeof(ULONG);
        SIZE_T record = HEADER + size, space = (record + align - 1) & ~(align - 1);
        require(at + space <= length, "complete control record");
        const UCHAR *p = control->bytes + at, *value = p + HEADER;
        require(number(p, sizeof(SIZE_T)) == record &&
                number(p + sizeof(SIZE_T), 4) == (SIZE_T)(v6 ? IPPROTO_IPV6 : IPPROTO_IP) &&
                number(p + sizeof(SIZE_T) + 4, 4) == (SIZE_T)types[i], "control record layout, level and order");
        if (!i) {
            for (SIZE_T j = 0; j < addr; j++) {
                UCHAR expected = j == addr - 1 ? 1 : !v6 && !j ? 127 : 0;
                require(value[j] == expected, "packet info destination is loopback");
            }
            require(number(value + addr, 4) != 0, "packet info contains interface index");
        } else if (i == 1) {
            ecn = number(value, 4);
            require(ecn <= 3, "valid ECN bits");
        } else if (i == 2) {
            SIZE_T hops = number(value, 4);
            require(hops > 0 && hops <= 255, "valid TTL or hop limit");
        } else {
            SIZE_T tos = number(value, 4);
            require(tos <= 255 && (tos & 3) == ecn, "TOS or traffic class agrees with ECN");
        }
        at += space;
    }
    require(at == length && control->bytes[at] == GUARD, "exact length and trailing guard");
}

static void run_loopback(BOOL v6, BOOL mapped)
{
    int family = v6 || mapped ? AF_INET6 : AF_INET;
    SOCKET rx = WSASocketW(family, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_OVERLAPPED);
    SOCKET tx = socket(v6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    require(rx != INVALID_SOCKET && tx != INVALID_SOCKET, "open UDP sockets");
    if (mapped)
        option(rx, IPPROTO_IPV6, IPV6_V6ONLY, 0);
    option(rx, SOL_SOCKET, SO_RCVTIMEO, 2000);
    int level = v6 ? IPPROTO_IPV6 : IPPROTO_IP;
    option(rx, level, IP_PKTINFO, 1);
    option(rx, level, IP_ECN, 1);
    option(rx, level, IP_RECVTTL, 1);
    option(rx, level, IP_RECVTOS, 1);
    /* Changing ECN must not disable the host setting shared by ECN and TOS. */
    option(rx, level, IP_ECN, 0);
    option(rx, level, IP_ECN, 1);
    if (mapped)
        option(rx, IPPROTO_IPV6, IPV6_PKTINFO, 1);

    SOCKADDR_IN addr4 = {.sin_family = AF_INET};
    addr4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    SOCKADDR_IN6 addr6 = {.sin6_family = AF_INET6};
    addr6.sin6_addr.s6_addr[15] = v6 ? 1 : 0;
    struct sockaddr *bound = family == AF_INET6 ? (struct sockaddr *)&addr6 : (struct sockaddr *)&addr4;
    int namelen = family == AF_INET6 ? sizeof(addr6) : sizeof(addr4);
    require(bind(rx, bound, namelen) == 0 && getsockname(rx, bound, &namelen) == 0, "bind UDP receiver");
    if (mapped)
        addr4.sin_port = addr6.sin6_port;
    struct sockaddr *dest = v6 ? (struct sockaddr *)&addr6 : (struct sockaddr *)&addr4;
    int dest_len = v6 ? sizeof(addr6) : sizeof(addr4);
    RECV_MSG receive = nullptr;
    GUID guid = recv_msg_guid;
    DWORD done = 0;
    require(WSAIoctl(rx, SIO_GET_EXTENSION_FUNCTION_POINTER, &guid, sizeof(guid), &receive, sizeof(receive),
                     &done, nullptr, nullptr) == 0 && receive, "resolve WSARecvMsg extension");

    char payload[8];
    WSABUF buf = {sizeof(payload), payload};
    SOCKADDR_STORAGE sender;
    CONTROL control;
    WSAMSG msg = {.name = (struct sockaddr *)&sender, .namelen = sizeof(sender), .lpBuffers = &buf, .dwBufferCount = 1};
    require(sendto(tx, "abc", 3, 0, dest, dest_len) == 3, "send first datagram");
    msg.Control = (WSABUF){1, nullptr};
    require(receive(rx, &msg, &done, nullptr, nullptr) == SOCKET_ERROR && WSAGetLastError() == WSAEFAULT,
            "reject NULL control buffer with nonzero length");
    memset(control.bytes, GUARD, sizeof(control.bytes));
    msg.Control = (WSABUF){sizeof(control.bytes), (char *)control.bytes};
    require(receive(rx, &msg, &done, nullptr, nullptr) == 0 && done == 3 && msg.dwFlags == 0 &&
            sender.ss_family == family && payload[0] == 'a' && payload[2] == 'c', "receive the unconsumed datagram");
    check_control(&control, msg.Control.len, v6);
    ULONG full_length = msg.Control.len;

    msg.Control.len = sizeof(control.bytes);
    buf.len = 1;
    require(sendto(tx, "abc", 3, 0, dest, dest_len) == 3 &&
            receive(rx, &msg, &done, nullptr, nullptr) == SOCKET_ERROR && WSAGetLastError() == WSAEMSGSIZE &&
            msg.dwFlags == MSG_TRUNC && msg.Control.len == full_length && payload[0] == 'a', "data-only truncation");

    /* Submit before sending to exercise delayed output writeback, also for x86 on WoW64. */
    WSAOVERLAPPED ov = {.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    require(ov.hEvent != nullptr, "create completion event");
    memset(control.bytes, GUARD, sizeof(control.bytes));
    buf.len = sizeof(payload);
    msg.Control.len = HEADER + 1;
    msg.dwFlags = 0;
    require(receive(rx, &msg, nullptr, &ov, nullptr) == SOCKET_ERROR && WSAGetLastError() == WSA_IO_PENDING &&
            msg.Control.len == HEADER + 1, "pend receive without clearing control capacity");
    require(sendto(tx, "abc", 3, 0, dest, dest_len) == 3 && WaitForSingleObject(ov.hEvent, 3000) == WAIT_OBJECT_0,
            "signal pending receive completion");
    DWORD flags;
    require(!WSAGetOverlappedResult(rx, &ov, &done, FALSE, &flags) && WSAGetLastError() == WSAEMSGSIZE &&
            msg.dwFlags == MSG_CTRUNC && msg.Control.len == full_length && payload[0] == 'a',
            "control-only truncation on pending receive");
    require(number(control.bytes, sizeof(SIZE_T)) == HEADER + (v6 ? 20 : 8) &&
            control.bytes[HEADER] == (sizeof(SIZE_T) == 4 ? GUARD : v6 ? 0 : 127) &&
            control.bytes[HEADER + 1] == GUARD, "x86 whole-header versus x64 byte truncation, no overrun");
    CloseHandle(ov.hEvent);
    closesocket(tx);
    closesocket(rx);
}

void mainCRTStartup(void)
{
    WSADATA data;
    require(WSAStartup(MAKEWORD(2, 2), &data) == 0, "WSAStartup");
    print("WSARecvMsg IPv4 loopback\r\n");
    run_loopback(FALSE, FALSE);
    print("WSARecvMsg IPv6 loopback\r\n");
    run_loopback(TRUE, FALSE);
    print("WSARecvMsg IPv4-mapped loopback\r\n");
    run_loopback(FALSE, TRUE);
    WSACleanup();
    print("WSARECVMSG REGRESSION PASS\r\n");
    ExitProcess(0);
}
