/*
 * Self-developed Windows 11 Network List Manager COM InProcServer32 (netprofm.dll, x64 & x86).
 * Exposes CLSID_NetworkListManager with INetworkListManager, INetwork/INetwork2, IEnumNetworks,
 * INetworkConnection/INetworkConnection2/INetworkConnectionCost, IEnumNetworkConnections,
 * INetworkCostManager, IPropertyBag, and IConnectionPointContainer/IConnectionPoint event subscriptions.
 * Communicates with Mime's netprofm service (netprofmsvc.dll) over \\.\pipe\MimeNetProfM.
 */
#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>
#include <mime/win32/objbase.h>
#include <mime/win32/oleauto.h>
#include <mime/win32/ocidl.h>
#include <mime/win32/propsys.h>
#include <mime/nlm_wire.h>

/* ------------------------------------------------------------------ Public NLM GUIDs (Windows 11 netlistmgr.h) */

MIME_DEFINE_GUID(CLSID_NetworkListManager_, 0xDCB00C01, 0x570F, 0x4A9B, 0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B);
MIME_DEFINE_GUID(IID_INetworkListManager_, 0xDCB00000, 0x570F, 0x4A9B, 0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B);
MIME_DEFINE_GUID(IID_INetworkListManagerEvents_, 0xDCB00001, 0x570F, 0x4A9B, 0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72,
                 0x3B);
MIME_DEFINE_GUID(IID_INetwork_, 0xDCB00002, 0x570F, 0x4A9B, 0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B);
MIME_DEFINE_GUID(IID_INetwork2_, 0xB5550ABB, 0x3391, 0x4310, 0x80, 0x4F, 0x25, 0xDC, 0xC3, 0x25, 0xED, 0x81);
MIME_DEFINE_GUID(IID_IEnumNetworks_, 0xDCB00003, 0x570F, 0x4A9B, 0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B);
MIME_DEFINE_GUID(IID_INetworkEvents_, 0xDCB00004, 0x570F, 0x4A9B, 0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B);
MIME_DEFINE_GUID(IID_INetworkConnection_, 0xDCB00005, 0x570F, 0x4A9B, 0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B);
MIME_DEFINE_GUID(IID_INetworkConnection2_, 0x00E676ED, 0x5A35, 0x4738, 0x92, 0xEB, 0x85, 0x81, 0x73, 0x8D, 0x0F, 0x0A);
MIME_DEFINE_GUID(IID_IEnumNetworkConnections_, 0xDCB00006, 0x570F, 0x4A9B, 0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72,
                 0x3B);
MIME_DEFINE_GUID(IID_INetworkConnectionEvents_, 0xDCB00007, 0x570F, 0x4A9B, 0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72,
                 0x3B);
MIME_DEFINE_GUID(IID_INetworkCostManager_, 0xDCB00008, 0x570F, 0x4A9B, 0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72, 0x3B);
MIME_DEFINE_GUID(IID_INetworkCostManagerEvents_, 0xDCB00009, 0x570F, 0x4A9B, 0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72,
                 0x3B);
MIME_DEFINE_GUID(IID_INetworkConnectionCost_, 0xDCB0000A, 0x570F, 0x4A9B, 0x8D, 0x69, 0x19, 0x9F, 0xDB, 0xA5, 0x72,
                 0x3B);
MIME_DEFINE_GUID(IID_IPropertyBag_, 0x55272A00, 0x42CB, 0x11CE, 0x81, 0x35, 0x00, 0xAA, 0x00, 0x4B, 0xB8, 0x51);

typedef struct NLM_DATAPLAN_STATUS {
    GUID InterfaceGuid;
    struct {
        DWORD UsageInMegabytes;
        FILETIME LastSyncTime;
    } UsageData;
    DWORD DataLimitInMegabytes;
    DWORD InboundBandwidthInKbps;
    DWORD OutboundBandwidthInKbps;
    FILETIME NextBillingCycle;
    DWORD MaxTransferSizeInMegabytes;
    DWORD Reserved;
} NLM_DATAPLAN_STATUS;

static LONG g_module_locks;

static void *nlm_alloc(SIZE_T sz)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sz ? sz : 1);
}

static void nlm_free(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

static void wire_to_guid(const MIME_NLM_GUID *w, GUID *g)
{
    g->Data1 = w->Data1;
    g->Data2 = w->Data2;
    g->Data3 = w->Data3;
    memcpy(g->Data4, w->Data4, 8);
}

static void guid_to_wire(const GUID *g, MIME_NLM_GUID *w)
{
    w->Data1 = g->Data1;
    w->Data2 = g->Data2;
    w->Data3 = g->Data3;
    memcpy(w->Data4, g->Data4, 8);
}

static BOOL wire_guid_eq(const MIME_NLM_GUID *a, const MIME_NLM_GUID *b)
{
    return memcmp(a, b, sizeof(*a)) == 0;
}

static BOOL u16_eq(const uint16_t *a, const uint16_t *b)
{
    for (size_t i = 0; i < MIME_NLM_STR_MAX; i++) {
        if (a[i] != b[i])
            return FALSE;
        if (!a[i])
            return TRUE;
    }
    return TRUE;
}

/* ------------------------------------------------------------------ IPC Client to netprofm Service */

static BOOL read_exact(HANDLE h, void *buf, DWORD need)
{
    BYTE *p = (BYTE *)buf;
    DWORD done = 0;
    while (done < need) {
        DWORD got = 0;
        if (!ReadFile(h, p + done, need - done, &got, nullptr) || !got)
            return FALSE;
        done += got;
    }
    return TRUE;
}

static BOOL write_exact(HANDLE h, const void *buf, DWORD need)
{
    const BYTE *p = (const BYTE *)buf;
    DWORD done = 0;
    while (done < need) {
        DWORD put = 0;
        if (!WriteFile(h, p + done, need - done, &put, nullptr) || !put)
            return FALSE;
        done += put;
    }
    return TRUE;
}

static HRESULT ensure_service_running(void)
{
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm)
        return HRESULT_FROM_WIN32(GetLastError());
    SC_HANDLE svc = OpenServiceW(scm, L"netprofm", SERVICE_QUERY_STATUS | SERVICE_START);
    if (!svc) {
        DWORD err = GetLastError();
        CloseServiceHandle(scm);
        return HRESULT_FROM_WIN32(err);
    }

    SERVICE_STATUS st = {};
    HRESULT hr = S_OK;
    if (!QueryServiceStatus(svc, &st)) {
        hr = HRESULT_FROM_WIN32(GetLastError());
    } else if (st.dwCurrentState != SERVICE_RUNNING) {
        if (st.dwCurrentState == SERVICE_STOPPED) {
            if (!StartServiceW(svc, 0, nullptr)) {
                DWORD err = GetLastError();
                if (err != ERROR_SERVICE_ALREADY_RUNNING)
                    hr = HRESULT_FROM_WIN32(err);
            }
        }
        if (SUCCEEDED(hr)) {
            ULONGLONG deadline = GetTickCount64() + 5000;
            while (GetTickCount64() < deadline) {
                if (QueryServiceStatus(svc, &st) && st.dwCurrentState == SERVICE_RUNNING)
                    break;
                Sleep(25);
            }
            if (st.dwCurrentState != SERVICE_RUNNING)
                hr = HRESULT_FROM_WIN32(ERROR_SERVICE_REQUEST_TIMEOUT);
        }
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return hr;
}

static HRESULT open_service_pipe(HANDLE *out)
{
    *out = INVALID_HANDLE_VALUE;
    BOOL started = FALSE;
    for (int attempt = 0; attempt < 12; attempt++) {
        HANDLE h = CreateFileW(MIME_NLM_PIPE_NAME_W, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            *out = h;
            return S_OK;
        }
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(MIME_NLM_PIPE_NAME_W, 250);
            continue;
        }
        if (!started && (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)) {
            started = TRUE;
            HRESULT hr = ensure_service_running();
            if (FAILED(hr))
                return hr;
            for (int w = 0; w < 40; w++) {
                h = CreateFileW(MIME_NLM_PIPE_NAME_W, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0,
                                nullptr);
                if (h != INVALID_HANDLE_VALUE) {
                    *out = h;
                    return S_OK;
                }
                if (GetLastError() == ERROR_PIPE_BUSY)
                    WaitNamedPipeW(MIME_NLM_PIPE_NAME_W, 100);
                else
                    Sleep(25);
            }
            return HRESULT_FROM_WIN32(GetLastError());
        }
        if (started && (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)) {
            Sleep(25);
            continue;
        }
        return HRESULT_FROM_WIN32(err);
    }
    return HRESULT_FROM_WIN32(ERROR_SEM_TIMEOUT);
}

static HRESULT call_service(const MIME_NLM_REQ *req, MIME_NLM_RESP *resp)
{
    HANDLE pipe = INVALID_HANDLE_VALUE;
    HRESULT hr = open_service_pipe(&pipe);
    if (FAILED(hr))
        return hr;
    BOOL ok = write_exact(pipe, req, sizeof(*req)) && read_exact(pipe, resp, sizeof(*resp));
    DWORD err = ok ? 0 : GetLastError();
    CloseHandle(pipe);
    if (!ok)
        return HRESULT_FROM_WIN32(err ? err : ERROR_BROKEN_PIPE);
    if (!MimeNlmValidateResp(resp, sizeof(*resp)))
        return E_UNEXPECTED;
    return resp->hr;
}

static HRESULT query_snapshot(MIME_NLM_RESP *resp)
{
    MIME_NLM_REQ req;
    memset(&req, 0, sizeof(req));
    req.magic = MIME_NLM_WIRE_MAGIC;
    req.version = MIME_NLM_WIRE_VERSION;
    req.op = MIME_NLM_OP_QUERY_SNAPSHOT;
    return call_service(&req, resp);
}

/* ------------------------------------------------------------------ Shared IDispatch stubs */

