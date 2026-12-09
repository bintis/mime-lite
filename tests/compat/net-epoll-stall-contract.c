#include <mime/win32/winsock2.h>
#include <mime/win32/winbase.h>

/*
 * Standalone loopback regression probe for Linux epoll watch clobbering, WSAEnumNetworkEvents race,
 * UDP repeated connect/disconnect, and SIO_UDP_CONNRESET suppression. Link kernel32 and ws2_32.
 */

#undef memset
void *memset(void *dst, int byte, SIZE_T count)
{
    volatile UCHAR *p = dst;
    for (SIZE_T i = 0; i < count; i++)
        p[i] = (UCHAR)byte;
    return dst;
}

#undef memcpy
void *memcpy(void *dst, const void *src, SIZE_T count)
{
    volatile UCHAR *d = dst;
    const UCHAR *s = src;
    for (SIZE_T i = 0; i < count; i++)
        d[i] = s[i];
    return dst;
}

static int g_failed = 0;

static void print(const char *text)
{
    DWORD length = 0, wrote;
    while (text[length])
        length++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, length, &wrote, nullptr);
}

static void check(BOOL ok, const char *label)
{
    print(ok ? "PASS " : "FAIL ");
    print(label);
    print("\r\n");
    if (!ok)
        g_failed = 1;
}

static void make_tcp_pair(SOCKET *client_out, SOCKET *server_out)
{
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    SOCKADDR_IN sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    int sl = sizeof(sa);
    bind(listener, (struct sockaddr *)&sa, sl);
    listen(listener, 4);
    getsockname(listener, (struct sockaddr *)&sa, &sl);

    SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int small = 4096;
    setsockopt(client, SOL_SOCKET, SO_SNDBUF, (const char *)&small, sizeof(small));
    connect(client, (struct sockaddr *)&sa, sl);

    SOCKET server = accept(listener, nullptr, nullptr);
    setsockopt(server, SOL_SOCKET, SO_RCVBUF, (const char *)&small, sizeof(small));
    closesocket(listener);

    *client_out = client;
    *server_out = server;
}

