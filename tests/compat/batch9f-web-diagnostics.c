#define ROAPI DECLSPEC_IMPORT
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/wgc.h>
#include <mime/win32/wininet.h>
#include <mime/win32/winsock2.h>

DECLSPEC_IMPORT ULONGLONG WINAPI GetTickCount64(void);
DECLSPEC_IMPORT HRESULT WINAPI CoInitializeEx(PVOID, DWORD);
DECLSPEC_IMPORT void WINAPI CoUninitialize(void);
DECLSPEC_IMPORT HRESULT WINAPI CoWaitForMultipleHandles(DWORD, DWORD, ULONG, const HANDLE *, DWORD *);
DECLSPEC_IMPORT HRESULT WINAPI CoMarshalInterThreadInterfaceInStream(REFIID, IUnknown *, void **);
DECLSPEC_IMPORT HRESULT WINAPI CoGetInterfaceAndReleaseStream(void *, REFIID, void **);

#define SLOT(obj, idx, fn) ((fn)(*(void ***)(obj))[(idx)])

static const GUID IID_IUnknown_ = {0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID IID_IProcessDiagnosticInfoStatics = {0x2F41B260, 0xB49F, 0x428C, {0xAA, 0x0E, 0x84, 0x74, 0x4F, 0x49, 0xCA, 0x95}};
static const GUID IID_IHttpDiagnosticProviderStatics = {0x5B824EC1, 0x6A6C, 0x47CC, {0xAF, 0xEC, 0x1E, 0x86, 0xBC, 0x26, 0x05, 0x3B}};
static const GUID IID_IHttpDiagnosticProvider = {0xBD811501, 0xA056, 0x4D39, {0xB1, 0x74, 0x83, 0x3B, 0x7B, 0x03, 0xB0, 0x2C}};
static const GUID IID_SentHandler = {0xF8E10321, 0x47BD, 0x526A, {0xA9, 0xB2, 0x3B, 0xF1, 0x2F, 0x72, 0x5F, 0x8B}};
static const GUID IID_ReceivedHandler = {0x2EEF1846, 0x8176, 0x52AF, {0x8D, 0x2B, 0xE0, 0xC9, 0x32, 0x51, 0x2E, 0x9F}};
static const GUID IID_CompletedHandler = {0x2281AD23, 0x9C8D, 0x5D82, {0x9B, 0x20, 0xBC, 0xF1, 0x57, 0xB0, 0x4F, 0xD9}};

static unsigned g_failures;
static void check(BOOL ok, const char *msg)
{
    char line[320];
    int n = _snprintf(line, sizeof(line), "%s %s\r\n", ok ? "PASS" : "FAIL", msg);
    if (n > 0)
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, (DWORD)n, nullptr, nullptr);
    if (!ok)
        g_failures++;
}

static HSTRING make_ref(PCWSTR s, HSTRING_HEADER *hdr)
{
    HSTRING h = nullptr;
    WindowsCreateStringReference(s, (UINT32)lstrlenW(s), hdr, &h);
    return h;
}

/* ---- Generic TypedEventHandler ---- */
typedef struct HANDLER HANDLER;
typedef void (*HANDLER_FN)(HANDLER *h, void *sender, void *args);

struct HANDLER {
    const void *const *lpVtbl;
    volatile LONG Refs;
    GUID Iid;
    HANDLER_FN Fn;
    void *Ctx;
};

