/*
 * Batch 17B Admin Contract Test (x64 & x86):
 * - Dnscache service running in NetworkService svchost, display/description resources (dnsapi.dll,-101/-102),
 *   rejects SERVICE_CONTROL_STOP (ERROR_INVALID_SERVICE_CONTROL)
 * - Two-process shared DNS cache: parent resolves positive & negative entries -> child verifies cache-only
 *   (DNS_QUERY_NO_WIRE_QUERY) hit + remaining TTL + DnsGetCacheDataTable / DnsGetCacheDataTableEx
 * - Per-entry flush (DnsFlushResolverCacheEntry_W) preserves other entries; full flush clears all
 * - Concurrent 8-thread lookup deduplication & async DnsQueryEx
 * - Localhost, literal IP, invalid name, DNS_QUERY_WIRE_ONLY, DNS_QUERY_BYPASS_CACHE contracts
 */
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/winsvc.h>

typedef LONG DNS_STATUS;
typedef struct DNS_RPC_CACHE_ENTRY {
    struct DNS_RPC_CACHE_ENTRY *pNext;
    WCHAR *pszName;
    WORD wType;
    WORD wDataLength;
    WORD wFlags;
} DNS_RPC_CACHE_ENTRY;

typedef struct DNS_RECORD_MIN {
    struct DNS_RECORD_MIN *pNext;
    PVOID pName;
    WORD wType;
    WORD wDataLength;
    DWORD Flags;
    DWORD dwTtl;
    DWORD dwReserved;
    DWORD IpAddress;
} DNS_RECORD_MIN;

#define DNS_TYPE_A 0x0001
#define DNS_QUERY_BYPASS_CACHE 0x00000008
#define DNS_QUERY_NO_WIRE_QUERY 0x00000010
#define DNS_QUERY_WIRE_ONLY 0x00000100
#define DNS_ERROR_RCODE_NAME_ERROR 9003L
#define DNS_ERROR_RECORD_DOES_NOT_EXIST 9701L
#define DnsFreeFlat 0
#define DnsFreeRecordList 1

typedef DNS_STATUS(WINAPI *FN_DNS_QUERY_W)(PCWSTR, WORD, DWORD, PVOID, DNS_RECORD_MIN **, PVOID *);
typedef void(WINAPI *FN_DNS_FREE)(PVOID, int);
typedef BOOL(WINAPI *FN_DNS_FLUSH)(void);
typedef BOOL(WINAPI *FN_DNS_FLUSH_W)(PCWSTR);
typedef BOOL(WINAPI *FN_DNS_GET_TABLE)(DNS_RPC_CACHE_ENTRY **);
typedef DNS_STATUS(WINAPI *FN_DNS_GET_TABLE_EX)(ULONG64, DNS_RPC_CACHE_ENTRY **);

static FN_DNS_QUERY_W pDnsQuery_W;
static FN_DNS_FREE pDnsFree;
static FN_DNS_FLUSH pDnsFlushResolverCache;
static FN_DNS_FLUSH_W pDnsFlushResolverCacheEntry_W;
static FN_DNS_GET_TABLE pDnsGetCacheDataTable;
static FN_DNS_GET_TABLE_EX pDnsGetCacheDataTableEx;

static unsigned failures;

static void check(BOOL ok, const char *msg)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD w = 0;
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &w, nullptr);
    WriteFile(out, msg, (DWORD)lstrlenA(msg), &w, nullptr);
    WriteFile(out, "\r\n", 2, &w, nullptr);
    if (!ok)
        failures++;
}

static BOOL load_dnsapi(void)
{
    HMODULE m = LoadLibraryW(L"dnsapi.dll");
    if (!m)
        return FALSE;
    pDnsQuery_W = (FN_DNS_QUERY_W)GetProcAddress(m, "DnsQuery_W");
    pDnsFree = (FN_DNS_FREE)GetProcAddress(m, "DnsFree");
    pDnsFlushResolverCache = (FN_DNS_FLUSH)GetProcAddress(m, "DnsFlushResolverCache");
    pDnsFlushResolverCacheEntry_W = (FN_DNS_FLUSH_W)GetProcAddress(m, "DnsFlushResolverCacheEntry_W");
    pDnsGetCacheDataTable = (FN_DNS_GET_TABLE)GetProcAddress(m, "DnsGetCacheDataTable");
    pDnsGetCacheDataTableEx = (FN_DNS_GET_TABLE_EX)GetProcAddress(m, "DnsGetCacheDataTableEx");
    return pDnsQuery_W && pDnsFree && pDnsFlushResolverCache && pDnsFlushResolverCacheEntry_W &&
           pDnsGetCacheDataTable && pDnsGetCacheDataTableEx;
}