static void fill_send_buffer(SOCKET client)
{
    u_long nb = 1;
    ioctlsocket(client, FIONBIO, &nb);
    static char junk[65536];
    for (int i = 0; i < 2000; i++) {
        int r = send(client, junk, sizeof(junk), 0);
        if (r == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
            break;
    }
}

typedef struct {
    SOCKET sock;
    DWORD delay_ms;
    char byte;
} DELAYED_SEND;

static DWORD WINAPI delayed_send_proc(LPVOID param)
{
    DELAYED_SEND *d = (DELAYED_SEND *)param;
    Sleep(d->delay_ms);
    send(d->sock, &d->byte, 1, 0);
    return 0;
}

static void test_select_read_write_same_socket(void)
{
    SOCKET client = INVALID_SOCKET, server = INVALID_SOCKET;
    make_tcp_pair(&client, &server);
    fill_send_buffer(client);

    DELAYED_SEND ds = {server, 50, 'Z'};
    HANDLE th = CreateThread(nullptr, 0, delayed_send_proc, &ds, 0, nullptr);

    fd_set rfds, wfds, efds;
    FD_ZERO(&rfds);
    FD_ZERO(&wfds);
    FD_ZERO(&efds);
    FD_SET(client, &rfds);
    FD_SET(client, &wfds);
    FD_SET(client, &efds);
    struct timeval tv = {2, 0};
    int r = select(0, &rfds, &wfds, &efds, &tv);
    char got = 0;
    int nr = (r > 0 && FD_ISSET(client, &rfds)) ? recv(client, &got, 1, 0) : -1;
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    closesocket(client);
    closesocket(server);
    check(r > 0 && FD_ISSET(client, &rfds) && nr == 1 && got == 'Z',
          "select(readfds+writefds+exceptfds) on same socket wakes on incoming data");
}

typedef struct {
    SOCKET sock;
    int rounds;
} EVENT_SENDER;

static DWORD WINAPI event_sender_proc(LPVOID param)
{
    EVENT_SENDER *es = (EVENT_SENDER *)param;
    for (int i = 0; i < es->rounds; i++) {
        char b = (char)(i & 0x7F);
        send(es->sock, &b, 1, 0);
        if ((i & 7) == 0)
            Sleep(1);
    }
    return 0;
}

static void test_event_select_enum_race(void)
{
    SOCKET client = INVALID_SOCKET, server = INVALID_SOCKET;
    make_tcp_pair(&client, &server);
    WSAEVENT ev = WSACreateEvent();
    WSAEventSelect(client, ev, FD_READ | FD_CLOSE);

    const int rounds = 200;
    EVENT_SENDER es = {server, rounds};
    HANDLE th = CreateThread(nullptr, 0, event_sender_proc, &es, 0, nullptr);

    int total = 0;
    BOOL stalled = FALSE;
    while (total < rounds) {
        DWORD w = WSAWaitForMultipleEvents(1, &ev, FALSE, 2000, FALSE);
        if (w == WSA_WAIT_TIMEOUT) {
            stalled = TRUE;
            break;
        }
        WSANETWORKEVENTS ne;
        memset(&ne, 0, sizeof(ne));
        WSAEnumNetworkEvents(client, ev, &ne);
        for (;;) {
            char buf[64];
            int n = recv(client, buf, sizeof(buf), 0);
            if (n > 0)
                total += n;
            else
                break;
        }
    }
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    WSACloseEvent(ev);
    closesocket(client);
    closesocket(server);
    check(!stalled && total == rounds, "WSAEventSelect + WSAEnumNetworkEvents stress has zero lost wakeups");
}

static void test_udp_reconnect_and_connreset(void)
{
    SOCKET rx1 = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    SOCKET rx2 = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    SOCKET tx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

    SOCKADDR_IN a1, a2;
    memset(&a1, 0, sizeof(a1));
    memset(&a2, 0, sizeof(a2));
    a1.sin_family = AF_INET;
    a1.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    a2 = a1;
    int l1 = sizeof(a1), l2 = sizeof(a2);
    bind(rx1, (struct sockaddr *)&a1, l1);
    getsockname(rx1, (struct sockaddr *)&a1, &l1);
    bind(rx2, (struct sockaddr *)&a2, l2);
    getsockname(rx2, (struct sockaddr *)&a2, &l2);

    int c1 = connect(tx, (struct sockaddr *)&a1, l1);
    int s1 = send(tx, "1", 1, 0);
    int c2 = connect(tx, (struct sockaddr *)&a2, l2);
    int s2 = send(tx, "2", 1, 0);

    char b1 = 0, b2 = 0;
    int tmo = 1000;
    setsockopt(rx1, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tmo, sizeof(tmo));
    setsockopt(rx2, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tmo, sizeof(tmo));
    int r1 = recv(rx1, &b1, 1, 0);
    int r2 = recv(rx2, &b2, 1, 0);

    SOCKADDR_IN unspec;
    memset(&unspec, 0, sizeof(unspec));
    unspec.sin_family = AF_UNSPEC;
    int c3 = connect(tx, (struct sockaddr *)&unspec, sizeof(unspec));
    SOCKADDR_IN peer;
    int pl = sizeof(peer);
    int gp = getpeername(tx, (struct sockaddr *)&peer, &pl);
    int gp_err = WSAGetLastError();
    int s3 = sendto(tx, "3", 1, 0, (struct sockaddr *)&a1, l1);
    char b3 = 0;
    int r3 = recv(rx1, &b3, 1, 0);

    check(c1 == 0 && s1 == 1 && r1 == 1 && b1 == '1' && c2 == 0 && s2 == 1 && r2 == 1 && b2 == '2',
          "UDP connect() switches peer without WSAEISCONN");
    check(c3 == 0 && gp == SOCKET_ERROR && gp_err == WSAENOTCONN && s3 == 1 && r3 == 1 && b3 == '3',
          "UDP connect(AF_UNSPEC) disconnects and allows subsequent sendto");

    /* SIO_UDP_CONNRESET = FALSE must swallow ICMP port unreachable */
    SOCKADDR_IN dead = a2;
    closesocket(rx2);
    BOOL off = FALSE;
    DWORD returned = 0;
    int io = WSAIoctl(tx, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &returned, nullptr, nullptr);
    u_long nb = 1;
    ioctlsocket(tx, FIONBIO, &nb);
    connect(tx, (struct sockaddr *)&dead, sizeof(dead));
    send(tx, "x", 1, 0);
    Sleep(20);
    char tmp[8];
    int rr = recv(tx, tmp, sizeof(tmp), 0);
    int rerr = WSAGetLastError();
    check(io == 0 && rr == SOCKET_ERROR && rerr == WSAEWOULDBLOCK,
          "SIO_UDP_CONNRESET=FALSE suppresses WSAECONNRESET on UDP recv");

    closesocket(rx1);
    closesocket(tx);
}

void mainCRTStartup(void)
{
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        print("FAIL WSAStartup\r\n");
        ExitProcess(1);
    }
    test_select_read_write_same_socket();
    test_event_select_enum_race();
    test_udp_reconnect_and_connreset();
    WSACleanup();
    if (!g_failed)
        print("REGRESSION PASS\r\n");
    ExitProcess(g_failed ? 1 : 0);
}