static HRESULT STDMETHODCALLTYPE h_qi(void *This, REFIID riid, void **out)
{
    HANDLER *h = This;
    if (!memcmp(riid, &IID_IUnknown_, 16) || !memcmp(riid, &h->Iid, 16)) {
        InterlockedIncrement(&h->Refs);
        *out = This;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE h_addref(void *This) { return InterlockedIncrement(&((HANDLER *)This)->Refs); }
static ULONG STDMETHODCALLTYPE h_release(void *This)
{
    HANDLER *h = This;
    ULONG n = InterlockedDecrement(&h->Refs);
    if (!n)
        HeapFree(GetProcessHeap(), 0, h);
    return n;
}
static HRESULT STDMETHODCALLTYPE h_invoke(void *This, void *sender, void *args)
{
    HANDLER *h = This;
    h->Fn(h, sender, args);
    return S_OK;
}
static const void *const g_h_vtbl[] = {h_qi, h_addref, h_release, h_invoke};

static HANDLER *new_handler(const GUID *iid, HANDLER_FN fn, void *ctx)
{
    HANDLER *h = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*h));
    h->lpVtbl = g_h_vtbl;
    h->Refs = 1;
    h->Iid = *iid;
    h->Fn = fn;
    h->Ctx = ctx;
    return h;
}

/* ---- State recorded by callbacks ---- */
typedef struct DIAG_STATE {
    HANDLE DoneEv;
    volatile LONG SentCount;
    volatile LONG RecvCount;
    volatile LONG CompCount;
    volatile LONG SawEchoSent;
    volatile LONG SawRedirSent;
    volatile LONG SawStatus200;
    volatile LONG SawStatus302;
    volatile LONG SawCompUri;
    volatile DWORD ExpectedTid;
    volatile LONG WrongTid;
    volatile LONG TargetCompleted;
} DIAG_STATE;

static void on_sent(HANDLER *h, void *sender, void *args)
{
    (void)sender;
    DIAG_STATE *st = h->Ctx;
    if (st->ExpectedTid && GetCurrentThreadId() != st->ExpectedTid)
        InterlockedIncrement(&st->WrongTid);
    InterlockedIncrement(&st->SentCount);

    /* args slot 8 = get_Message (IHttpRequestMessage) */
    void *msg = nullptr;
    if (SUCCEEDED(SLOT(args, 8, HRESULT(STDMETHODCALLTYPE *)(void *, void **))(args, &msg)) && msg) {
        /* IHttpRequestMessage: slot 6=get_Content, 8=get_Headers, 9=get_Method, 12=get_RequestUri */
        void *uri = nullptr;
        if (SUCCEEDED(SLOT(msg, 12, HRESULT(STDMETHODCALLTYPE *)(void *, void **))(msg, &uri)) && uri) {
            /* IUriRuntimeClass: slot 6 = get_AbsoluteUri */
            HSTRING hs = nullptr;
            if (SUCCEEDED(SLOT(uri, 6, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING *))(uri, &hs)) && hs) {
                PCWSTR raw = WindowsGetStringRawBuffer(hs, nullptr);
                if (raw && wcsstr(raw, L"/echo"))
                    InterlockedIncrement(&st->SawEchoSent);
                if (raw && wcsstr(raw, L"/redirect"))
                    InterlockedIncrement(&st->SawRedirSent);
                WindowsDeleteString(hs);
            }
            SLOT(uri, 2, ULONG(STDMETHODCALLTYPE *)(void *))(uri);
        }
        SLOT(msg, 2, ULONG(STDMETHODCALLTYPE *)(void *))(msg);
    }
}

static void on_recv(HANDLER *h, void *sender, void *args)
{
    (void)sender;
    DIAG_STATE *st = h->Ctx;
    if (st->ExpectedTid && GetCurrentThreadId() != st->ExpectedTid)
        InterlockedIncrement(&st->WrongTid);
    InterlockedIncrement(&st->RecvCount);

    /* args slot 8 = get_Message (IHttpResponseMessage) */
    void *msg = nullptr;
    if (SUCCEEDED(SLOT(args, 8, HRESULT(STDMETHODCALLTYPE *)(void *, void **))(args, &msg)) && msg) {
        /* IHttpResponseMessage: slot 16 = get_StatusCode */
        INT32 code = 0;
        if (SUCCEEDED(SLOT(msg, 16, HRESULT(STDMETHODCALLTYPE *)(void *, INT32 *))(msg, &code))) {
            if (code == 200)
                InterlockedIncrement(&st->SawStatus200);
            else if (code == 302)
                InterlockedIncrement(&st->SawStatus302);
        }
        SLOT(msg, 2, ULONG(STDMETHODCALLTYPE *)(void *))(msg);
    }
}

