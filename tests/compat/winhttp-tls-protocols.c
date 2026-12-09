#include <mime/win32/winhttp.h>
#include <mime/win32/winsock2.h>

static unsigned failures;

static void check(BOOL passed, PCSTR message)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, passed ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, message, lstrlenA(message), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !passed;
}

static UINT be16(const BYTE *p)
{
    return ((UINT)p[0] << 8) | p[1];
}

static BOOL read_all(SOCKET socket, BYTE *data, UINT size)
{
    while (size) {
        int count = recv(socket, (char *)data, (int)size, 0);
        if (count <= 0)
            return FALSE;
        data += count;
        size -= (UINT)count;
    }
    return TRUE;
}

static BOOL skip_vector(const BYTE **at, const BYTE *end, UINT width)
{
    if ((SIZE_T)(end - *at) < width)
        return FALSE;
    UINT size = width == 1 ? **at : be16(*at);
    *at += width;
    if ((SIZE_T)(end - *at) < size)
        return FALSE;
    *at += size;
    return TRUE;
}

static DWORD client_versions(const BYTE *hello, UINT size)
{
    if (size < 38 || hello[0] != 1 || be16(hello + 4) != 0x0303)
        return 0;
    const BYTE *at = hello + 38, *end = hello + size;
    if (!skip_vector(&at, end, 1) || !skip_vector(&at, end, 2) || !skip_vector(&at, end, 1) || end - at < 2)
        return 0;
    UINT ext_size = be16(at);
    at += 2;
    if ((SIZE_T)(end - at) != ext_size)
        return 0;
    while (end - at >= 4) {
        UINT type = be16(at), length = be16(at + 2);
        at += 4;
        if ((SIZE_T)(end - at) < length)
            return 0;
        if (type == 43) {
            if (!length || *at != length - 1 || !(length & 1))
                return 0;
            DWORD versions = 0;
            for (UINT i = 1; i < length; i += 2) {
                switch (be16(at + i)) {
                case 0x0303: versions |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2; break;
                case 0x0304: versions |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3; break;
                default: return 0;
                }
            }
            return versions;
        }
        at += length;
    }
    return at == end ? WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 : 0;
}

typedef struct {
    SOCKET listener;
    DWORD versions;
} Peer;

static DWORD WINAPI capture(PVOID arg)
{
    Peer *peer = arg;
    SOCKET socket = accept(peer->listener, nullptr, nullptr);
    if (socket == INVALID_SOCKET)
        return 0;
    DWORD timeout = 3000;
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
    BYTE header[5], hello[4096];
    if (read_all(socket, header, sizeof(header)) && header[0] == 22) {
        UINT length = be16(header + 3);
        if (length <= sizeof(hello) && read_all(socket, hello, length))
            peer->versions = client_versions(hello, length);
    }
    closesocket(socket);
    return 0;
}

static DWORD probe(HINTERNET session)
{
    Peer peer = {.listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    if (peer.listener == INVALID_SOCKET)
        return 0;
    SOCKADDR_IN address = {.sin_family = AF_INET};
    address.sin_addr.S_un.S_addr = htonl(INADDR_LOOPBACK);
    int length = sizeof(address);
    if (bind(peer.listener, (SOCKADDR *)&address, length) || listen(peer.listener, 1) ||
        getsockname(peer.listener, (SOCKADDR *)&address, &length)) {
        closesocket(peer.listener);
        return 0;
    }
    HINTERNET connection = WinHttpConnect(session, L"127.0.0.1", ntohs(address.sin_port), 0);
    HINTERNET request = connection ?
        WinHttpOpenRequest(connection, L"GET", L"/", nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE) : nullptr;
    HANDLE thread = request ? CreateThread(nullptr, 0, capture, &peer, 0, nullptr) : nullptr;
    if (thread) {
        WinHttpSendRequest(request, nullptr, 0, nullptr, 0, 0, 0);
        if (WaitForSingleObject(thread, 3000) != WAIT_OBJECT_0) {
            closesocket(peer.listener);
            WaitForSingleObject(thread, INFINITE);
            peer.listener = INVALID_SOCKET;
        }
        CloseHandle(thread);
    }
    if (peer.listener != INVALID_SOCKET)
        closesocket(peer.listener);
    if (request)
        WinHttpCloseHandle(request);
    if (connection)
        WinHttpCloseHandle(connection);
    return peer.versions;
}

void mainCRTStartup(void)
{
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data))
        ExitProcess(1);
    HINTERNET session = WinHttpOpen(L"mime-regression", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
    check(session != nullptr, "open a WinHTTP session");
    if (session) {
        WinHttpSetTimeouts(session, 3000, 3000, 3000, 3000);
        const DWORD v12 = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2, v13 = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
        check(probe(session) == (v12 | v13), "default ClientHello offers TLS 1.2 and TLS 1.3");
        DWORD selected = v12;
        check(WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &selected, sizeof(selected)) &&
                  probe(session) == v12, "session restricted to TLS 1.2 offers only 1.2");
        selected = v13;
        check(WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &selected, sizeof(selected)) &&
                  probe(session) == v13, "session restricted to TLS 1.3 offers only 1.3");
        WinHttpCloseHandle(session);
    }
    WSACleanup();
    if (!failures)
        check(TRUE, "REGRESSION PASS winhttp-tls-protocols");
    ExitProcess(failures != 0);
}
