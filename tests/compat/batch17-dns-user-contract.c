/*
 * Batch 17B Non-Admin User Isolation Contract Test (x64 & x86):
 * Verifies an unprivileged user can resolve names through Dnscache,
 * and receives ERROR_ACCESS_DENIED when attempting to read or flush
 * the machine-wide DNS cache table.
 */
#include <mime/win32/winbase.h>

typedef LONG DNS_STATUS;
typedef struct DNS_RPC_CACHE_ENTRY {
    struct DNS_RPC_CACHE_ENTRY *pNext;
    WCHAR *pszName;
    WORD wType;
    WORD wDataLength;
    WORD wFlags;
} DNS_RPC_CACHE_ENTRY;

#define DNS_TYPE_A 0x0001
#define DnsFreeRecordList 1

typedef DNS_STATUS(WINAPI *FN_DNS_QUERY_W)(PCWSTR, WORD, DWORD, PVOID, PVOID *, PVOID *);
typedef void(WINAPI *FN_DNS_FREE)(PVOID, int);
typedef BOOL(WINAPI *FN_DNS_FLUSH)(void);
typedef BOOL(WINAPI *FN_DNS_FLUSH_W)(PCWSTR);
typedef DNS_STATUS(WINAPI *FN_DNS_GET_TABLE_EX)(ULONG64, DNS_RPC_CACHE_ENTRY **);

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

void mainCRTStartup(void)
{
    HMODULE m = LoadLibraryW(L"dnsapi.dll");
    check(m != nullptr, "load dnsapi.dll");
    if (!m)
        ExitProcess(1);

    FN_DNS_QUERY_W q = (FN_DNS_QUERY_W)GetProcAddress(m, "DnsQuery_W");
    FN_DNS_FREE df = (FN_DNS_FREE)GetProcAddress(m, "DnsFree");
    FN_DNS_FLUSH fl = (FN_DNS_FLUSH)GetProcAddress(m, "DnsFlushResolverCache");
    FN_DNS_FLUSH_W fle = (FN_DNS_FLUSH_W)GetProcAddress(m, "DnsFlushResolverCacheEntry_W");
    FN_DNS_GET_TABLE_EX gt = (FN_DNS_GET_TABLE_EX)GetProcAddress(m, "DnsGetCacheDataTableEx");

    /* Standard user can resolve localhost and external names through Dnscache */
    PVOID rec = nullptr;
    check(q && q(L"localhost", DNS_TYPE_A, 0, nullptr, &rec, nullptr) == ERROR_SUCCESS && rec != nullptr,
          "standard user resolves localhost");
    if (rec)
        df(rec, DnsFreeRecordList);

    rec = nullptr;
    check(q && q(L"www.msftconnecttest.com", DNS_TYPE_A, 0, nullptr, &rec, nullptr) == ERROR_SUCCESS && rec != nullptr,
          "standard user resolves external name via Dnscache");
    if (rec)
        df(rec, DnsFreeRecordList);

    /* Standard user denied cache dump and cache flush */
    DNS_RPC_CACHE_ENTRY *tbl = (DNS_RPC_CACHE_ENTRY *)1;
    check(gt && gt(0, &tbl) == ERROR_ACCESS_DENIED && tbl == nullptr,
          "standard user denied DnsGetCacheDataTableEx");

    SetLastError(0);
    check(fl && !fl() && GetLastError() == ERROR_ACCESS_DENIED,
          "standard user denied DnsFlushResolverCache with ERROR_ACCESS_DENIED");

    SetLastError(0);
    check(fle && !fle(L"www.msftconnecttest.com") && GetLastError() == ERROR_ACCESS_DENIED,
          "standard user denied DnsFlushResolverCacheEntry_W with ERROR_ACCESS_DENIED");

    check(!failures, "REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