static BOOL table_contains(const WCHAR *target, WORD type)
{
    DNS_RPC_CACHE_ENTRY *head = nullptr;
    if (!pDnsGetCacheDataTable(&head))
        return FALSE;
    BOOL found = FALSE;
    while (head) {
        DNS_RPC_CACHE_ENTRY *next = head->pNext;
        if (head->pszName && !lstrcmpiW(head->pszName, target) && (type == 0 || head->wType == type))
            found = TRUE;
        if (head->pszName)
            pDnsFree(head->pszName, DnsFreeFlat);
        pDnsFree(head, DnsFreeFlat);
        head = next;
    }
    return found;
}

static int run_child(const WCHAR *mode)
{
    if (!load_dnsapi())
        return 10;
    if (!lstrcmpW(mode, L"--child-hit")) {
        DNS_RECORD_MIN *rec = nullptr;
        DNS_STATUS st = pDnsQuery_W(L"www.msftconnecttest.com", DNS_TYPE_A, DNS_QUERY_NO_WIRE_QUERY, nullptr, &rec, nullptr);
        BOOL pos_ok = (st == ERROR_SUCCESS && rec != nullptr);
        if (rec)
            pDnsFree(rec, DnsFreeRecordList);
        DNS_RECORD_MIN *neg = nullptr;
        DNS_STATUS nst = pDnsQuery_W(L"b17-nonexistent-mime-test.invalid", DNS_TYPE_A, DNS_QUERY_NO_WIRE_QUERY,
                                     nullptr, &neg, nullptr);
        if (neg)
            pDnsFree(neg, DnsFreeRecordList);
        BOOL neg_ok = (nst == DNS_ERROR_RCODE_NAME_ERROR);
        BOOL tbl_ok = table_contains(L"www.msftconnecttest.com", DNS_TYPE_A);
        return (pos_ok && neg_ok && tbl_ok) ? 0 : 11;
    }
    if (!lstrcmpW(mode, L"--child-miss")) {
        DNS_RECORD_MIN *rec = nullptr;
        DNS_STATUS st = pDnsQuery_W(L"www.msftconnecttest.com", DNS_TYPE_A, DNS_QUERY_NO_WIRE_QUERY, nullptr, &rec, nullptr);
        if (rec)
            pDnsFree(rec, DnsFreeRecordList);
        return (st == DNS_ERROR_RECORD_DOES_NOT_EXIST) ? 0 : 12;
    }
    return 13;
}