static void on_comp(HANDLER *h, void *sender, void *args)
{
    (void)sender;
    DIAG_STATE *st = h->Ctx;
    if (st->ExpectedTid && GetCurrentThreadId() != st->ExpectedTid)
        InterlockedIncrement(&st->WrongTid);

    /* args slot 8 = get_RequestedUri */
    void *uri = nullptr;
    if (SUCCEEDED(SLOT(args, 8, HRESULT(STDMETHODCALLTYPE *)(void *, void **))(args, &uri)) && uri) {
        HSTRING hs = nullptr;
        if (SUCCEEDED(SLOT(uri, 6, HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING *))(uri, &hs)) && hs) {
            PCWSTR raw = WindowsGetStringRawBuffer(hs, nullptr);
            if (raw && (wcsstr(raw, L"/echo") || wcsstr(raw, L"/redirect")))
                InterlockedIncrement(&st->SawCompUri);
            WindowsDeleteString(hs);
        }
        SLOT(uri, 2, ULONG(STDMETHODCALLTYPE *)(void *))(uri);
    }
    LONG n = InterlockedIncrement(&st->CompCount);
    if (n >= st->TargetCompleted)
        SetEvent(st->DoneEv);
}

static volatile LONG g_srv_stop;
static SOCKET g_srv_listen = INVALID_SOCKET;
static USHORT g_srv_port;

static DWORD WINAPI http_server_thread(PVOID arg)
{
    (void)arg;
    while (!g_srv_stop) {
        SOCKET c = accept(g_srv_listen, nullptr, nullptr);
        if (c == INVALID_SOCKET)
            break;
        char req[2048];
        int n = recv(c, req, sizeof(req) - 1, 0);
        if (n > 0) {
            req[n] = 0;
            const char *resp;
            if (strstr(req, "GET /redirect "))
                resp = "HTTP/1.1 302 Found\r\nLocation: /echo\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            else
                resp = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 4\r\nConnection: close\r\n\r\npong";
            send(c, resp, (int)strlen(resp), 0);
        }
        closesocket(c);
    }
    return 0;
}

static HANDLE start_local_http(void)
{
    WSADATA wd;
    if (WSAStartup(0x0202, &wd) != 0)
        return nullptr;
    g_srv_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_srv_listen == INVALID_SOCKET)
        return nullptr;
    struct sockaddr_in sa = {};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(0x7F000001u);
    sa.sin_port = 0;
    if (bind(g_srv_listen, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(g_srv_listen, 16) != 0) {
        closesocket(g_srv_listen);
        g_srv_listen = INVALID_SOCKET;
        return nullptr;
    }
    int slen = sizeof(sa);
    getsockname(g_srv_listen, (struct sockaddr *)&sa, &slen);
    g_srv_port = ntohs(sa.sin_port);
    return CreateThread(nullptr, 0, http_server_thread, nullptr, 0, nullptr);
}

static BOOL do_wininet_get(LPCWSTR path)
{
    HINTERNET hNet = InternetOpenW(L"MimeWebDiagTest/1.0", INTERNET_OPEN_TYPE_DIRECT, nullptr, nullptr, 0);
    if (!hNet)
        return FALSE;
    HINTERNET hConn = InternetConnectW(hNet, L"127.0.0.1", g_srv_port, nullptr, nullptr, INTERNET_SERVICE_HTTP, 0, 0);
    if (!hConn) {
        InternetCloseHandle(hNet);
        return FALSE;
    }
    HINTERNET hReq = HttpOpenRequestW(hConn, L"GET", path, nullptr, nullptr, nullptr,
                                      INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0);
    if (!hReq) {
        InternetCloseHandle(hConn);
        InternetCloseHandle(hNet);
        return FALSE;
    }
    BOOL ok = HttpSendRequestW(hReq, nullptr, 0, nullptr, 0);
    if (ok) {
        BYTE buf[512];
        DWORD got = 0;
        while (InternetReadFile(hReq, buf, sizeof(buf), &got) && got) {}
    }
    InternetCloseHandle(hReq);
    InternetCloseHandle(hConn);
    InternetCloseHandle(hNet);
    return ok;
}