static HRESULT STDMETHODCALLTYPE disp_type_count(void *self, UINT *pctinfo)
{
    (void)self;
    if (!pctinfo)
        return E_POINTER;
    *pctinfo = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE disp_type_info(void *self, UINT idx, LCID lcid, void **out)
{
    (void)self;
    (void)idx;
    (void)lcid;
    if (!out)
        return E_POINTER;
    *out = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE disp_ids(void *self, REFIID riid, LPOLESTR *names, UINT count, LCID lcid, DISPID *ids)
{
    (void)self;
    (void)riid;
    (void)names;
    (void)count;
    (void)lcid;
    (void)ids;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE disp_invoke(void *self, DISPID id, REFIID riid, LCID lcid, WORD flags, DISPPARAMS *dp,
                                             VARIANT *res, EXCEPINFO *ei, UINT *err)
{
    (void)self;
    (void)id;
    (void)riid;
    (void)lcid;
    (void)flags;
    (void)dp;
    (void)res;
    (void)ei;
    (void)err;
    return E_NOTIMPL;
}

/* ------------------------------------------------------------------ Forward declarations */

typedef struct NLM_NETWORK NLM_NETWORK;
typedef struct NLM_CONNECTION NLM_CONNECTION;
typedef struct NLM_ENUM_NETS NLM_ENUM_NETS;
typedef struct NLM_ENUM_CONNS NLM_ENUM_CONNS;
typedef struct NLM_MANAGER NLM_MANAGER;

static NLM_NETWORK *network_create(const MIME_NLM_WIRE_NET *data);
static NLM_CONNECTION *connection_create(const MIME_NLM_WIRE_CONN *data);
static NLM_ENUM_CONNS *enum_conns_create(const MIME_NLM_WIRE_CONN *items, uint32_t count, uint32_t at);
static NLM_ENUM_NETS *enum_nets_create(const MIME_NLM_WIRE_NET *items, uint32_t count, uint32_t at);

/* ------------------------------------------------------------------ IPropertyBag helper for Network / Connection */

static HRESULT read_connectivity_bag(uint32_t conn, uint32_t v4_probe, uint32_t v6_probe, LPCOLESTR prop_name,
                                     VARIANT *var)
{
    if (!prop_name || !var)
        return E_POINTER;
    DWORD flags = 0;
    if (!_wcsicmp(prop_name, L"NA_InternetConnectivityV4")) {
        if (v4_probe == MIME_NLM_PROBE_CAPTIVE)
            flags |= MIME_NLM_INET_WEBHIJACK;
        (void)conn;
    } else if (!_wcsicmp(prop_name, L"NA_InternetConnectivityV6")) {
        if (v6_probe == MIME_NLM_PROBE_CAPTIVE)
            flags |= MIME_NLM_INET_WEBHIJACK;
    } else {
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }
    var->vt = VT_UI4;
    var->ulVal = flags;
    return S_OK;
}

/* ------------------------------------------------------------------ INetworkConnection / INetworkConnection2 */

struct NLM_CONNECTION {
    const void *const *vtbl;
    const void *const *cost_vtbl;
    const void *const *bag_vtbl;
    LONG refs;
    MIME_NLM_WIRE_CONN data;
};

static NLM_CONNECTION *conn_from_cost(void *p)
{
    return (NLM_CONNECTION *)((BYTE *)p - offsetof(NLM_CONNECTION, cost_vtbl));
}

static NLM_CONNECTION *conn_from_bag(void *p)
{
    return (NLM_CONNECTION *)((BYTE *)p - offsetof(NLM_CONNECTION, bag_vtbl));
}

static HRESULT conn_refresh(NLM_CONNECTION *c)
{
    MIME_NLM_RESP *resp = nlm_alloc(sizeof(*resp));
    if (!resp)
        return E_OUTOFMEMORY;
    HRESULT hr = query_snapshot(resp);
    if (SUCCEEDED(hr)) {
        BOOL found = FALSE;
        for (uint32_t i = 0; i < resp->conn_count; i++) {
            if (wire_guid_eq(&resp->conns[i].connection_id, &c->data.connection_id)) {
                c->data = resp->conns[i];
                found = TRUE;
                break;
            }
        }
        if (!found) {
            c->data.connected = 0;
            c->data.connectivity = MIME_NLM_CONN_DISCONNECTED;
            c->data.cost = MIME_NLM_COST_UNKNOWN;
        }
    }
    nlm_free(resp);
    return hr;
}

static HRESULT STDMETHODCALLTYPE conn_qi(NLM_CONNECTION *c, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!iid)
        return E_INVALIDARG;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IDispatch) ||
        IsEqualGUID(iid, &IID_INetworkConnection_) || IsEqualGUID(iid, &IID_INetworkConnection2_)) {
        InterlockedIncrement(&c->refs);
        *out = c;
        return S_OK;
    }
    if (IsEqualGUID(iid, &IID_INetworkConnectionCost_)) {
        InterlockedIncrement(&c->refs);
        *out = &c->cost_vtbl;
        return S_OK;
    }
    if (IsEqualGUID(iid, &IID_IPropertyBag_)) {
        InterlockedIncrement(&c->refs);
        *out = &c->bag_vtbl;
        return S_OK;
    }
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE conn_addref(NLM_CONNECTION *c)
{
    return (ULONG)InterlockedIncrement(&c->refs);
}

static ULONG STDMETHODCALLTYPE conn_release(NLM_CONNECTION *c)
{
    LONG r = InterlockedDecrement(&c->refs);
    if (!r) {
        nlm_free(c);
        InterlockedDecrement(&g_module_locks);
    }
    return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE conn_get_network(NLM_CONNECTION *c, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    MIME_NLM_RESP *resp = nlm_alloc(sizeof(*resp));
    if (!resp)
        return E_OUTOFMEMORY;
    HRESULT hr = query_snapshot(resp);
    if (SUCCEEDED(hr)) {
        hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        for (uint32_t i = 0; i < resp->net_count; i++) {
            if (wire_guid_eq(&resp->nets[i].network_id, &c->data.network_id)) {
                NLM_NETWORK *net = network_create(&resp->nets[i]);
                if (!net) {
                    hr = E_OUTOFMEMORY;
                } else {
                    *out = net;
                    hr = S_OK;
                }
                break;
            }
        }
    }
    nlm_free(resp);
    return hr;
}

static HRESULT STDMETHODCALLTYPE conn_is_internet(NLM_CONNECTION *c, VARIANT_BOOL *out)
{
    if (!out)
        return E_POINTER;
    HRESULT hr = conn_refresh(c);
    if (FAILED(hr))
        return hr;
    *out = (c->data.connectivity & MIME_NLM_CONN_INTERNET_MASK) ? VARIANT_TRUE : VARIANT_FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE conn_is_connected(NLM_CONNECTION *c, VARIANT_BOOL *out)
{
    if (!out)
        return E_POINTER;
    HRESULT hr = conn_refresh(c);
    if (FAILED(hr))
        return hr;
    *out = c->data.connectivity ? VARIANT_TRUE : VARIANT_FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE conn_get_connectivity(NLM_CONNECTION *c, DWORD *out)
{
    if (!out)
        return E_POINTER;
    HRESULT hr = conn_refresh(c);
    if (FAILED(hr))
        return hr;
    *out = c->data.connectivity;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE conn_get_id(NLM_CONNECTION *c, GUID *out)
{
    if (!out)
        return E_POINTER;
    wire_to_guid(&c->data.connection_id, out);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE conn_get_adapter_id(NLM_CONNECTION *c, GUID *out)
{
    if (!out)
        return E_POINTER;
    wire_to_guid(&c->data.adapter_id, out);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE conn_get_domain(NLM_CONNECTION *c, DWORD *out)
{
    if (!out)
        return E_POINTER;
    *out = c->data.domain_type;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE conn2_is_domain_auth(NLM_CONNECTION *c, DWORD kind, BOOL *out)
{
    (void)c;
    (void)kind;
    if (!out)
        return E_POINTER;
    *out = FALSE;
    return S_OK;
}

static const void *const g_conn_vtbl[15] = {
    (void *)conn_qi,       (void *)conn_addref,        (void *)conn_release,      (void *)disp_type_count,
    (void *)disp_type_info, (void *)disp_ids,          (void *)disp_invoke,       (void *)conn_get_network,
    (void *)conn_is_internet, (void *)conn_is_connected, (void *)conn_get_connectivity, (void *)conn_get_id,
    (void *)conn_get_adapter_id, (void *)conn_get_domain, (void *)conn2_is_domain_auth,
};

static HRESULT STDMETHODCALLTYPE conn_cost_qi(void *p, REFIID iid, void **out)
{
    return conn_qi(conn_from_cost(p), iid, out);
}
static ULONG STDMETHODCALLTYPE conn_cost_addref(void *p) { return conn_addref(conn_from_cost(p)); }
static ULONG STDMETHODCALLTYPE conn_cost_release(void *p) { return conn_release(conn_from_cost(p)); }
static HRESULT STDMETHODCALLTYPE conn_cost_get_cost(void *p, DWORD *cost)
{
    if (!cost)
        return E_POINTER;
    NLM_CONNECTION *c = conn_from_cost(p);
    HRESULT hr = conn_refresh(c);
    if (FAILED(hr))
        return hr;
    *cost = c->data.cost;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE conn_cost_get_plan(void *p, NLM_DATAPLAN_STATUS *plan)
{
    if (!plan)
        return E_POINTER;
    NLM_CONNECTION *c = conn_from_cost(p);
    memset(plan, 0, sizeof(*plan));
    wire_to_guid(&c->data.adapter_id, &plan->InterfaceGuid);
    plan->UsageData.UsageInMegabytes = 0xFFFFFFFFu;
    plan->DataLimitInMegabytes = 0xFFFFFFFFu;
    plan->InboundBandwidthInKbps = 0xFFFFFFFFu;
    plan->OutboundBandwidthInKbps = 0xFFFFFFFFu;
    plan->MaxTransferSizeInMegabytes = 0xFFFFFFFFu;
    return S_OK;
}
static const void *const g_conn_cost_vtbl[5] = {
    (void *)conn_cost_qi, (void *)conn_cost_addref, (void *)conn_cost_release, (void *)conn_cost_get_cost,
    (void *)conn_cost_get_plan,
};

static HRESULT STDMETHODCALLTYPE conn_bag_qi(void *p, REFIID iid, void **out)
{
    return conn_qi(conn_from_bag(p), iid, out);
}
static ULONG STDMETHODCALLTYPE conn_bag_addref(void *p) { return conn_addref(conn_from_bag(p)); }
static ULONG STDMETHODCALLTYPE conn_bag_release(void *p) { return conn_release(conn_from_bag(p)); }
static HRESULT STDMETHODCALLTYPE conn_bag_read(void *p, LPCOLESTR name, VARIANT *var, void *errlog)
{
    (void)errlog;
    NLM_CONNECTION *c = conn_from_bag(p);
    HRESULT hr = conn_refresh(c);
    if (FAILED(hr))
        return hr;
    return read_connectivity_bag(c->data.connectivity, c->data.v4_probe, c->data.v6_probe, name, var);
}
static HRESULT STDMETHODCALLTYPE conn_bag_write(void *p, LPCOLESTR name, VARIANT *var)
{
    (void)p;
    (void)name;
    (void)var;
    return E_ACCESSDENIED;
}
static const void *const g_conn_bag_vtbl[5] = {
    (void *)conn_bag_qi, (void *)conn_bag_addref, (void *)conn_bag_release, (void *)conn_bag_read,
    (void *)conn_bag_write,
};

static NLM_CONNECTION *connection_create(const MIME_NLM_WIRE_CONN *data)
{
    NLM_CONNECTION *c = nlm_alloc(sizeof(*c));
    if (!c)
        return nullptr;
    c->vtbl = g_conn_vtbl;
    c->cost_vtbl = g_conn_cost_vtbl;
    c->bag_vtbl = g_conn_bag_vtbl;
    c->refs = 1;
    c->data = *data;
    InterlockedIncrement(&g_module_locks);
    return c;
}

/* ------------------------------------------------------------------ IEnumNetworkConnections */

struct NLM_ENUM_CONNS {
    const void *const *vtbl;
    LONG refs;
    SRWLOCK lock;
    uint32_t at;
    uint32_t count;
    MIME_NLM_WIRE_CONN items[];
};

static HRESULT STDMETHODCALLTYPE enum_conns_qi(NLM_ENUM_CONNS *e, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!iid)
        return E_INVALIDARG;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IDispatch) ||
        IsEqualGUID(iid, &IID_IEnumNetworkConnections_)) {
        InterlockedIncrement(&e->refs);
        *out = e;
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE enum_conns_addref(NLM_ENUM_CONNS *e) { return (ULONG)InterlockedIncrement(&e->refs); }
static ULONG STDMETHODCALLTYPE enum_conns_release(NLM_ENUM_CONNS *e)
{
    LONG r = InterlockedDecrement(&e->refs);
    if (!r) {
        nlm_free(e);
        InterlockedDecrement(&g_module_locks);
    }
    return (ULONG)r;
}
static HRESULT STDMETHODCALLTYPE enum_conns_newenum(NLM_ENUM_CONNS *e, void **out)
{
    (void)e;
    if (!out)
        return E_POINTER;
    *out = nullptr;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE enum_conns_next(NLM_ENUM_CONNS *e, ULONG celt, NLM_CONNECTION **rgelt, ULONG *fetched)
{
    if (!rgelt || (!fetched && celt != 1))
        return E_POINTER;
    if (fetched)
        *fetched = 0;
    for (ULONG i = 0; i < celt; i++)
        rgelt[i] = nullptr;

    AcquireSRWLockExclusive(&e->lock);
    uint32_t at = e->at;
    uint32_t avail = e->count - at;
    if (avail > celt)
        avail = celt;
    e->at += avail;
    ReleaseSRWLockExclusive(&e->lock);

    ULONG done = 0;
    for (; done < avail; done++) {
        NLM_CONNECTION *c = connection_create(&e->items[at + done]);
        if (!c) {
            for (ULONG j = 0; j < done; j++) {
                conn_release(rgelt[j]);
                rgelt[j] = nullptr;
            }
            return E_OUTOFMEMORY;
        }
        rgelt[done] = c;
    }
    if (fetched)
        *fetched = done;
    return done == celt ? S_OK : S_FALSE;
}
static HRESULT STDMETHODCALLTYPE enum_conns_skip(NLM_ENUM_CONNS *e, ULONG celt)
{
    AcquireSRWLockExclusive(&e->lock);
    uint32_t avail = e->count - e->at;
    if (avail > celt)
        avail = celt;
    e->at += avail;
    ReleaseSRWLockExclusive(&e->lock);
    return avail == celt ? S_OK : S_FALSE;
}
static HRESULT STDMETHODCALLTYPE enum_conns_reset(NLM_ENUM_CONNS *e)
{
    AcquireSRWLockExclusive(&e->lock);
    e->at = 0;
    ReleaseSRWLockExclusive(&e->lock);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE enum_conns_clone(NLM_ENUM_CONNS *e, NLM_ENUM_CONNS **out)
{
    if (!out)
        return E_POINTER;
    AcquireSRWLockExclusive(&e->lock);
    uint32_t at = e->at;
    ReleaseSRWLockExclusive(&e->lock);
    *out = enum_conns_create(e->items, e->count, at);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static const void *const g_enum_conns_vtbl[12] = {
    (void *)enum_conns_qi,    (void *)enum_conns_addref,  (void *)enum_conns_release, (void *)disp_type_count,
    (void *)disp_type_info,   (void *)disp_ids,           (void *)disp_invoke,        (void *)enum_conns_newenum,
    (void *)enum_conns_next,  (void *)enum_conns_skip,    (void *)enum_conns_reset,   (void *)enum_conns_clone,
};

static NLM_ENUM_CONNS *enum_conns_create(const MIME_NLM_WIRE_CONN *items, uint32_t count, uint32_t at)
{
    NLM_ENUM_CONNS *e = nlm_alloc(sizeof(*e) + count * sizeof(*items));
    if (!e)
        return nullptr;
    e->vtbl = g_enum_conns_vtbl;
    e->refs = 1;
    InitializeSRWLock(&e->lock);
    e->at = at;
    e->count = count;
    if (count)
        memcpy(e->items, items, count * sizeof(*items));
    InterlockedIncrement(&g_module_locks);
    return e;
}

/* ------------------------------------------------------------------ INetwork / INetwork2 */

struct NLM_NETWORK {
    const void *const *vtbl;
    const void *const *bag_vtbl;
    LONG refs;
    MIME_NLM_WIRE_NET data;
};

static NLM_NETWORK *net_from_bag(void *p)
{
    return (NLM_NETWORK *)((BYTE *)p - offsetof(NLM_NETWORK, bag_vtbl));
}

static HRESULT net_refresh(NLM_NETWORK *n)
{
    MIME_NLM_RESP *resp = nlm_alloc(sizeof(*resp));
    if (!resp)
        return E_OUTOFMEMORY;
    HRESULT hr = query_snapshot(resp);
    if (SUCCEEDED(hr)) {
        BOOL found = FALSE;
        for (uint32_t i = 0; i < resp->net_count; i++) {
            if (wire_guid_eq(&resp->nets[i].network_id, &n->data.network_id)) {
                n->data = resp->nets[i];
                found = TRUE;
                break;
            }
        }
        if (!found) {
            n->data.connected = 0;
            n->data.connectivity = MIME_NLM_CONN_DISCONNECTED;
        }
    }
    nlm_free(resp);
    return hr;
}

static HRESULT STDMETHODCALLTYPE net_qi(NLM_NETWORK *n, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!iid)
        return E_INVALIDARG;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IDispatch) || IsEqualGUID(iid, &IID_INetwork_) ||
        IsEqualGUID(iid, &IID_INetwork2_)) {
        InterlockedIncrement(&n->refs);
        *out = n;
        return S_OK;
    }
    if (IsEqualGUID(iid, &IID_IPropertyBag_)) {
        InterlockedIncrement(&n->refs);
        *out = &n->bag_vtbl;
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE net_addref(NLM_NETWORK *n) { return (ULONG)InterlockedIncrement(&n->refs); }
static ULONG STDMETHODCALLTYPE net_release(NLM_NETWORK *n)
{
    LONG r = InterlockedDecrement(&n->refs);
    if (!r) {
        nlm_free(n);
        InterlockedDecrement(&g_module_locks);
    }
    return (ULONG)r;
}
static HRESULT STDMETHODCALLTYPE net_get_name(NLM_NETWORK *n, BSTR *out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    HRESULT hr = net_refresh(n);
    if (FAILED(hr))
        return hr;
    *out = SysAllocString((const OLECHAR *)n->data.name);
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT net_set_text(NLM_NETWORK *n, uint32_t op, BSTR text)
{
    if (!text || !text[0])
        return E_INVALIDARG;
    MIME_NLM_REQ req;
    memset(&req, 0, sizeof(req));
    req.magic = MIME_NLM_WIRE_MAGIC;
    req.version = MIME_NLM_WIRE_VERSION;
    req.op = op;
    req.target_id = n->data.network_id;
    size_t i = 0;
    for (; i < MIME_NLM_STR_MAX - 1 && text[i]; i++)
        req.text[i] = (uint16_t)text[i];
    req.text[i] = 0;
    MIME_NLM_RESP *resp = nlm_alloc(sizeof(*resp));
    if (!resp)
        return E_OUTOFMEMORY;
    HRESULT hr = call_service(&req, resp);
    if (SUCCEEDED(hr)) {
        for (uint32_t j = 0; j < resp->net_count; j++) {
            if (wire_guid_eq(&resp->nets[j].network_id, &n->data.network_id)) {
                n->data = resp->nets[j];
                break;
            }
        }
    }
    nlm_free(resp);
    return hr;
}
static HRESULT STDMETHODCALLTYPE net_set_name(NLM_NETWORK *n, BSTR name)
{
    return net_set_text(n, MIME_NLM_OP_SET_NAME, name);
}
static HRESULT STDMETHODCALLTYPE net_get_desc(NLM_NETWORK *n, BSTR *out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    HRESULT hr = net_refresh(n);
    if (FAILED(hr))
        return hr;
    *out = SysAllocString((const OLECHAR *)n->data.description);
    return *out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT STDMETHODCALLTYPE net_set_desc(NLM_NETWORK *n, BSTR desc)
{
    return net_set_text(n, MIME_NLM_OP_SET_DESC, desc);
}
static HRESULT STDMETHODCALLTYPE net_get_id(NLM_NETWORK *n, GUID *out)
{
    if (!out)
        return E_POINTER;
    wire_to_guid(&n->data.network_id, out);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE net_get_domain(NLM_NETWORK *n, DWORD *out)
{
    if (!out)
        return E_POINTER;
    *out = n->data.domain_type;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE net_get_connections(NLM_NETWORK *n, NLM_ENUM_CONNS **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    MIME_NLM_RESP *resp = nlm_alloc(sizeof(*resp));
    if (!resp)
        return E_OUTOFMEMORY;
    HRESULT hr = query_snapshot(resp);
    if (SUCCEEDED(hr)) {
        MIME_NLM_WIRE_CONN matched[MIME_NLM_MAX_CONNS];
        uint32_t count = 0;
        for (uint32_t i = 0; i < resp->conn_count; i++) {
            if (wire_guid_eq(&resp->conns[i].network_id, &n->data.network_id))
                matched[count++] = resp->conns[i];
        }
        *out = enum_conns_create(matched, count, 0);
        if (!*out)
            hr = E_OUTOFMEMORY;
    }
    nlm_free(resp);
    return hr;
}
static HRESULT STDMETHODCALLTYPE net_get_times(NLM_NETWORK *n, DWORD *c_lo, DWORD *c_hi, DWORD *l_lo, DWORD *l_hi)
{
    if (!c_lo || !c_hi || !l_lo || !l_hi)
        return E_POINTER;
    HRESULT hr = net_refresh(n);
    if (FAILED(hr))
        return hr;
    *c_lo = n->data.created_low;
    *c_hi = n->data.created_high;
    *l_lo = n->data.connected_low;
    *l_hi = n->data.connected_high;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE net_is_internet(NLM_NETWORK *n, VARIANT_BOOL *out)
{
    if (!out)
        return E_POINTER;
    HRESULT hr = net_refresh(n);
    if (FAILED(hr))
        return hr;
    *out = (n->data.connectivity & MIME_NLM_CONN_INTERNET_MASK) ? VARIANT_TRUE : VARIANT_FALSE;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE net_is_connected(NLM_NETWORK *n, VARIANT_BOOL *out)
{
    if (!out)
        return E_POINTER;
    HRESULT hr = net_refresh(n);
    if (FAILED(hr))
        return hr;
    *out = n->data.connectivity ? VARIANT_TRUE : VARIANT_FALSE;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE net_get_connectivity(NLM_NETWORK *n, DWORD *out)
{
    if (!out)
        return E_POINTER;
    HRESULT hr = net_refresh(n);
    if (FAILED(hr))
        return hr;
    *out = n->data.connectivity;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE net_get_category(NLM_NETWORK *n, DWORD *out)
{
    if (!out)
        return E_POINTER;
    HRESULT hr = net_refresh(n);
    if (FAILED(hr))
        return hr;
    *out = n->data.category;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE net_set_category(NLM_NETWORK *n, DWORD category)
{
    if (category > MIME_NLM_CAT_DOMAIN_AUTHENTICATED)
        return E_INVALIDARG;
    MIME_NLM_REQ req;
    memset(&req, 0, sizeof(req));
    req.magic = MIME_NLM_WIRE_MAGIC;
    req.version = MIME_NLM_WIRE_VERSION;
    req.op = MIME_NLM_OP_SET_CATEGORY;
    req.param = category;
    req.target_id = n->data.network_id;
    MIME_NLM_RESP *resp = nlm_alloc(sizeof(*resp));
    if (!resp)
        return E_OUTOFMEMORY;
    HRESULT hr = call_service(&req, resp);
    if (SUCCEEDED(hr)) {
        for (uint32_t j = 0; j < resp->net_count; j++) {
            if (wire_guid_eq(&resp->nets[j].network_id, &n->data.network_id)) {
                n->data = resp->nets[j];
                break;
            }
        }
    }
    nlm_free(resp);
    return hr;
}
static HRESULT STDMETHODCALLTYPE net2_is_domain_auth(NLM_NETWORK *n, DWORD kind, BOOL *out)
{
    (void)n;
    (void)kind;
    if (!out)
        return E_POINTER;
    *out = FALSE;
    return S_OK;
}

static const void *const g_net_vtbl[21] = {
    (void *)net_qi,          (void *)net_addref,           (void *)net_release,     (void *)disp_type_count,
    (void *)disp_type_info,  (void *)disp_ids,             (void *)disp_invoke,     (void *)net_get_name,
    (void *)net_set_name,    (void *)net_get_desc,         (void *)net_set_desc,    (void *)net_get_id,
    (void *)net_get_domain,  (void *)net_get_connections,  (void *)net_get_times,   (void *)net_is_internet,
    (void *)net_is_connected, (void *)net_get_connectivity, (void *)net_get_category, (void *)net_set_category,
    (void *)net2_is_domain_auth,
};

static HRESULT STDMETHODCALLTYPE net_bag_qi(void *p, REFIID iid, void **out) { return net_qi(net_from_bag(p), iid, out); }
static ULONG STDMETHODCALLTYPE net_bag_addref(void *p) { return net_addref(net_from_bag(p)); }
static ULONG STDMETHODCALLTYPE net_bag_release(void *p) { return net_release(net_from_bag(p)); }
static HRESULT STDMETHODCALLTYPE net_bag_read(void *p, LPCOLESTR name, VARIANT *var, void *errlog)
{
    (void)errlog;
    NLM_NETWORK *n = net_from_bag(p);
    HRESULT hr = net_refresh(n);
    if (FAILED(hr))
        return hr;
    return read_connectivity_bag(n->data.connectivity, n->data.v4_probe, n->data.v6_probe, name, var);
}
static HRESULT STDMETHODCALLTYPE net_bag_write(void *p, LPCOLESTR name, VARIANT *var)
{
    (void)p;
    (void)name;
    (void)var;
    return E_ACCESSDENIED;
}
static const void *const g_net_bag_vtbl[5] = {
    (void *)net_bag_qi, (void *)net_bag_addref, (void *)net_bag_release, (void *)net_bag_read, (void *)net_bag_write,
};

static NLM_NETWORK *network_create(const MIME_NLM_WIRE_NET *data)
{
    NLM_NETWORK *n = nlm_alloc(sizeof(*n));
    if (!n)
        return nullptr;
    n->vtbl = g_net_vtbl;
    n->bag_vtbl = g_net_bag_vtbl;
    n->refs = 1;
    n->data = *data;
    InterlockedIncrement(&g_module_locks);
    return n;
}

/* ------------------------------------------------------------------ IEnumNetworks */

struct NLM_ENUM_NETS {
    const void *const *vtbl;
    LONG refs;
    SRWLOCK lock;
    uint32_t at;
    uint32_t count;
    MIME_NLM_WIRE_NET items[];
};

static HRESULT STDMETHODCALLTYPE enum_nets_qi(NLM_ENUM_NETS *e, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!iid)
        return E_INVALIDARG;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IDispatch) || IsEqualGUID(iid, &IID_IEnumNetworks_)) {
        InterlockedIncrement(&e->refs);
        *out = e;
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE enum_nets_addref(NLM_ENUM_NETS *e) { return (ULONG)InterlockedIncrement(&e->refs); }
static ULONG STDMETHODCALLTYPE enum_nets_release(NLM_ENUM_NETS *e)
{
    LONG r = InterlockedDecrement(&e->refs);
    if (!r) {
        nlm_free(e);
        InterlockedDecrement(&g_module_locks);
    }
    return (ULONG)r;
}
static HRESULT STDMETHODCALLTYPE enum_nets_newenum(NLM_ENUM_NETS *e, void **out)
{
    (void)e;
    if (!out)
        return E_POINTER;
    *out = nullptr;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE enum_nets_next(NLM_ENUM_NETS *e, ULONG celt, NLM_NETWORK **rgelt, ULONG *fetched)
{
    if (!rgelt || (!fetched && celt != 1))
        return E_POINTER;
    if (fetched)
        *fetched = 0;
    for (ULONG i = 0; i < celt; i++)
        rgelt[i] = nullptr;

    AcquireSRWLockExclusive(&e->lock);
    uint32_t at = e->at;
    uint32_t avail = e->count - at;
    if (avail > celt)
        avail = celt;
    e->at += avail;
    ReleaseSRWLockExclusive(&e->lock);

    ULONG done = 0;
    for (; done < avail; done++) {
        NLM_NETWORK *n = network_create(&e->items[at + done]);
        if (!n) {
            for (ULONG j = 0; j < done; j++) {
                net_release(rgelt[j]);
                rgelt[j] = nullptr;
            }
            return E_OUTOFMEMORY;
        }
        rgelt[done] = n;
    }
    if (fetched)
        *fetched = done;
    return done == celt ? S_OK : S_FALSE;
}
static HRESULT STDMETHODCALLTYPE enum_nets_skip(NLM_ENUM_NETS *e, ULONG celt)
{
    AcquireSRWLockExclusive(&e->lock);
    uint32_t avail = e->count - e->at;
    if (avail > celt)
        avail = celt;
    e->at += avail;
    ReleaseSRWLockExclusive(&e->lock);
    return avail == celt ? S_OK : S_FALSE;
}
static HRESULT STDMETHODCALLTYPE enum_nets_reset(NLM_ENUM_NETS *e)
{
    AcquireSRWLockExclusive(&e->lock);
    e->at = 0;
    ReleaseSRWLockExclusive(&e->lock);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE enum_nets_clone(NLM_ENUM_NETS *e, NLM_ENUM_NETS **out)
{
    if (!out)
        return E_POINTER;
    AcquireSRWLockExclusive(&e->lock);
    uint32_t at = e->at;
    ReleaseSRWLockExclusive(&e->lock);
    *out = enum_nets_create(e->items, e->count, at);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static const void *const g_enum_nets_vtbl[12] = {
    (void *)enum_nets_qi,   (void *)enum_nets_addref,  (void *)enum_nets_release, (void *)disp_type_count,
    (void *)disp_type_info, (void *)disp_ids,          (void *)disp_invoke,       (void *)enum_nets_newenum,
    (void *)enum_nets_next, (void *)enum_nets_skip,    (void *)enum_nets_reset,   (void *)enum_nets_clone,
};

static NLM_ENUM_NETS *enum_nets_create(const MIME_NLM_WIRE_NET *items, uint32_t count, uint32_t at)
{
    NLM_ENUM_NETS *e = nlm_alloc(sizeof(*e) + count * sizeof(*items));
    if (!e)
        return nullptr;
    e->vtbl = g_enum_nets_vtbl;
    e->refs = 1;
    InitializeSRWLock(&e->lock);
    e->at = at;
    e->count = count;
    if (count)
        memcpy(e->items, items, count * sizeof(*items));
    InterlockedIncrement(&g_module_locks);
    return e;
}

/* ------------------------------------------------------------------ Event Subscriptions & Connection Points */

enum {
    CP_MANAGER = 0,
    CP_NETWORK = 1,
    CP_CONNECTION = 2,
    CP_COST = 3,
    CP_COUNT = 4,
};

typedef struct NLM_SINK {
    struct NLM_SINK *next;
    DWORD cookie;
    IUnknown *sink; /* exact event interface pointer */
    LONG active;
    BOOL removed;
} NLM_SINK;

typedef struct NLM_CP {
    const void *const *vtbl;
    NLM_MANAGER *owner;
    int kind;
    const GUID *iid;
    NLM_SINK *sinks;
} NLM_CP;

struct NLM_MANAGER {
    const void *const *vtbl;
    const void *const *cpc_vtbl;
    const void *const *cost_vtbl;
    LONG refs;
    SRWLOCK lock;
    CONDITION_VARIABLE cb_done_cv;
    DWORD next_cookie;
    DWORD total_sinks;
    HANDLE pump_thread;
    DWORD pump_tid;
    BOOL stopping;
    NLM_CP cps[CP_COUNT];
};

static NLM_MANAGER *mgr_from_cpc(void *p) { return (NLM_MANAGER *)((BYTE *)p - offsetof(NLM_MANAGER, cpc_vtbl)); }
static NLM_MANAGER *mgr_from_cost(void *p) { return (NLM_MANAGER *)((BYTE *)p - offsetof(NLM_MANAGER, cost_vtbl)); }

static HRESULT STDMETHODCALLTYPE mgr_qi(NLM_MANAGER *m, REFIID iid, void **out);
static ULONG STDMETHODCALLTYPE mgr_addref(NLM_MANAGER *m);
static ULONG STDMETHODCALLTYPE mgr_release(NLM_MANAGER *m);

/* Event sink method typedefs */
typedef HRESULT(STDMETHODCALLTYPE *FN_CONNECTIVITY_CHANGED)(void *self, DWORD new_conn);
typedef HRESULT(STDMETHODCALLTYPE *FN_NET_GUID)(void *self, GUID net_id);
typedef HRESULT(STDMETHODCALLTYPE *FN_NET_GUID_DWORD)(void *self, GUID net_id, DWORD value);
typedef HRESULT(STDMETHODCALLTYPE *FN_COST_CHANGED)(void *self, DWORD new_cost, void *dest_addr);

static NLM_SINK **snapshot_sinks(NLM_MANAGER *m, int kind, DWORD *count)
{
    *count = 0;
    AcquireSRWLockExclusive(&m->lock);
    DWORD n = 0;
    for (NLM_SINK *s = m->cps[kind].sinks; s; s = s->next)
        if (!s->removed)
            n++;
    NLM_SINK **list = n ? nlm_alloc(n * sizeof(*list)) : nullptr;
    if (list) {
        DWORD i = 0;
        for (NLM_SINK *s = m->cps[kind].sinks; s && i < n; s = s->next) {
            if (s->removed)
                continue;
            s->active++;
            list[i++] = s;
        }
        *count = i;
    }
    ReleaseSRWLockExclusive(&m->lock);
    return list;
}

static void release_sink_batch(NLM_MANAGER *m, NLM_SINK **list, DWORD count)
{
    if (!list)
        return;
    IUnknown *to_release[64];
    DWORD rel_count = 0;
    AcquireSRWLockExclusive(&m->lock);
    for (DWORD i = 0; i < count; i++) {
        NLM_SINK *s = list[i];
        s->active--;
        if (s->active == 0 && s->removed) {
            if (rel_count < RTL_NUMBER_OF(to_release))
                to_release[rel_count++] = s->sink;
            s->sink = nullptr;
            nlm_free(s);
        }
    }
    WakeAllConditionVariable(&m->cb_done_cv);
    ReleaseSRWLockExclusive(&m->lock);
    for (DWORD i = 0; i < rel_count; i++) {
        if (to_release[i])
            to_release[i]->lpVtbl->Release(to_release[i]);
    }
    nlm_free(list);
}

static const MIME_NLM_WIRE_NET *find_net(const MIME_NLM_RESP *snap, const MIME_NLM_GUID *id)
{
    for (uint32_t i = 0; i < snap->net_count; i++)
        if (wire_guid_eq(&snap->nets[i].network_id, id))
            return &snap->nets[i];
    return nullptr;
}

static const MIME_NLM_WIRE_CONN *find_conn(const MIME_NLM_RESP *snap, const MIME_NLM_GUID *id)
{
    for (uint32_t i = 0; i < snap->conn_count; i++)
        if (wire_guid_eq(&snap->conns[i].connection_id, id))
            return &snap->conns[i];
    return nullptr;
}

static void dispatch_diff(NLM_MANAGER *m, const MIME_NLM_RESP *prev, const MIME_NLM_RESP *curr)
{
    /* 1-4: INetworkEvents: Added -> ConnectivityChanged -> PropertyChanged -> Deleted */
    DWORD n_net = 0;
    NLM_SINK **net_sinks = snapshot_sinks(m, CP_NETWORK, &n_net);
    if (n_net) {
        for (uint32_t i = 0; i < curr->net_count; i++) {
            const MIME_NLM_WIRE_NET *cn = &curr->nets[i];
            const MIME_NLM_WIRE_NET *pn = find_net(prev, &cn->network_id);
            GUID gid;
            wire_to_guid(&cn->network_id, &gid);
            if (!pn) {
                for (DWORD k = 0; k < n_net; k++) {
                    if (net_sinks[k]->removed)
                        continue;
                    void **vt = *(void ***)net_sinks[k]->sink;
                    ((FN_NET_GUID)vt[3])(net_sinks[k]->sink, gid);
                }
            } else {
                if (pn->connectivity != cn->connectivity) {
                    for (DWORD k = 0; k < n_net; k++) {
                        if (net_sinks[k]->removed)
                            continue;
                        void **vt = *(void ***)net_sinks[k]->sink;
                        ((FN_NET_GUID_DWORD)vt[5])(net_sinks[k]->sink, gid, cn->connectivity);
                    }
                }
                DWORD pflags = 0;
                if (!u16_eq(pn->name, cn->name))
                    pflags |= MIME_NLM_NET_PROP_NAME;
                if (!u16_eq(pn->description, cn->description))
                    pflags |= MIME_NLM_NET_PROP_DESCRIPTION;
                if (pn->category != cn->category)
                    pflags |= MIME_NLM_NET_PROP_CATEGORY;
                if (pflags) {
                    for (DWORD k = 0; k < n_net; k++) {
                        if (net_sinks[k]->removed)
                            continue;
                        void **vt = *(void ***)net_sinks[k]->sink;
                        ((FN_NET_GUID_DWORD)vt[6])(net_sinks[k]->sink, gid, pflags);
                    }
                }
            }
        }
        for (uint32_t i = 0; i < prev->net_count; i++) {
            if (!find_net(curr, &prev->nets[i].network_id)) {
                GUID gid;
                wire_to_guid(&prev->nets[i].network_id, &gid);
                for (DWORD k = 0; k < n_net; k++) {
                    if (net_sinks[k]->removed)
                        continue;
                    void **vt = *(void ***)net_sinks[k]->sink;
                    ((FN_NET_GUID)vt[4])(net_sinks[k]->sink, gid);
                }
            }
        }
        release_sink_batch(m, net_sinks, n_net);
    }

    /* 5: INetworkConnectionEvents */
    DWORD n_conn = 0;
    NLM_SINK **conn_sinks = snapshot_sinks(m, CP_CONNECTION, &n_conn);
    if (n_conn) {
        for (uint32_t i = 0; i < curr->conn_count; i++) {
            const MIME_NLM_WIRE_CONN *cc = &curr->conns[i];
            const MIME_NLM_WIRE_CONN *pc = find_conn(prev, &cc->connection_id);
            if (!pc || pc->connectivity != cc->connectivity) {
                GUID gid;
                wire_to_guid(&cc->connection_id, &gid);
                for (DWORD k = 0; k < n_conn; k++) {
                    if (conn_sinks[k]->removed)
                        continue;
                    void **vt = *(void ***)conn_sinks[k]->sink;
                    ((FN_NET_GUID_DWORD)vt[3])(conn_sinks[k]->sink, gid, cc->connectivity);
                }
            }
        }
        for (uint32_t i = 0; i < prev->conn_count; i++) {
            if (!find_conn(curr, &prev->conns[i].connection_id)) {
                GUID gid;
                wire_to_guid(&prev->conns[i].connection_id, &gid);
                for (DWORD k = 0; k < n_conn; k++) {
                    if (conn_sinks[k]->removed)
                        continue;
                    void **vt = *(void ***)conn_sinks[k]->sink;
                    ((FN_NET_GUID_DWORD)vt[3])(conn_sinks[k]->sink, gid, MIME_NLM_CONN_DISCONNECTED);
                }
            }
        }
        release_sink_batch(m, conn_sinks, n_conn);
    }

    /* 6: INetworkListManagerEvents::ConnectivityChanged */
    if (prev->machine_connectivity != curr->machine_connectivity) {
        DWORD n_mgr = 0;
        NLM_SINK **mgr_sinks = snapshot_sinks(m, CP_MANAGER, &n_mgr);
        if (n_mgr) {
            for (DWORD k = 0; k < n_mgr; k++) {
                if (mgr_sinks[k]->removed)
                    continue;
                void **vt = *(void ***)mgr_sinks[k]->sink;
                ((FN_CONNECTIVITY_CHANGED)vt[3])(mgr_sinks[k]->sink, curr->machine_connectivity);
            }
            release_sink_batch(m, mgr_sinks, n_mgr);
        }
    }

    /* 7: INetworkCostManagerEvents::CostChanged */
    if (prev->machine_cost != curr->machine_cost) {
        DWORD n_cost = 0;
        NLM_SINK **cost_sinks = snapshot_sinks(m, CP_COST, &n_cost);
        if (n_cost) {
            for (DWORD k = 0; k < n_cost; k++) {
                if (cost_sinks[k]->removed)
                    continue;
                void **vt = *(void ***)cost_sinks[k]->sink;
                ((FN_COST_CHANGED)vt[3])(cost_sinks[k]->sink, curr->machine_cost, nullptr);
            }
            release_sink_batch(m, cost_sinks, n_cost);
        }
    }
}

static DWORD WINAPI event_pump_thread(LPVOID arg)
{
    NLM_MANAGER *m = (NLM_MANAGER *)arg;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    MIME_NLM_RESP *prev = nlm_alloc(sizeof(*prev));
    MIME_NLM_RESP *curr = nlm_alloc(sizeof(*curr));
    BOOL have_prev = FALSE;

    if (prev && curr) {
        if (SUCCEEDED(query_snapshot(prev)))
            have_prev = TRUE;

        for (;;) {
            AcquireSRWLockShared(&m->lock);
            BOOL stop = m->stopping || m->total_sinks == 0;
            ReleaseSRWLockShared(&m->lock);
            if (stop)
                break;

            MIME_NLM_REQ req;
            memset(&req, 0, sizeof(req));
            req.magic = MIME_NLM_WIRE_MAGIC;
            req.version = MIME_NLM_WIRE_VERSION;
            req.op = MIME_NLM_OP_WAIT_CHANGE;
            req.param = 300;
            req.generation = have_prev ? prev->generation : 0;

            HRESULT hr = call_service(&req, curr);
            if (FAILED(hr)) {
                Sleep(150);
                continue;
            }
            if (!have_prev) {
                *prev = *curr;
                have_prev = TRUE;
                continue;
            }
            if (curr->changed || curr->generation != prev->generation ||
                curr->machine_connectivity != prev->machine_connectivity || curr->net_count != prev->net_count ||
                curr->conn_count != prev->conn_count) {
                dispatch_diff(m, prev, curr);
                *prev = *curr;
            }
        }
    }

    nlm_free(prev);
    nlm_free(curr);
    CoUninitialize();
    return 0;
}

static void maybe_start_pump(NLM_MANAGER *m)
{
    /* Caller holds m->lock exclusive. */
    if (!m->pump_thread && !m->stopping && m->total_sinks > 0) {
        m->pump_thread = CreateThread(nullptr, 0, event_pump_thread, m, 0, &m->pump_tid);
    }
}

/* ------------------------------------------------------------------ IEnumConnections / IEnumConnectionPoints */

typedef struct NLM_ENUM_CONN_PTS {
    const void *const *vtbl;
    LONG refs;
    NLM_MANAGER *owner;
    ULONG at;
} NLM_ENUM_CONN_PTS;

static HRESULT STDMETHODCALLTYPE ecp_qi(NLM_ENUM_CONN_PTS *e, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IEnumConnectionPoints)) {
        InterlockedIncrement(&e->refs);
        *out = e;
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE ecp_addref(NLM_ENUM_CONN_PTS *e) { return (ULONG)InterlockedIncrement(&e->refs); }
static ULONG STDMETHODCALLTYPE ecp_release(NLM_ENUM_CONN_PTS *e)
{
    LONG r = InterlockedDecrement(&e->refs);
    if (!r) {
        mgr_release(e->owner);
        nlm_free(e);
    }
    return (ULONG)r;
}
static HRESULT STDMETHODCALLTYPE ecp_next(NLM_ENUM_CONN_PTS *e, ULONG celt, IConnectionPoint **rgelt, ULONG *fetched)
{
    if (!rgelt || (!fetched && celt != 1))
        return E_POINTER;
    ULONG done = 0;
    while (done < celt && e->at < CP_COUNT) {
        mgr_addref(e->owner);
        rgelt[done++] = (IConnectionPoint *)&e->owner->cps[e->at++];
    }
    if (fetched)
        *fetched = done;
    return done == celt ? S_OK : S_FALSE;
}
static HRESULT STDMETHODCALLTYPE ecp_skip(NLM_ENUM_CONN_PTS *e, ULONG celt)
{
    ULONG avail = CP_COUNT - e->at;
    if (avail > celt)
        avail = celt;
    e->at += avail;
    return avail == celt ? S_OK : S_FALSE;
}
static HRESULT STDMETHODCALLTYPE ecp_reset(NLM_ENUM_CONN_PTS *e)
{
    e->at = 0;
    return S_OK;
}
static const void *const g_ecp_vtbl[7];
static HRESULT STDMETHODCALLTYPE ecp_clone(NLM_ENUM_CONN_PTS *e, IEnumConnectionPoints **out)
{
    if (!out)
        return E_POINTER;
    NLM_ENUM_CONN_PTS *c = nlm_alloc(sizeof(*c));
    if (!c)
        return E_OUTOFMEMORY;
    c->vtbl = g_ecp_vtbl;
    c->refs = 1;
    c->owner = e->owner;
    mgr_addref(c->owner);
    c->at = e->at;
    *out = (IEnumConnectionPoints *)c;
    return S_OK;
}
static const void *const g_ecp_vtbl[7] = {
    (void *)ecp_qi,   (void *)ecp_addref, (void *)ecp_release, (void *)ecp_next,
    (void *)ecp_skip, (void *)ecp_reset,  (void *)ecp_clone,
};

typedef struct NLM_ENUM_SINKS {
    const void *const *vtbl;
    LONG refs;
    ULONG at, count;
    CONNECTDATA items[];
} NLM_ENUM_SINKS;

static HRESULT STDMETHODCALLTYPE es_qi(NLM_ENUM_SINKS *e, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IEnumConnections)) {
        InterlockedIncrement(&e->refs);
        *out = e;
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE es_addref(NLM_ENUM_SINKS *e) { return (ULONG)InterlockedIncrement(&e->refs); }
static ULONG STDMETHODCALLTYPE es_release(NLM_ENUM_SINKS *e)
{
    LONG r = InterlockedDecrement(&e->refs);
    if (!r) {
        for (ULONG i = 0; i < e->count; i++)
            if (e->items[i].pUnk)
                e->items[i].pUnk->lpVtbl->Release(e->items[i].pUnk);
        nlm_free(e);
    }
    return (ULONG)r;
}
static HRESULT STDMETHODCALLTYPE es_next(NLM_ENUM_SINKS *e, ULONG celt, CONNECTDATA *rgelt, ULONG *fetched)
{
    if (!rgelt || (!fetched && celt != 1))
        return E_POINTER;
    ULONG done = 0;
    while (done < celt && e->at < e->count) {
        rgelt[done] = e->items[e->at++];
        if (rgelt[done].pUnk)
            rgelt[done].pUnk->lpVtbl->AddRef(rgelt[done].pUnk);
        done++;
    }
    if (fetched)
        *fetched = done;
    return done == celt ? S_OK : S_FALSE;
}
static HRESULT STDMETHODCALLTYPE es_skip(NLM_ENUM_SINKS *e, ULONG celt)
{
    ULONG avail = e->count - e->at;
    if (avail > celt)
        avail = celt;
    e->at += avail;
    return avail == celt ? S_OK : S_FALSE;
}
static HRESULT STDMETHODCALLTYPE es_reset(NLM_ENUM_SINKS *e)
{
    e->at = 0;
    return S_OK;
}
static const void *const g_es_vtbl[7];
static HRESULT STDMETHODCALLTYPE es_clone(NLM_ENUM_SINKS *e, IEnumConnections **out)
{
    if (!out)
        return E_POINTER;
    NLM_ENUM_SINKS *c = nlm_alloc(sizeof(*c) + e->count * sizeof(CONNECTDATA));
    if (!c)
        return E_OUTOFMEMORY;
    c->vtbl = g_es_vtbl;
    c->refs = 1;
    c->at = e->at;
    c->count = e->count;
    for (ULONG i = 0; i < e->count; i++) {
        c->items[i] = e->items[i];
        if (c->items[i].pUnk)
            c->items[i].pUnk->lpVtbl->AddRef(c->items[i].pUnk);
    }
    *out = (IEnumConnections *)c;
    return S_OK;
}
static const void *const g_es_vtbl[7] = {
    (void *)es_qi,   (void *)es_addref, (void *)es_release, (void *)es_next,
    (void *)es_skip, (void *)es_reset,  (void *)es_clone,
};

/* ------------------------------------------------------------------ IConnectionPoint */

static HRESULT STDMETHODCALLTYPE cp_qi(NLM_CP *cp, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IConnectionPoint)) {
        mgr_addref(cp->owner);
        *out = cp;
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE cp_addref(NLM_CP *cp) { return mgr_addref(cp->owner); }
static ULONG STDMETHODCALLTYPE cp_release(NLM_CP *cp) { return mgr_release(cp->owner); }
static HRESULT STDMETHODCALLTYPE cp_get_iid(NLM_CP *cp, IID *out)
{
    if (!out)
        return E_POINTER;
    *out = *cp->iid;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE cp_get_container(NLM_CP *cp, IConnectionPointContainer **out)
{
    if (!out)
        return E_POINTER;
    return mgr_qi(cp->owner, &IID_IConnectionPointContainer, (void **)out);
}
static HRESULT STDMETHODCALLTYPE cp_advise(NLM_CP *cp, IUnknown *punk, DWORD *cookie)
{
    if (!punk || !cookie)
        return E_POINTER;
    *cookie = 0;
    IUnknown *typed = nullptr;
    if (FAILED(punk->lpVtbl->QueryInterface(punk, cp->iid, (void **)&typed)) || !typed)
        return CONNECT_E_CANNOTCONNECT;

    NLM_SINK *s = nlm_alloc(sizeof(*s));
    if (!s) {
        typed->lpVtbl->Release(typed);
        return E_OUTOFMEMORY;
    }

    NLM_MANAGER *m = cp->owner;
    AcquireSRWLockExclusive(&m->lock);
    DWORD ck = ++m->next_cookie;
    if (!ck)
        ck = ++m->next_cookie;
    s->cookie = ck;
    s->sink = typed;
    s->next = cp->sinks;
    cp->sinks = s;
    m->total_sinks++;
    maybe_start_pump(m);
    ReleaseSRWLockExclusive(&m->lock);

    *cookie = ck;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE cp_unadvise(NLM_CP *cp, DWORD cookie)
{
    if (!cookie)
        return CONNECT_E_NOCONNECTION;
    NLM_MANAGER *m = cp->owner;
    NLM_SINK *found = nullptr;
    IUnknown *to_release = nullptr;
    HANDLE join_thread = nullptr;

    AcquireSRWLockExclusive(&m->lock);
    for (NLM_SINK **link = &cp->sinks; *link; link = &(*link)->next) {
        if ((*link)->cookie == cookie) {
            found = *link;
            *link = found->next;
            found->next = nullptr;
            found->removed = TRUE;
            if (m->total_sinks)
                m->total_sinks--;
            break;
        }
    }
    if (!found) {
        ReleaseSRWLockExclusive(&m->lock);
        return CONNECT_E_NOCONNECTION;
    }

    BOOL on_pump = (GetCurrentThreadId() == m->pump_tid);
    if (!on_pump) {
        while (found->active > 0)
            SleepConditionVariableSRW(&m->cb_done_cv, &m->lock, INFINITE, 0);
        to_release = found->sink;
        found->sink = nullptr;
        nlm_free(found);
        if (m->total_sinks == 0 && m->pump_thread) {
            join_thread = m->pump_thread;
            m->pump_thread = nullptr;
            m->pump_tid = 0;
        }
    } else if (found->active == 0) {
        to_release = found->sink;
        found->sink = nullptr;
        nlm_free(found);
    }
    ReleaseSRWLockExclusive(&m->lock);

    if (to_release)
        to_release->lpVtbl->Release(to_release);
    if (join_thread) {
        WaitForSingleObject(join_thread, 3000);
        CloseHandle(join_thread);
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE cp_enum(NLM_CP *cp, IEnumConnections **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    NLM_MANAGER *m = cp->owner;
    AcquireSRWLockShared(&m->lock);
    ULONG n = 0;
    for (NLM_SINK *s = cp->sinks; s; s = s->next)
        if (!s->removed)
            n++;
    NLM_ENUM_SINKS *e = nlm_alloc(sizeof(*e) + n * sizeof(CONNECTDATA));
    if (e) {
        e->vtbl = g_es_vtbl;
        e->refs = 1;
        ULONG i = 0;
        for (NLM_SINK *s = cp->sinks; s && i < n; s = s->next) {
            if (s->removed)
                continue;
            e->items[i].pUnk = s->sink;
            e->items[i].dwCookie = s->cookie;
            if (s->sink)
                s->sink->lpVtbl->AddRef(s->sink);
            i++;
        }
        e->count = i;
    }
    ReleaseSRWLockShared(&m->lock);
    if (!e)
        return E_OUTOFMEMORY;
    *out = (IEnumConnections *)e;
    return S_OK;
}

static const void *const g_cp_vtbl[8] = {
    (void *)cp_qi,     (void *)cp_addref,  (void *)cp_release, (void *)cp_get_iid,
    (void *)cp_get_container, (void *)cp_advise, (void *)cp_unadvise, (void *)cp_enum,
};

/* ------------------------------------------------------------------ IConnectionPointContainer */

static HRESULT STDMETHODCALLTYPE cpc_qi(void *p, REFIID iid, void **out) { return mgr_qi(mgr_from_cpc(p), iid, out); }
static ULONG STDMETHODCALLTYPE cpc_addref(void *p) { return mgr_addref(mgr_from_cpc(p)); }
static ULONG STDMETHODCALLTYPE cpc_release(void *p) { return mgr_release(mgr_from_cpc(p)); }
static HRESULT STDMETHODCALLTYPE cpc_enum(void *p, IEnumConnectionPoints **out)
{
    if (!out)
        return E_POINTER;
    NLM_MANAGER *m = mgr_from_cpc(p);
    NLM_ENUM_CONN_PTS *e = nlm_alloc(sizeof(*e));
    if (!e)
        return E_OUTOFMEMORY;
    e->vtbl = g_ecp_vtbl;
    e->refs = 1;
    e->owner = m;
    mgr_addref(m);
    *out = (IEnumConnectionPoints *)e;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE cpc_find(void *p, REFIID iid, IConnectionPoint **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!iid)
        return E_INVALIDARG;
    NLM_MANAGER *m = mgr_from_cpc(p);
    for (int i = 0; i < CP_COUNT; i++) {
        if (IsEqualGUID(iid, m->cps[i].iid)) {
            mgr_addref(m);
            *out = (IConnectionPoint *)&m->cps[i];
            return S_OK;
        }
    }
    return CONNECT_E_NOCONNECTION;
}
static const void *const g_cpc_vtbl[5] = {
    (void *)cpc_qi, (void *)cpc_addref, (void *)cpc_release, (void *)cpc_enum, (void *)cpc_find,
};

/* ------------------------------------------------------------------ INetworkCostManager */

static HRESULT STDMETHODCALLTYPE cost_qi(void *p, REFIID iid, void **out) { return mgr_qi(mgr_from_cost(p), iid, out); }
static ULONG STDMETHODCALLTYPE cost_addref(void *p) { return mgr_addref(mgr_from_cost(p)); }
static ULONG STDMETHODCALLTYPE cost_release(void *p) { return mgr_release(mgr_from_cost(p)); }
static HRESULT STDMETHODCALLTYPE cost_get_cost(void *p, DWORD *cost, void *dest_addr)
{
    (void)p;
    (void)dest_addr;
    if (!cost)
        return E_POINTER;
    MIME_NLM_RESP *resp = nlm_alloc(sizeof(*resp));
    if (!resp)
        return E_OUTOFMEMORY;
    HRESULT hr = query_snapshot(resp);
    if (SUCCEEDED(hr))
        *cost = resp->machine_cost;
    nlm_free(resp);
    return hr;
}
static HRESULT STDMETHODCALLTYPE cost_get_plan(void *p, NLM_DATAPLAN_STATUS *plan, void *dest_addr)
{
    (void)p;
    (void)dest_addr;
    if (!plan)
        return E_POINTER;
    memset(plan, 0, sizeof(*plan));
    plan->UsageData.UsageInMegabytes = 0xFFFFFFFFu;
    plan->DataLimitInMegabytes = 0xFFFFFFFFu;
    plan->InboundBandwidthInKbps = 0xFFFFFFFFu;
    plan->OutboundBandwidthInKbps = 0xFFFFFFFFu;
    plan->MaxTransferSizeInMegabytes = 0xFFFFFFFFu;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE cost_set_dests(void *p, UINT32 len, void *list, VARIANT_BOOL append)
{
    (void)p;
    (void)len;
    (void)list;
    (void)append;
    return E_NOTIMPL;
}
static const void *const g_cost_vtbl[6] = {
    (void *)cost_qi, (void *)cost_addref, (void *)cost_release, (void *)cost_get_cost, (void *)cost_get_plan,
    (void *)cost_set_dests,
};

/* ------------------------------------------------------------------ INetworkListManager */

static HRESULT STDMETHODCALLTYPE mgr_qi(NLM_MANAGER *m, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!iid)
        return E_INVALIDARG;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IDispatch) ||
        IsEqualGUID(iid, &IID_INetworkListManager_)) {
        InterlockedIncrement(&m->refs);
        *out = m;
        return S_OK;
    }
    if (IsEqualGUID(iid, &IID_IConnectionPointContainer)) {
        InterlockedIncrement(&m->refs);
        *out = &m->cpc_vtbl;
        return S_OK;
    }
    if (IsEqualGUID(iid, &IID_INetworkCostManager_)) {
        InterlockedIncrement(&m->refs);
        *out = &m->cost_vtbl;
        return S_OK;
    }
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE mgr_addref(NLM_MANAGER *m)
{
    return (ULONG)InterlockedIncrement(&m->refs);
}

static ULONG STDMETHODCALLTYPE mgr_release(NLM_MANAGER *m)
{
    LONG r = InterlockedDecrement(&m->refs);
    if (!r) {
        HANDLE join_thread = nullptr;
        AcquireSRWLockExclusive(&m->lock);
        m->stopping = TRUE;
        join_thread = m->pump_thread;
        m->pump_thread = nullptr;
        m->pump_tid = 0;
        ReleaseSRWLockExclusive(&m->lock);

        if (join_thread) {
            WaitForSingleObject(join_thread, 4000);
            CloseHandle(join_thread);
        }
        for (int i = 0; i < CP_COUNT; i++) {
            NLM_SINK *s = m->cps[i].sinks;
            while (s) {
                NLM_SINK *next = s->next;
                if (s->sink)
                    s->sink->lpVtbl->Release(s->sink);
                nlm_free(s);
                s = next;
            }
        }
        nlm_free(m);
        InterlockedDecrement(&g_module_locks);
    }
    return (ULONG)r;
}

static HRESULT STDMETHODCALLTYPE mgr_get_networks(NLM_MANAGER *m, DWORD flags, NLM_ENUM_NETS **out)
{
    (void)m;
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (flags != MIME_NLM_ENUM_CONNECTED && flags != MIME_NLM_ENUM_DISCONNECTED && flags != MIME_NLM_ENUM_ALL)
        return E_INVALIDARG;

    MIME_NLM_RESP *resp = nlm_alloc(sizeof(*resp));
    if (!resp)
        return E_OUTOFMEMORY;
    HRESULT hr = query_snapshot(resp);
    if (SUCCEEDED(hr)) {
        MIME_NLM_WIRE_NET filtered[MIME_NLM_MAX_NETS];
        uint32_t count = 0;
        for (uint32_t i = 0; i < resp->net_count; i++) {
            BOOL is_conn = resp->nets[i].connected != 0;
            if ((is_conn && (flags & MIME_NLM_ENUM_CONNECTED)) || (!is_conn && (flags & MIME_NLM_ENUM_DISCONNECTED)))
                filtered[count++] = resp->nets[i];
        }
        *out = enum_nets_create(filtered, count, 0);
        if (!*out)
            hr = E_OUTOFMEMORY;
    }
    nlm_free(resp);
    return hr;
}

static HRESULT STDMETHODCALLTYPE mgr_get_network(NLM_MANAGER *m, GUID id, NLM_NETWORK **out)
{
    (void)m;
    if (!out)
        return E_POINTER;
    *out = nullptr;
    MIME_NLM_GUID wid;
    guid_to_wire(&id, &wid);
    MIME_NLM_RESP *resp = nlm_alloc(sizeof(*resp));
    if (!resp)
        return E_OUTOFMEMORY;
    HRESULT hr = query_snapshot(resp);
    if (SUCCEEDED(hr)) {
        hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        for (uint32_t i = 0; i < resp->net_count; i++) {
            if (wire_guid_eq(&resp->nets[i].network_id, &wid)) {
                *out = network_create(&resp->nets[i]);
                hr = *out ? S_OK : E_OUTOFMEMORY;
                break;
            }
        }
    }
    nlm_free(resp);
    return hr;
}

static HRESULT STDMETHODCALLTYPE mgr_get_connections(NLM_MANAGER *m, NLM_ENUM_CONNS **out)
{
    (void)m;
    if (!out)
        return E_POINTER;
    *out = nullptr;
    MIME_NLM_RESP *resp = nlm_alloc(sizeof(*resp));
    if (!resp)
        return E_OUTOFMEMORY;
    HRESULT hr = query_snapshot(resp);
    if (SUCCEEDED(hr)) {
        *out = enum_conns_create(resp->conns, resp->conn_count, 0);
        if (!*out)
            hr = E_OUTOFMEMORY;
    }
    nlm_free(resp);
    return hr;
}

static HRESULT STDMETHODCALLTYPE mgr_get_connection(NLM_MANAGER *m, GUID id, NLM_CONNECTION **out)
{
    (void)m;
    if (!out)
        return E_POINTER;
    *out = nullptr;
    MIME_NLM_GUID wid;
    guid_to_wire(&id, &wid);
    MIME_NLM_RESP *resp = nlm_alloc(sizeof(*resp));
    if (!resp)
        return E_OUTOFMEMORY;
    HRESULT hr = query_snapshot(resp);
    if (SUCCEEDED(hr)) {
        hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        for (uint32_t i = 0; i < resp->conn_count; i++) {
            if (wire_guid_eq(&resp->conns[i].connection_id, &wid)) {
                *out = connection_create(&resp->conns[i]);
                hr = *out ? S_OK : E_OUTOFMEMORY;
                break;
            }
        }
    }
    nlm_free(resp);
    return hr;
}

static HRESULT STDMETHODCALLTYPE mgr_is_internet(NLM_MANAGER *m, VARIANT_BOOL *out)
{
    (void)m;
    if (!out)
        return E_POINTER;
    MIME_NLM_RESP *resp = nlm_alloc(sizeof(*resp));
    if (!resp)
        return E_OUTOFMEMORY;
    HRESULT hr = query_snapshot(resp);
    if (SUCCEEDED(hr))
        *out = (resp->machine_connectivity & MIME_NLM_CONN_INTERNET_MASK) ? VARIANT_TRUE : VARIANT_FALSE;
    nlm_free(resp);
    return hr;
}

static HRESULT STDMETHODCALLTYPE mgr_is_connected(NLM_MANAGER *m, VARIANT_BOOL *out)
{
    (void)m;
    if (!out)
        return E_POINTER;
    MIME_NLM_RESP *resp = nlm_alloc(sizeof(*resp));
    if (!resp)
        return E_OUTOFMEMORY;
    HRESULT hr = query_snapshot(resp);
    if (SUCCEEDED(hr))
        *out = resp->machine_connectivity ? VARIANT_TRUE : VARIANT_FALSE;
    nlm_free(resp);
    return hr;
}

static HRESULT STDMETHODCALLTYPE mgr_get_connectivity(NLM_MANAGER *m, DWORD *out)
{
    (void)m;
    if (!out)
        return E_POINTER;
    MIME_NLM_RESP *resp = nlm_alloc(sizeof(*resp));
    if (!resp)
        return E_OUTOFMEMORY;
    HRESULT hr = query_snapshot(resp);
    if (SUCCEEDED(hr))
        *out = resp->machine_connectivity;
    nlm_free(resp);
    return hr;
}

static HRESULT STDMETHODCALLTYPE mgr_set_sim(NLM_MANAGER *m, void *info)
{
    (void)m;
    (void)info;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE mgr_clear_sim(NLM_MANAGER *m)
{
    (void)m;
    return E_NOTIMPL;
}

static const void *const g_mgr_vtbl[16] = {
    (void *)mgr_qi,           (void *)mgr_addref,         (void *)mgr_release,         (void *)disp_type_count,
    (void *)disp_type_info,   (void *)disp_ids,           (void *)disp_invoke,         (void *)mgr_get_networks,
    (void *)mgr_get_network,  (void *)mgr_get_connections, (void *)mgr_get_connection, (void *)mgr_is_internet,
    (void *)mgr_is_connected, (void *)mgr_get_connectivity, (void *)mgr_set_sim,       (void *)mgr_clear_sim,
};

static HRESULT manager_create(REFIID iid, void **out)
{
    HANDLE probe_pipe = INVALID_HANDLE_VALUE;
    HRESULT svc_hr = open_service_pipe(&probe_pipe);
    if (FAILED(svc_hr))
        return svc_hr;
    CloseHandle(probe_pipe);

    NLM_MANAGER *m = nlm_alloc(sizeof(*m));
    if (!m)
        return E_OUTOFMEMORY;
    m->vtbl = g_mgr_vtbl;
    m->cpc_vtbl = g_cpc_vtbl;
    m->cost_vtbl = g_cost_vtbl;
    m->refs = 1;
    InitializeSRWLock(&m->lock);
    InitializeConditionVariable(&m->cb_done_cv);

    static const GUID *const cp_iids[CP_COUNT] = {
        &IID_INetworkListManagerEvents_,
        &IID_INetworkEvents_,
        &IID_INetworkConnectionEvents_,
        &IID_INetworkCostManagerEvents_,
    };
    for (int i = 0; i < CP_COUNT; i++) {
        m->cps[i].vtbl = g_cp_vtbl;
        m->cps[i].owner = m;
        m->cps[i].kind = i;
        m->cps[i].iid = cp_iids[i];
    }

    InterlockedIncrement(&g_module_locks);
    HRESULT hr = mgr_qi(m, iid, out);
    mgr_release(m);
    return hr;
}

/* ------------------------------------------------------------------ Class Factory & DLL Entry */

static HRESULT STDMETHODCALLTYPE fac_qi(IClassFactory *f, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IClassFactory)) {
        *out = f;
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE fac_addref(IClassFactory *f)
{
    (void)f;
    return 2;
}
static ULONG STDMETHODCALLTYPE fac_release(IClassFactory *f)
{
    (void)f;
    return 1;
}
static HRESULT STDMETHODCALLTYPE fac_create(IClassFactory *f, IUnknown *outer, REFIID iid, void **out)
{
    (void)f;
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    return manager_create(iid, out);
}
static HRESULT STDMETHODCALLTYPE fac_lock(IClassFactory *f, BOOL lock)
{
    (void)f;
    if (lock)
        InterlockedIncrement(&g_module_locks);
    else
        InterlockedDecrement(&g_module_locks);
    return S_OK;
}
static const IClassFactoryVtbl g_fac_vtbl = {fac_qi, fac_addref, fac_release, fac_create, fac_lock};
static IClassFactory g_fac = {&g_fac_vtbl};

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(instance);
    return TRUE;
}

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualGUID(clsid, &CLSID_NetworkListManager_))
        return CLASS_E_CLASSNOTAVAILABLE;
    return fac_qi(&g_fac, iid, out);
}

HRESULT WINAPI DllCanUnloadNow(void)
{
    return InterlockedCompareExchange(&g_module_locks, 0, 0) == 0 ? S_OK : S_FALSE;
}
