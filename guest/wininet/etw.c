/*
 * Microsoft-Windows-WinINet ETW provider ({43D1A55C-76D6-4F7E-995C-64C711E5CAFE}).
 * Emits real request lifecycle events (104, 108, 210, 201, 1031, 203, 211, 1049, 105)
 * matching the synthetic WEVT_TEMPLATE resource embedded in wininet.dll so ETW
 * consumers such as Windows.Web.Diagnostics (HttpDiagnosticProvider) observe live
 * WinINet traffic through TdhGetProperty.
 */
#include "wininet_private.h"

DECLSPEC_IMPORT ULONG NTAPI EtwEventRegister(const GUID *id, PVOID callback, PVOID context, ULONGLONG *handle);
DECLSPEC_IMPORT ULONG NTAPI EtwEventUnregister(ULONGLONG handle);
DECLSPEC_IMPORT BOOLEAN NTAPI EtwEventEnabled(ULONGLONG handle, const void *descriptor);
DECLSPEC_IMPORT ULONG NTAPI EtwEventWriteTransfer(ULONGLONG handle, const void *descriptor, const GUID *activity,
                                                  const GUID *related, ULONG count, const void *data);
DECLSPEC_IMPORT ULONG NTAPI EtwEventActivityIdControl(ULONG code, GUID *id);

typedef struct INET_ETW_DESC {
    USHORT Id;
    UCHAR Version;
    UCHAR Channel;
    UCHAR Level;
    UCHAR Opcode;
    USHORT Task;
    ULONGLONG Keyword;
} INET_ETW_DESC;

typedef struct INET_ETW_DATA {
    ULONGLONG Pointer;
    ULONG Size;
    ULONG Reserved;
} INET_ETW_DATA;

static const GUID g_wininet_provider = {0x43D1A55C, 0x76D6, 0x4F7E, {0x99, 0x5C, 0x64, 0xC7, 0x11, 0xE5, 0xCA, 0xFE}};
static ULONGLONG g_etw_handle;
static INIT_ONCE g_etw_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK init_etw(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once; (void)param; (void)ctx;
    EtwEventRegister(&g_wininet_provider, nullptr, nullptr, &g_etw_handle);
    return TRUE;
}

static ULONGLONG etw_handle(void)
{
    InitOnceExecuteOnce(&g_etw_once, init_etw, nullptr, nullptr);
    return g_etw_handle;
}

static void emit_event(const GUID *activity, USHORT id, ULONG count, const INET_ETW_DATA *data)
{
    ULONGLONG h = etw_handle();
    if (!h)
        return;
    INET_ETW_DESC desc = {id, 0, 0, 4, 0, 0, 0x200};
    if (!EtwEventEnabled(h, &desc))
        return;
    EtwEventWriteTransfer(h, &desc, activity, nullptr, count, data);
}

void InetEtwHandleCreated(INET_OBJECT *request)
{
    if (!request)
        return;
    EtwEventActivityIdControl(3, &request->ActivityId);
    ULONGLONG h = etw_handle();
    if (!h)
        return;
    INET_ETW_DESC d104 = {104, 0, 0, 4, 0, 0, 0x200};
    if (!EtwEventEnabled(h, &d104))
        return;
    UINT64 conn_handle = (UINT64)(ULONG_PTR)request->Handle;
    char *verb = request->Verb ? InetNarrow(request->Verb, -1) : InetDuplicateA("GET", 3);
    char *obj = request->Object ? InetNarrow(request->Object, -1) : InetDuplicateA("/", 1);
    if (verb && obj) {
        INET_ETW_DATA data[3] = {
            {(ULONG_PTR)&conn_handle, sizeof(conn_handle), 0},
            {(ULONG_PTR)verb, (ULONG)strlen(verb) + 1, 0},
            {(ULONG_PTR)obj, (ULONG)strlen(obj) + 1, 0},
        };
        EtwEventWriteTransfer(h, &d104, &request->ActivityId, nullptr, 3, data);
    }
    InetFree(verb);
    InetFree(obj);

    char *server = request->Host ? InetNarrow(request->Host, -1) : InetDuplicateA("", 0);
    const char *service = request->Secure ? "HTTPS" : "HTTP";
    UINT32 port = (UINT32)request->HostPort;
    if (server) {
        INET_ETW_DATA sdata[3] = {
            {(ULONG_PTR)server, (ULONG)strlen(server) + 1, 0},
            {(ULONG_PTR)service, (ULONG)strlen(service) + 1, 0},
            {(ULONG_PTR)&port, sizeof(port), 0},
        };
        emit_event(&request->ActivityId, 108, 3, sdata);
    }
    InetFree(server);
}