/* ---- STA thread test for 6e1876dd (agile proxy marshaling of statics + handlers) ---- */
typedef struct STA_CTX {
    void *StaticsStream;
    void *ProcInfo;
    HANDLE ReadyEv;
    HANDLE TriggerEv;
    BOOL MarshalOk;
    BOOL EventsOk;
    BOOL SameStaTid;
} STA_CTX;

static DWORD WINAPI sta_worker(PVOID arg)
{
    STA_CTX *ctx = arg;
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
        return 1;
    DWORD sta_tid = GetCurrentThreadId();

    /* Unmarshal IHttpDiagnosticProviderStatics across MTA -> STA using 6e1876dd proxy/stub! */
    void *statics = nullptr;
    HRESULT hr = CoGetInterfaceAndReleaseStream(ctx->StaticsStream, &IID_IHttpDiagnosticProviderStatics, &statics);
    ctx->StaticsStream = nullptr;
    void *prov = nullptr;
    if (SUCCEEDED(hr) && statics) {
        hr = SLOT(statics, 6, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(statics, ctx->ProcInfo, &prov);
        ctx->MarshalOk = SUCCEEDED(hr) && prov != nullptr;
    }

    if (ctx->MarshalOk) {
        DIAG_STATE st = {};
        st.DoneEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        st.ExpectedTid = sta_tid;
        st.TargetCompleted = 1;

        HANDLER *hs = new_handler(&IID_SentHandler, on_sent, &st);
        HANDLER *hr_h = new_handler(&IID_ReceivedHandler, on_recv, &st);
        HANDLER *hc = new_handler(&IID_CompletedHandler, on_comp, &st);
        INT64 t1 = 0, t2 = 0, t3 = 0;
        SLOT(prov, 8, HRESULT(STDMETHODCALLTYPE *)(void *, void *, INT64 *))(prov, hs, &t1);
        SLOT(prov, 10, HRESULT(STDMETHODCALLTYPE *)(void *, void *, INT64 *))(prov, hr_h, &t2);
        SLOT(prov, 12, HRESULT(STDMETHODCALLTYPE *)(void *, void *, INT64 *))(prov, hc, &t3);
        SLOT(prov, 6, HRESULT(STDMETHODCALLTYPE *)(void *))(prov); /* Start */
        Sleep(80);
        SetEvent(ctx->ReadyEv);

        /* Wait while COM dispatches calls addressed to this apartment. */
        DWORD index;
        CoWaitForMultipleHandles(0, 5000, 1, &st.DoneEv, &index);
        SLOT(prov, 7, HRESULT(STDMETHODCALLTYPE *)(void *))(prov); /* Stop */
        SLOT(prov, 9, HRESULT(STDMETHODCALLTYPE *)(void *, INT64))(prov, t1);
        SLOT(prov, 11, HRESULT(STDMETHODCALLTYPE *)(void *, INT64))(prov, t2);
        SLOT(prov, 13, HRESULT(STDMETHODCALLTYPE *)(void *, INT64))(prov, t3);
        ctx->EventsOk = st.SentCount >= 1 && st.RecvCount >= 1 && st.CompCount >= 1 && st.SawEchoSent >= 1;
        ctx->SameStaTid = (st.WrongTid == 0) && ctx->EventsOk;
        h_release(hs);
        h_release(hr_h);
        h_release(hc);
        CloseHandle(st.DoneEv);
        SLOT(prov, 2, ULONG(STDMETHODCALLTYPE *)(void *))(prov);
    } else {
        SetEvent(ctx->ReadyEv);
    }
    if (statics)
        SLOT(statics, 2, ULONG(STDMETHODCALLTYPE *)(void *))(statics);
    CoUninitialize();
    return 0;
}

void mainCRTStartup(void)
{
    HANDLE srv_th = start_local_http();
    check(srv_th != nullptr && g_srv_port != 0, "start local loopback HTTP server");
    check(SUCCEEDED(RoInitialize(1)), "RoInitialize MTA");

    /* Obtain current ProcessDiagnosticInfo */
    HSTRING_HEADER hdr1;
    void *proc_statics = nullptr;
    HRESULT hr = RoGetActivationFactory(make_ref(L"Windows.System.Diagnostics.ProcessDiagnosticInfo", &hdr1),
                                        &IID_IProcessDiagnosticInfoStatics, &proc_statics);
    check(SUCCEEDED(hr) && proc_statics != nullptr, "dbbd4279 get ProcessDiagnosticInfoStatics");

    void *proc_info = nullptr;
    if (proc_statics) {
        /* IProcessDiagnosticInfoStatics: slot 6 = GetForProcesses, slot 7 = GetForCurrentProcess */
        hr = SLOT(proc_statics, 7, HRESULT(STDMETHODCALLTYPE *)(void *, void **))(proc_statics, &proc_info);
    }
    check(SUCCEEDED(hr) && proc_info != nullptr, "dbbd4279 GetForCurrentProcess");

    /* Activate HttpDiagnosticProviderStatics */
    HSTRING_HEADER hdr2;
    void *diag_statics = nullptr;
    hr = RoGetActivationFactory(make_ref(L"Windows.Web.Http.Diagnostics.HttpDiagnosticProvider", &hdr2),
                                &IID_IHttpDiagnosticProviderStatics, &diag_statics);
    check(SUCCEEDED(hr) && diag_statics != nullptr, "dbbd4279 get HttpDiagnosticProviderStatics");

    void *prov = nullptr;
    if (diag_statics && proc_info)
        hr = SLOT(diag_statics, 6, HRESULT(STDMETHODCALLTYPE *)(void *, void *, void **))(diag_statics, proc_info, &prov);
    check(SUCCEEDED(hr) && prov != nullptr, "dbbd4279 CreateFromProcessDiagnosticInfo");

    if (prov) {
        DIAG_STATE st = {};
        st.DoneEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        st.TargetCompleted = 3; /* 1 from /echo + 2 from /redirect -> /echo */

        HANDLER *hs = new_handler(&IID_SentHandler, on_sent, &st);
        HANDLER *hr_h = new_handler(&IID_ReceivedHandler, on_recv, &st);
        HANDLER *hc = new_handler(&IID_CompletedHandler, on_comp, &st);
        INT64 t1 = 0, t2 = 0, t3 = 0;
        check(SUCCEEDED(SLOT(prov, 8, HRESULT(STDMETHODCALLTYPE *)(void *, void *, INT64 *))(prov, hs, &t1)) && t1,
              "dbbd4279 add_RequestSent");
        check(SUCCEEDED(SLOT(prov, 10, HRESULT(STDMETHODCALLTYPE *)(void *, void *, INT64 *))(prov, hr_h, &t2)) && t2,
              "dbbd4279 add_ResponseReceived");
        check(SUCCEEDED(SLOT(prov, 12, HRESULT(STDMETHODCALLTYPE *)(void *, void *, INT64 *))(prov, hc, &t3)) && t3,
              "dbbd4279 add_RequestResponseCompleted");

        check(SUCCEEDED(SLOT(prov, 6, HRESULT(STDMETHODCALLTYPE *)(void *))(prov)), "dbbd4279 provider Start");
        Sleep(100);

        check(do_wininet_get(L"/echo"), "dbbd4279 WinINet GET /echo");
        check(do_wininet_get(L"/redirect"), "dbbd4279 WinINet GET /redirect (302->200)");

        WaitForSingleObject(st.DoneEv, 5000);
        check(st.SentCount >= 2 && st.SawEchoSent >= 1 && st.SawRedirSent >= 1,
              "dbbd4279 RequestSent observed real WinINet /echo and /redirect");
        check(st.RecvCount >= 2 && st.SawStatus200 >= 1 && st.SawStatus302 >= 1,
              "dbbd4279 ResponseReceived observed HTTP 200 and 302");
        check(st.CompCount >= 2 && st.SawCompUri >= 2,
              "dbbd4279 RequestResponseCompleted observed completed URIs");

        check(SUCCEEDED(SLOT(prov, 7, HRESULT(STDMETHODCALLTYPE *)(void *))(prov)), "dbbd4279 provider Stop");
        LONG before_stop_sent = st.SentCount;
        do_wininet_get(L"/echo");
        Sleep(150);
        check(st.SentCount == before_stop_sent, "dbbd4279 no events raised after Stop");

        SLOT(prov, 9, HRESULT(STDMETHODCALLTYPE *)(void *, INT64))(prov, t1);
        SLOT(prov, 11, HRESULT(STDMETHODCALLTYPE *)(void *, INT64))(prov, t2);
        SLOT(prov, 13, HRESULT(STDMETHODCALLTYPE *)(void *, INT64))(prov, t3);
        h_release(hs);
        h_release(hr_h);
        h_release(hc);
        CloseHandle(st.DoneEv);
        SLOT(prov, 2, ULONG(STDMETHODCALLTYPE *)(void *))(prov);
    }

    /* 6e1876dd: MTA -> STA marshaling of IHttpDiagnosticProviderStatics + STA-bound agile handler */
    if (diag_statics && proc_info) {
        STA_CTX sctx = {};
        sctx.ProcInfo = proc_info;
        sctx.ReadyEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        hr = CoMarshalInterThreadInterfaceInStream(&IID_IHttpDiagnosticProviderStatics, (IUnknown *)diag_statics,
                                                   &sctx.StaticsStream);
        check(SUCCEEDED(hr) && sctx.StaticsStream != nullptr, "6e1876dd marshal IHttpDiagnosticProviderStatics to stream");
        if (SUCCEEDED(hr)) {
            HANDLE th = CreateThread(nullptr, 0, sta_worker, &sctx, 0, nullptr);
            WaitForSingleObject(sctx.ReadyEv, 5000);
            if (sctx.MarshalOk)
                do_wininet_get(L"/echo");
            WaitForSingleObject(th, 8000);
            CloseHandle(th);
            check(sctx.MarshalOk, "6e1876dd STA unmarshaled statics proxy and created provider");
            check(sctx.EventsOk, "6e1876dd STA received live WinINet Sent/Recv/Completed events");
            check(sctx.SameStaTid, "6e1876dd agile handlers dispatched back onto STA thread");
        }
        CloseHandle(sctx.ReadyEv);
    }

    if (diag_statics)
        SLOT(diag_statics, 2, ULONG(STDMETHODCALLTYPE *)(void *))(diag_statics);
    if (proc_info)
        SLOT(proc_info, 2, ULONG(STDMETHODCALLTYPE *)(void *))(proc_info);
    if (proc_statics)
        SLOT(proc_statics, 2, ULONG(STDMETHODCALLTYPE *)(void *))(proc_statics);
    RoUninitialize();
    g_srv_stop = 1;
    if (g_srv_listen != INVALID_SOCKET) {
        closesocket(g_srv_listen);
        g_srv_listen = INVALID_SOCKET;
    }
    if (srv_th) {
        WaitForSingleObject(srv_th, 2000);
        CloseHandle(srv_th);
    }

    check(!g_failures, "BATCH9F WEB DIAGNOSTICS REGRESSION PASS");
    ExitProcess(g_failures ? 1 : 0);
}
