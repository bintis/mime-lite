#include <mime/win32/winbase.h>

/*
 * Quark 7.6 SecurityGuardSDK64.dll imports WTSEnumerateSessionsA (the ANSI entry point, not W), and refused to load
 * with STATUS_ENTRYPOINT_NOT_FOUND (c0000139) when only the W form existed. This contract checks both forms.
 * Link kernel32 and wtsapi32.
 */

#undef memset
void *memset(void *dst, int byte, SIZE_T count)
{
    volatile UCHAR *p = dst;
    for (SIZE_T i = 0; i < count; i++)
        p[i] = (UCHAR)byte;
    return dst;
}

typedef struct {
    DWORD SessionId;
    char *pWinStationName;
    int State;
} SESSION_INFOA;

typedef struct {
    DWORD SessionId;
    WCHAR *pWinStationName;
    int State;
} SESSION_INFOW;

__declspec(dllimport) BOOL WINAPI WTSEnumerateSessionsA(HANDLE server, DWORD reserved, DWORD version,
                                                        SESSION_INFOA **sessions, DWORD *count);
__declspec(dllimport) BOOL WINAPI WTSEnumerateSessionsW(HANDLE server, DWORD reserved, DWORD version,
                                                        SESSION_INFOW **sessions, DWORD *count);
__declspec(dllimport) void WINAPI WTSFreeMemory(void *memory);

static int g_failed;
static void text(const char *s)
{
    DWORD n = 0, wrote;
    while (s[n])
        n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &wrote, nullptr);
}
static void check(BOOL ok, const char *name)
{
    text(ok ? "PASS " : "FAIL ");
    text(name);
    text("\r\n");
    if (!ok)
        g_failed = 1;
}

void mainCRTStartup(void)
{
    SESSION_INFOA *a = nullptr;
    DWORD na = 0;
    BOOL ok = WTSEnumerateSessionsA(nullptr, 0, 1, &a, &na);
    BOOL shaped = ok && a && na >= 1 && na <= 8;
    for (DWORD i = 0; shaped && i < na; i++)
        shaped = a[i].pWinStationName && a[i].pWinStationName[0];
    check(shaped, "security guard's ANSI WTSEnumerateSessionsA enumerates named sessions");
    DWORD first = shaped ? a[0].SessionId : 0;
    if (ok)
        WTSFreeMemory(a);

    SESSION_INFOA *again = nullptr;
    DWORD nb = 0;
    BOOL repeat = WTSEnumerateSessionsA(nullptr, 0, 1, &again, &nb) && again && nb == na && nb >= 1 &&
                  again[0].SessionId == first;
    if (repeat && nb == na)
        repeat = again[nb - 1].pWinStationName && again[nb - 1].pWinStationName[0];
    check(repeat, "repeated ANSI enumeration is stable after WTSFreeMemory");
    if (again)
        WTSFreeMemory(again);

    SESSION_INFOW *w = nullptr;
    DWORD nw = 0;
    BOOL wide = WTSEnumerateSessionsW(nullptr, 0, 1, &w, &nw) && w && nw >= 1 && w[nw - 1].pWinStationName &&
                w[nw - 1].pWinStationName[0];
    check(wide, "wide WTSEnumerateSessionsW remains available");
    if (w)
        WTSFreeMemory(w);

    text(g_failed ? "FAIL QUARK SECURITYGUARD WTS REGRESSION\n" : "REGRESSION PASS\r\n");
    ExitProcess(g_failed);
}