void InetEtwRequestSent(INET_OBJECT *request, const char *head, DWORD head_length)
{
    if (!request)
        return;
    ULONGLONG h = etw_handle();
    if (!h)
        return;
    INET_ETW_DESC d210 = {210, 0, 0, 4, 0, 0, 0x200};
    if (!EtwEventEnabled(h, &d210))
        return;
    if (head && head_length) {
        char *copy = InetAlloc(head_length + 1);
        if (copy) {
            memcpy(copy, head, head_length);
            copy[head_length] = 0;
            INET_ETW_DATA hd = {(ULONG_PTR)copy, head_length + 1, 0};
            EtwEventWriteTransfer(h, &d210, &request->ActivityId, nullptr, 1, &hd);
            InetFree(copy);
        }
    }
    UINT64 req_handle = (UINT64)(ULONG_PTR)request->Handle;
    INET_ETW_DATA sd = {(ULONG_PTR)&req_handle, sizeof(req_handle), 0};
    emit_event(&request->ActivityId, 201, 1, &sd);
    emit_event(&request->ActivityId, 1031, 0, nullptr);
}

void InetEtwResponseReceived(INET_OBJECT *request)
{
    if (!request)
        return;
    ULONGLONG h = etw_handle();
    if (!h)
        return;
    INET_ETW_DESC d203 = {203, 0, 0, 4, 0, 0, 0x200};
    if (!EtwEventEnabled(h, &d203))
        return;
    UINT64 sock = (UINT64)(ULONG_PTR)request->Conn;
    UINT32 code = (UINT32)request->StatusCode;
    INET_ETW_DATA rd[2] = {
        {(ULONG_PTR)&sock, sizeof(sock), 0},
        {(ULONG_PTR)&code, sizeof(code), 0},
    };
    EtwEventWriteTransfer(h, &d203, &request->ActivityId, nullptr, 2, rd);

    /* Format raw response headers ending in \r\n\r\n for event 211 (EV_RESPONSE_HEADERS). */
    AcquireSRWLockShared(&request->Lock);
    SIZE_T needed = (request->StatusLine ? strlen(request->StatusLine) : 15) + 4;
    for (DWORD i = 0; i < request->Response.Count; i++)
        needed += strlen(request->Response.Items[i].Name) + 2 + strlen(request->Response.Items[i].Value) + 2;
    char *raw = InetAlloc((DWORD)needed + 4);
    if (raw) {
        char *p = raw;
        const char *sl = request->StatusLine ? request->StatusLine : "HTTP/1.1 200 OK";
        SIZE_T n = strlen(sl);
        memcpy(p, sl, n);
        p += n;
        *p++ = '\r';
        *p++ = '\n';
        for (DWORD i = 0; i < request->Response.Count; i++) {
            const char *nm = request->Response.Items[i].Name;
            const char *val = request->Response.Items[i].Value;
            SIZE_T nn = strlen(nm), vn = strlen(val);
            memcpy(p, nm, nn);
            p += nn;
            *p++ = ':';
            *p++ = ' ';
            memcpy(p, val, vn);
            p += vn;
            *p++ = '\r';
            *p++ = '\n';
        }
        *p++ = '\r';
        *p++ = '\n';
        *p = 0;
        ReleaseSRWLockShared(&request->Lock);
        INET_ETW_DATA hd = {(ULONG_PTR)raw, (ULONG)(p - raw) + 1, 0};
        emit_event(&request->ActivityId, 211, 1, &hd);
        InetFree(raw);
    } else {
        ReleaseSRWLockShared(&request->Lock);
    }
}

void InetEtwRedirect(INET_OBJECT *request, LPCWSTR url)
{
    if (!request || !url)
        return;
    ULONGLONG h = etw_handle();
    if (!h)
        return;
    INET_ETW_DESC d1049 = {1049, 0, 0, 4, 0, 0, 0x200};
    if (!EtwEventEnabled(h, &d1049))
        return;
    char *narrow = InetNarrow(url, -1);
    if (narrow) {
        INET_ETW_DATA rd = {(ULONG_PTR)narrow, (ULONG)strlen(narrow) + 1, 0};
        EtwEventWriteTransfer(h, &d1049, &request->ActivityId, nullptr, 1, &rd);
        InetFree(narrow);
    }
}

void InetEtwHandleClosed(INET_OBJECT *request)
{
    if (!request)
        return;
    UINT64 h = (UINT64)(ULONG_PTR)request->Handle;
    INET_ETW_DATA cd = {(ULONG_PTR)&h, sizeof(h), 0};
    emit_event(&request->ActivityId, 105, 1, &cd);
}
