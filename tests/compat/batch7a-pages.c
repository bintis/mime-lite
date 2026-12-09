/* Bounded normal allocation workload for PFN-cache changes. The isolation harness
 * observes the subsequent quiet sweep in the VMM log; this program never forces
 * host memory pressure or treats its own completion as proof of a sweep. */
#include <mime/win32/winbase.h>

#define WORKERS 4
#define ROUNDS 6
#define BYTES (4u * 1024u * 1024u)
static HANDLE start;
static DWORD WINAPI allocate(LPVOID arg)
{
    ULONG_PTR id = (ULONG_PTR)arg;
    if (WaitForSingleObject(start, 5000) != WAIT_OBJECT_0)
        return 1;
    for (unsigned round = 0; round < ROUNDS; ++round) {
        volatile BYTE *p = VirtualAlloc(0, BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!p)
            return 2;
        for (unsigned k = 0; k < BYTES; k += 4096)
            p[k] = (BYTE)(1 + id + round + (k >> 12));
        BOOL ok = TRUE;
        for (unsigned k = 0; k < BYTES; k += 4096)
            if (p[k] != (BYTE)(1 + id + round + (k >> 12)))
                ok = FALSE;
        if (!VirtualFree((PVOID)p, 0, MEM_RELEASE) || !ok)
            return 3;
    }
    return 0;
}
static void text(const char *s)
{
    DWORD n = 0, w;
    while (s[n]) ++n;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, 0);
}
static void number(DWORD n)
{
    char buf[11];
    unsigned i = sizeof(buf) - 1;
    buf[i] = 0;
    do { buf[--i] = '0' + n % 10; } while ((n /= 10));
    text(buf + i);
}
void mainCRTStartup(void)
{
    HANDLE threads[WORKERS];
    LARGE_INTEGER t0, t1, freq;
    start = CreateEventW(0, TRUE, FALSE, 0);
    BOOL ok = start && QueryPerformanceFrequency(&freq) && freq.QuadPart > 0;
    unsigned count = 0;
    while (ok && count < WORKERS) {
        threads[count] = CreateThread(0, 0, allocate, (void *)(ULONG_PTR)count, 0, 0);
        if (!threads[count]) ok = FALSE; else ++count;
    }
    QueryPerformanceCounter(&t0);
    if (!SetEvent(start)) ok = FALSE;
    for (unsigned i = 0; i < count; ++i) {
        DWORD rc = 1;
        if (WaitForSingleObject(threads[i], 10000) != WAIT_OBJECT_0 || !GetExitCodeThread(threads[i], &rc) || rc)
            ok = FALSE;
        CloseHandle(threads[i]);
    }
    QueryPerformanceCounter(&t1);
    if (start) CloseHandle(start);
    if (ok) {
        text("page-work ticks="); number((DWORD)(t1.QuadPart - t0.QuadPart)); text(" hz="); number((DWORD)freq.QuadPart);
        text(" peak_mib=16 total_mib=96\r\nREGRESSION PASS\r\n");
    } else text("FAIL page alloc, recovery or worker completion\r\n");
    ExitProcess(ok ? 0 : 1);
}
