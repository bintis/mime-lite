#include <mime/win32/winbase.h>
#include <mime/nt.h>

typedef struct NODE {
    DWORD Type, Status;
    union {
        struct { WCHAR Name[128]; LARGE_INTEGER Timeout; BOOL Alertable; } Lock;
        struct { DWORD Pid, Tid, WaitTime, Switches; } Thread;
    };
} NODE;
MIME_STATIC_ASSERT(sizeof(NODE) == 280, "WCT node ABI");

typedef void (CALLBACK *WCT_CALLBACK)(HANDLE, ULONG_PTR, DWORD, PDWORD, NODE *, PBOOL);
typedef HANDLE (WINAPI *OPEN)(DWORD, WCT_CALLBACK);
typedef void (WINAPI *CLOSE)(HANDLE);
typedef BOOL (WINAPI *GET)(HANDLE, ULONG_PTR, DWORD, DWORD, PDWORD, NODE *, PBOOL);
typedef void (WINAPI *REG)(PVOID, PVOID);
typedef NTSTATUS (NTAPI *QUERY_MUTANT)(HANDLE, ULONG, PVOID, ULONG, PULONG);

static unsigned failures;
static CLOSE close_session;
static GET get_chain;

static void check(BOOL ok, const char *text)
{
    DWORD n = 0, written;
    while (text[n])
        n++;
    HANDLE out = GetStdHandle((DWORD)-11);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, text, n, &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

static void query_mutant(void)
{
    QUERY_MUTANT query = (QUERY_MUTANT)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryMutant");
    HANDLE mutex = CreateMutexW(nullptr, TRUE, nullptr);
    check(query && mutex, "NtQueryMutant export and owned mutex");
    if (query && mutex) {
        CLIENT_ID owner = {};
        ULONG length = 0;
        check(NT_SUCCESS(query(mutex, 1, &owner, sizeof(owner), &length)) && length == sizeof(owner) &&
                  (ULONG_PTR)owner.UniqueThread == GetCurrentThreadId() &&
                  (ULONG_PTR)owner.UniqueProcess == GetCurrentProcessId(), "owned mutex client ID and returned size");
        struct { LONG Count; BOOLEAN Mine, Abandoned; } basic;
        check(NT_SUCCESS(query(mutex, 0, &basic, sizeof(basic), &length)) && length == sizeof(basic) &&
                  basic.Count == 0 && basic.Mine && !basic.Abandoned, "owned mutex basic information");
        check(query(mutex, 1, &owner, sizeof(owner) - 1, nullptr) == STATUS_INFO_LENGTH_MISMATCH &&
                  query(mutex, 2, &owner, sizeof(owner), nullptr) == STATUS_INVALID_INFO_CLASS,
              "mutant rejects wrong length and class");
        HANDLE wait_only = nullptr;
        BOOL duplicated = DuplicateHandle(GetCurrentProcess(), mutex, GetCurrentProcess(), &wait_only,
                                           SYNCHRONIZE, FALSE, 0);
        check(duplicated && query(wait_only, 1, &owner, sizeof(owner), nullptr) == STATUS_ACCESS_DENIED,
              "mutant query requires MUTANT_QUERY_STATE");
        if (wait_only)
            CloseHandle(wait_only);
        ReleaseMutex(mutex);
        check(NT_SUCCESS(query(mutex, 1, &owner, sizeof(owner), nullptr)) &&
                  !owner.UniqueThread && !owner.UniqueProcess, "released mutex has no owner");
    }
    if (mutex)
        CloseHandle(mutex);
}

#ifndef _WIN64
static DWORD CALLBACK mutex_waiter(PVOID mutex)
{
    if (WaitForSingleObject(mutex, 5000) == WAIT_OBJECT_0)
        ReleaseMutex(mutex);
    return 0;
}

static DWORD CALLBACK cs_waiter(PVOID section)
{
    EnterCriticalSection(section);
    LeaveCriticalSection(section);
    return 0;
}

static DWORD CALLBACK self_waiter(PVOID unused)
{
    WaitForSingleObject(GetCurrentThread(), 2500);
    return 0;
}

/* A worker may not have reached its wait on the first snapshot. */
static BOOL find_chain(HANDLE session, DWORD tid, DWORD lock_type, BOOL cycle, NODE *nodes)
{
    for (unsigned i = 0; i < 60; i++) {
        DWORD n = 16;
        BOOL deadlock = FALSE;
        if (get_chain(session, 0, 0, tid, &n, nodes, &deadlock) && n == 3 && deadlock == cycle &&
            nodes[0].Type == 8 && nodes[0].Status == 3 && nodes[0].Thread.Tid == tid &&
            nodes[1].Type == lock_type && nodes[1].Status == 6 && nodes[2].Type == 8 &&
            nodes[2].Thread.Tid == (cycle ? tid : GetCurrentThreadId()))
            return TRUE;
        Sleep(10);
    }
    return FALSE;
}

typedef struct ASYNC_RESULT {
    HANDLE Done;
    DWORD Tid;
    BOOL Result;
} ASYNC_RESULT;

static void CALLBACK on_chain(HANDLE session, ULONG_PTR context, DWORD error, PDWORD n, NODE *nodes, PBOOL cycle)
{
    ASYNC_RESULT *result = (ASYNC_RESULT *)context;
    result->Result = !error && *n >= 1 && !*cycle && nodes[0].Type == 8 && nodes[0].Thread.Tid == result->Tid;
    close_session(session); /* A callback may close its own session without deadlocking. */
    SetEvent(result->Done);
}

static void traversal(OPEN open_session)
{
    HANDLE session = open_session(0, nullptr);
    check(session != nullptr, "x86 provider opens a session");
    if (!session)
        return;
    NODE nodes[16];
    DWORD n = 16;
    BOOL cycle = TRUE;
    DWORD self = GetCurrentThreadId();
    check(get_chain(session, 0, 0, self, &n, nodes, &cycle) && n == 1 && !cycle && nodes[0].Type == 8 &&
              nodes[0].Status == 2 && nodes[0].Thread.Tid == self, "running thread has one node");
    n = 0;
    check(!get_chain(session, 0, 0, self, &n, nodes, &cycle) && GetLastError() == ERROR_INVALID_PARAMETER,
          "zero capacity rejected");

    HANDLE mutex = CreateMutexW(nullptr, TRUE, nullptr);
    DWORD tid;
    HANDLE waiter = mutex ? CreateThread(nullptr, 0, mutex_waiter, mutex, 0, &tid) : nullptr;
    BOOL mutex_chain = waiter && find_chain(session, tid, 3, FALSE, nodes);
    check(mutex_chain, "waiter follows a mutex to its owner");
    if (mutex_chain) {
        n = 1;
        cycle = TRUE;
        nodes[1].Type = 0x12345678;
        check(!get_chain(session, 0, 0, tid, &n, nodes, &cycle) && GetLastError() == ERROR_MORE_DATA && n == 3 &&
                  !cycle && nodes[1].Type == 0x12345678, "short buffer returns required size without overrunning it");
    }
    if (mutex)
        ReleaseMutex(mutex);
    if (waiter) {
        WaitForSingleObject(waiter, 6000);
        CloseHandle(waiter);
    }
    if (mutex)
        CloseHandle(mutex);

    CRITICAL_SECTION section;
    InitializeCriticalSection(&section);
    EnterCriticalSection(&section);
    waiter = CreateThread(nullptr, 0, cs_waiter, &section, 0, &tid);
    check(waiter && find_chain(session, tid, 1, FALSE, nodes), "contended critical section names its owner");
    LeaveCriticalSection(&section);
    if (waiter) {
        if (WaitForSingleObject(waiter, 5000) != WAIT_OBJECT_0) {
            check(FALSE, "critical section worker completed");
            ExitProcess(1);
        }
        CloseHandle(waiter);
    }
    DeleteCriticalSection(&section);

    waiter = CreateThread(nullptr, 0, self_waiter, nullptr, 0, &tid);
    check(waiter && find_chain(session, tid, 6, TRUE, nodes), "thread self-wait is reported as a cycle");
    if (waiter) {
        WaitForSingleObject(waiter, 3000);
        CloseHandle(waiter);
    }
    close_session(session);

    ASYNC_RESULT result = {.Done = CreateEventW(nullptr, TRUE, FALSE, nullptr), .Tid = self};
    session = open_session(1, on_chain);
    n = 16;
    BOOL pending = session && result.Done && !get_chain(session, (ULONG_PTR)&result, 0, self, &n, nodes, &cycle) &&
                   GetLastError() == ERROR_IO_PENDING;
    check(pending, "async chain returns pending");
    if (pending && WaitForSingleObject(result.Done, 5000) != WAIT_OBJECT_0) {
        check(FALSE, "async callback completed without self-close deadlock");
        ExitProcess(1);
    }
    if (pending)
        check(result.Result, "async callback receives the requested chain");
    else if (session)
        close_session(session);
    if (result.Done)
        CloseHandle(result.Done);
}
#endif

void mainCRTStartup(void)
{
    HMODULE m = LoadLibraryW(L"advapi32.dll");
    OPEN open_session = (OPEN)GetProcAddress(m, "OpenThreadWaitChainSession");
    close_session = (CLOSE)GetProcAddress(m, "CloseThreadWaitChainSession");
    get_chain = (GET)GetProcAddress(m, "GetThreadWaitChain");
    REG register_callback = (REG)GetProcAddress(m, "RegisterWaitChainCOMCallback");
    check(open_session && close_session && get_chain && register_callback, "WCT four exports");
    if (!open_session || !close_session || !get_chain || !register_callback)
        ExitProcess(1);
    check(!open_session(2, nullptr) && GetLastError() == ERROR_INVALID_PARAMETER, "invalid flags");
    check(!open_session(1, nullptr) && GetLastError() == ERROR_INVALID_PARAMETER, "async requires callback");
    DWORD n = 7;
    BOOL cycle = TRUE;
    check(!get_chain(nullptr, 0, 0, GetCurrentThreadId(), &n, (NODE *)1, &cycle) &&
              GetLastError() == ERROR_INVALID_HANDLE && n == 7 && cycle, "invalid session leaves outputs untouched");
    close_session(nullptr);
    check(GetLastError() == ERROR_INVALID_HANDLE, "close absent session");
    register_callback((PVOID)1, (PVOID)1);
#ifdef _WIN64
    check(!open_session(0, nullptr) && GetLastError() == ERROR_NOT_SUPPORTED, "native WCT remains unsupported");
    check(!open_session(1, (WCT_CALLBACK)1) && GetLastError() == ERROR_NOT_SUPPORTED,
          "native WCT does not issue fake callbacks");
#else
    traversal(open_session);
#endif
    query_mutant();
    check(!failures, "REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