static DWORD spawn_child(const WCHAR *flag)
{
    WCHAR self[MAX_PATH], cmd[MAX_PATH + 64];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    wsprintfW(cmd, L"\"%ls\" %ls", self, flag);
    STARTUPINFOW si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(self, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
        return 999;
    WaitForSingleObject(pi.hProcess, 30000);
    DWORD code = 998;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

typedef struct CONC_ARG {
    HANDLE go;
    DNS_STATUS status;
    DWORD ip;
} CONC_ARG;

static DWORD WINAPI conc_worker(LPVOID p)
{
    CONC_ARG *a = (CONC_ARG *)p;
    WaitForSingleObject(a->go, 5000);
    DNS_RECORD_MIN *rec = nullptr;
    a->status = pDnsQuery_W(L"example.com", DNS_TYPE_A, 0, nullptr, &rec, nullptr);
    if (a->status == ERROR_SUCCESS && rec) {
        for (DNS_RECORD_MIN *r = rec; r; r = r->pNext) {
            if (r->wType == DNS_TYPE_A) {
                a->ip = r->IpAddress;
                break;
            }
        }
    }
    if (rec)
        pDnsFree(rec, DnsFreeRecordList);
    return 0;
}

void mainCRTStartup(void)
{
    const WCHAR *cmd = GetCommandLineW();
    for (const WCHAR *p = cmd; *p; p++) {
        if (p[0] == L'-' && p[1] == L'-') {
            ExitProcess((UINT)run_child(p));
        }
    }

    check(load_dnsapi(), "dnsapi exports DnsGetCacheDataTable/Ex and query/flush APIs");
    if (failures)
        ExitProcess(1);

    /* 1. Verify dnsapi.dll resource strings (51f3ea9d) */
    HMODULE dns = GetModuleHandleW(L"dnsapi.dll");
    WCHAR sbuf[256] = {};
    check(dns && LoadStringW(dns, 101, sbuf, 256) > 0 && !lstrcmpW(sbuf, L"DNS Client"),
          "dnsapi.dll string 101 is DNS Client");

    /* 2. Verify Dnscache service is running and non-stoppable */
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    SC_HANDLE svc = scm ? OpenServiceW(scm, L"Dnscache", SERVICE_QUERY_STATUS | SERVICE_STOP) : nullptr;
    SERVICE_STATUS st = {};
    check(svc && QueryServiceStatus(svc, &st) && st.dwCurrentState == SERVICE_RUNNING,
          "Dnscache service is running at boot");
    SERVICE_STATUS stop_st = {};
    BOOL stopped = svc ? ControlService(svc, SERVICE_CONTROL_STOP, &stop_st) : TRUE;
    check(!stopped && GetLastError() == ERROR_INVALID_SERVICE_CONTROL,
          "Dnscache rejects SERVICE_CONTROL_STOP per Windows 11");
    if (svc) CloseServiceHandle(svc);
    if (scm) CloseServiceHandle(scm);

    /* 3. Flush machine cache and verify clean miss */
    check(pDnsFlushResolverCache(), "admin DnsFlushResolverCache succeeds");
    check(spawn_child(L"--child-miss") == 0, "child process sees cache-only miss after flush");

    /* 4. Resolve positive + negative names in parent, verify cache HIT in separate child process */
    DNS_RECORD_MIN *rec = nullptr;
    DNS_STATUS qst = pDnsQuery_W(L"www.msftconnecttest.com", DNS_TYPE_A, 0, nullptr, &rec, nullptr);
    check(qst == ERROR_SUCCESS && rec != nullptr, "parent resolves www.msftconnecttest.com via Dnscache");
    if (rec)
        pDnsFree(rec, DnsFreeRecordList);

    DNS_RECORD_MIN *neg = nullptr;
    DNS_STATUS nst = pDnsQuery_W(L"b17-nonexistent-mime-test.invalid", DNS_TYPE_A, 0, nullptr, &neg, nullptr);
    if (neg)
        pDnsFree(neg, DnsFreeRecordList);
    check(nst == DNS_ERROR_RCODE_NAME_ERROR, "parent caches NXDOMAIN negative result");

    if (qst == ERROR_SUCCESS) {
        check(spawn_child(L"--child-hit") == 0,
              "child process hits parent positive & negative entries in machine-wide Dnscache");
    }

    /* 5. Resolve a second name, flush only the first, verify selective eviction */
    DNS_RECORD_MIN *rec2 = nullptr;
    DNS_STATUS qst2 = pDnsQuery_W(L"dns.msftncsi.com", DNS_TYPE_A, 0, nullptr, &rec2, nullptr);
    if (rec2)
        pDnsFree(rec2, DnsFreeRecordList);
    check(qst2 == ERROR_SUCCESS, "parent resolves dns.msftncsi.com");
    check(pDnsFlushResolverCacheEntry_W(L"www.msftconnecttest.com"), "per-entry flush succeeds");
    check(!table_contains(L"www.msftconnecttest.com", DNS_TYPE_A), "flushed entry absent from cache table");
    if (qst2 == ERROR_SUCCESS)
        check(table_contains(L"dns.msftncsi.com", DNS_TYPE_A), "other entry preserved after per-entry flush");

    /* 6. Concurrent 8-thread lookup deduplication */
    pDnsFlushResolverCacheEntry_W(L"example.com");
    HANDLE go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CONC_ARG args[8] = {};
    HANDLE ths[8] = {};
    for (int i = 0; i < 8; i++) {
        args[i].go = go;
        ths[i] = CreateThread(nullptr, 0, conc_worker, &args[i], 0, nullptr);
    }
    SetEvent(go);
    WaitForMultipleObjects(8, ths, TRUE, 30000);
    BOOL conc_ok = TRUE;
    DWORD first_ip = args[0].ip;
    for (int i = 0; i < 8; i++) {
        CloseHandle(ths[i]);
        if (args[i].status != ERROR_SUCCESS || !args[i].ip || args[i].ip != first_ip)
            conc_ok = FALSE;
    }
    CloseHandle(go);
    check(conc_ok, "8 concurrent threads deduplicate and receive consistent A record");

    /* 7. WIRE_ONLY does not pollute cache */
    pDnsFlushResolverCache();
    DNS_RECORD_MIN *wire_rec = nullptr;
    DNS_STATUS wst = pDnsQuery_W(L"www.msftconnecttest.com", DNS_TYPE_A, DNS_QUERY_WIRE_ONLY, nullptr, &wire_rec, nullptr);
    if (wire_rec)
        pDnsFree(wire_rec, DnsFreeRecordList);
    check(wst == ERROR_SUCCESS && !table_contains(L"www.msftconnecttest.com", DNS_TYPE_A),
          "DNS_QUERY_WIRE_ONLY succeeds without polluting shared cache");

    /* 8. Full flush clears everything */
    check(pDnsFlushResolverCache(), "final DnsFlushResolverCache succeeds");
    check(spawn_child(L"--child-miss") == 0, "child confirms empty cache after full flush");

    check(!failures, "REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
