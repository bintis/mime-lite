/* Best-effort wait chain traversal for the 32-bit advapi32. */
#ifndef _WIN64
#include "advapi32_private.h"

#define WCT_ASYNC_OPEN_FLAG 1u
#define WCT_OUT_OF_PROC_FLAG 1u
#define WCT_FLAGS 0xFu
#define WCT_MAX_NODE_COUNT 16u
#define THREAD_LAST_SYSTEM_CALL ((THREADINFOCLASS)21)
#define STATE_WAITING 5
#define WAIT_USER_REQUEST 6

enum {
    WctCriticalSectionType = 1, WctSendMessageType = 2, WctMutexType = 3,
    WctThreadWaitType = 6, WctProcessWaitType = 7, WctThreadType = 8,
    WctStatusNoAccess = 1, WctStatusRunning = 2, WctStatusBlocked = 3, WctStatusPidOnly = 4,
    WctStatusOwned = 6, WctStatusNotOwned = 7, WctStatusAbandoned = 8,
};

typedef struct WAITCHAIN_NODE_INFO {
    DWORD ObjectType;
    DWORD ObjectStatus;
    union {
        struct { WCHAR ObjectName[128]; LARGE_INTEGER Timeout; BOOL Alertable; } LockObject;
        struct { DWORD ProcessId, ThreadId, WaitTime, ContextSwitches; } ThreadObject;
    };
} WAITCHAIN_NODE_INFO;
MIME_STATIC_ASSERT(sizeof(WAITCHAIN_NODE_INFO) == 280, "wait chain node");

typedef void(CALLBACK *PWAITCHAINCALLBACK)(HANDLE session, DWORD_PTR context, DWORD status, LPDWORD count,
                                           WAITCHAIN_NODE_INFO *nodes, LPBOOL cycle);

typedef struct WCT_SESSION WCT_SESSION;
typedef struct WCT_QUERY {
    WCT_SESSION *Session;
    DWORD_PTR Context;
    DWORD Flags, Tid, Capacity;
    LPDWORD Count;
    WAITCHAIN_NODE_INFO *Nodes;
    LPBOOL Cycle;
    /* Linked under g_lock only while this query's callback is running. */
    struct WCT_QUERY *Next;
    DWORD CallbackTid;
} WCT_QUERY;

struct WCT_SESSION {
    WCT_SESSION *Next;
    WCT_QUERY *Callbacks;
    PWAITCHAINCALLBACK Callback;
    DWORD Flags, Refs;
    BOOL Closed;
    HANDLE Idle;
};

typedef struct CLIENT {
    HANDLE Thread, Process;
    DWORD Pid, Tid;
} CLIENT;

typedef struct LAST_CALL {
    ULONG FirstArgument;
    USHORT SystemCallNumber, Pad;
    ULONG64 WaitTime;
} LAST_CALL;
MIME_STATIC_ASSERT(sizeof(LAST_CALL) == 16, "x86 thread last system call");

static SRWLOCK g_lock = SRWLOCK_INIT;
static WCT_SESSION *g_sessions;
static USHORT g_wait_service;

static WCT_SESSION *reference(HANDLE handle)
{
    AcquireSRWLockExclusive(&g_lock);
    WCT_SESSION *s = g_sessions;
    while (s && s != handle)
        s = s->Next;
    if (s)
        s->Refs++;
    ReleaseSRWLockExclusive(&g_lock);
    return s;
}

static void dereference(WCT_SESSION *s)
{
    AcquireSRWLockExclusive(&g_lock);
    DWORD refs = --s->Refs;
    if (refs == 1 && s->Closed)
        SetEvent(s->Idle);
    ReleaseSRWLockExclusive(&g_lock);
    if (!refs) {
        CloseHandle(s->Idle);
        HeapFree(GetProcessHeap(), 0, s);
    }
}

static PBYTE snapshot(DWORD *error)
{
    ULONG size = 0x10000;
    for (;;) {
        PBYTE list = HeapAlloc(GetProcessHeap(), 0, size);
        if (!list) {
            *error = ERROR_NOT_ENOUGH_MEMORY;
            return nullptr;
        }
        NTSTATUS status = NtQuerySystemInformation(SystemProcessInformation, list, size, &size);
        if (NT_SUCCESS(status)) {
            *error = ERROR_SUCCESS;
            return list;
        }
        HeapFree(GetProcessHeap(), 0, list);
        if (status != STATUS_INFO_LENGTH_MISMATCH || size > (ULONG)-1 - 0x4000) {
            *error = RtlNtStatusToDosError(status);
            return nullptr;
        }
        size += 0x4000;
    }
}

static const SYSTEM_THREAD_INFORMATION *find_thread(PBYTE list, DWORD pid, DWORD tid)
{
    for (PBYTE at = list;;) {
        const SYSTEM_PROCESS_INFORMATION *p = (const SYSTEM_PROCESS_INFORMATION *)at;
        if ((DWORD)(ULONG_PTR)p->UniqueProcessId == pid) {
            const SYSTEM_THREAD_INFORMATION *t = (const SYSTEM_THREAD_INFORMATION *)(p + 1);
            for (ULONG i = 0; i < p->NumberOfThreads; i++, t++)
                if ((DWORD)(ULONG_PTR)t->ClientId.UniqueThread == tid)
                    return t;
            return nullptr;
        }
        if (!p->NextEntryOffset)
            return nullptr;
        at += p->NextEntryOffset;
    }
}

/* Wait reasons that represent a block, not simply yielding to the scheduler. */
static BOOL blocked(const SYSTEM_THREAD_INFORMATION *t)
{
    if (t->ThreadState != STATE_WAITING)
        return FALSE;
    ULONG r = t->WaitReason;
    return r == 0 || r == 4 || r == 5 || r == 6 || r == 13 || r == 16 || r == 17 || r == 37 || r == 40 || r == 41;
}

static NTSTATUS last_call(HANDLE thread, LAST_CALL *last)
{
    ULONG length = 0;
    NTSTATUS status = NtQueryInformationThread(thread, THREAD_LAST_SYSTEM_CALL, last, sizeof(*last), &length);
    return NT_SUCCESS(status) && length != sizeof(*last) ? STATUS_INFO_LENGTH_MISMATCH : status;
}

static DWORD CALLBACK calibrator(PVOID event)
{
    return NtWaitForSingleObject(event, FALSE, nullptr);
}

/* Discover the service rather than assuming the native/x86 numbering is the same. Daily critical sections use
 * this same wait with their contention event, so a separate wait-on-address calibration would always fail. */
static DWORD calibrate(void)
{
    static SRWLOCK lock = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lock);
    DWORD error = ERROR_SUCCESS;
    if (!g_wait_service) {
        HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE thread = event ? CreateThread(nullptr, 0, calibrator, event, 0, nullptr) : nullptr;
        if (!thread) {
            error = GetLastError();
        } else {
            error = ERROR_NOT_SUPPORTED;
            DWORD tid = GetThreadId(thread), pid = GetCurrentProcessId();
            for (unsigned i = 0; i < 40; i++) {
                Sleep(10);
                DWORD list_error;
                PBYTE list = snapshot(&list_error);
                if (!list) {
                    error = list_error;
                    break;
                }
                const SYSTEM_THREAD_INFORMATION *t = find_thread(list, pid, tid);
                BOOL waiting = t && t->ThreadState == STATE_WAITING && t->WaitReason == WAIT_USER_REQUEST;
                HeapFree(GetProcessHeap(), 0, list);
                LAST_CALL last;
                if (waiting && NT_SUCCESS(last_call(thread, &last)) && last.FirstArgument == (ULONG_PTR)event &&
                    last.SystemCallNumber) {
                    g_wait_service = last.SystemCallNumber;
                    error = ERROR_SUCCESS;
                    break;
                }
            }
            SetEvent(event);
            WaitForSingleObject(thread, INFINITE);
            CloseHandle(thread);
        }
        if (event)
            CloseHandle(event);
    }
    ReleaseSRWLockExclusive(&lock);
    return error;
}

static void client_close(CLIENT *c)
{
    if (c->Process)
        CloseHandle(c->Process);
    if (c->Thread)
        CloseHandle(c->Thread);
    *c = (CLIENT){};
}

static DWORD client_open(DWORD tid, CLIENT *c)
{
    *c = (CLIENT){.Tid = tid};
    c->Thread = OpenThread(THREAD_QUERY_INFORMATION | THREAD_GET_CONTEXT, FALSE, tid);
    if (!c->Thread)
        return GetLastError();
    THREAD_BASIC_INFORMATION basic;
    NTSTATUS status = NtQueryInformationThread(c->Thread, ThreadBasicInformation, &basic, sizeof(basic), nullptr);
    DWORD error = RtlNtStatusToDosError(status);
    if (NT_SUCCESS(status)) {
        c->Pid = (DWORD)(ULONG_PTR)basic.ClientId.UniqueProcess;
        c->Process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_DUP_HANDLE, FALSE, c->Pid);
        error = c->Process ? ERROR_SUCCESS : GetLastError();
    }
    if (error)
        client_close(c);
    return error;
}

static void set_thread(WAITCHAIN_NODE_INFO *n, const SYSTEM_THREAD_INFORMATION *t, DWORD pid, DWORD tid, DWORD status)
{
    n->ObjectType = WctThreadType;
    n->ObjectStatus = status;
    n->ThreadObject.ProcessId = pid;
    n->ThreadObject.ThreadId = tid;
    if (t) {
        n->ThreadObject.WaitTime = t->WaitTime;
        n->ThreadObject.ContextSwitches = t->ContextSwitches;
    }
}

static BOOL has_type(PCWSTR expected, const UNICODE_STRING *actual)
{
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, expected);
    return RtlEqualUnicodeString(&name, actual, FALSE);
}

static BOOL mutant(HANDLE h, WAITCHAIN_NODE_INFO *node, DWORD *pid, DWORD *tid)
{
    CLIENT_ID owner;
    if (!NT_SUCCESS(NtQueryMutant(h, 1, &owner, sizeof(owner), nullptr)))
        return FALSE;
    node->ObjectType = WctMutexType;
    node->ObjectStatus = WctStatusOwned;
    *pid = (DWORD)(ULONG_PTR)owner.UniqueProcess;
    *tid = (DWORD)(ULONG_PTR)owner.UniqueThread;
    if (!*tid) {
        struct { LONG Count; BOOLEAN Mine, Abandoned; } basic;
        if (!NT_SUCCESS(NtQueryMutant(h, 0, &basic, sizeof(basic), nullptr)))
            return FALSE;
        node->ObjectStatus = basic.Abandoned ? WctStatusAbandoned : WctStatusNotOwned;
    }
    ULONG length = 0;
    NTSTATUS status = NtQueryObject(h, ObjectNameInformation, nullptr, 0, &length);
    if ((status == STATUS_INFO_LENGTH_MISMATCH || status == STATUS_BUFFER_TOO_SMALL) && length) {
        OBJECT_NAME_INFORMATION *name = HeapAlloc(GetProcessHeap(), 0, length);
        if (name && NT_SUCCESS(NtQueryObject(h, ObjectNameInformation, name, length, nullptr))) {
            ULONG chars = name->Name.Length / sizeof(WCHAR);
            if (chars >= RTL_NUMBER_OF(node->LockObject.ObjectName))
                chars = RTL_NUMBER_OF(node->LockObject.ObjectName) - 1;
            if (chars)
                memcpy(node->LockObject.ObjectName, name->Name.Buffer, chars * sizeof(WCHAR));
        }
        if (name)
            HeapFree(GetProcessHeap(), 0, name);
    }
    return TRUE;
}

static BOOL critical_section(const CLIENT *c, HANDLE event, WAITCHAIN_NODE_INFO *node, DWORD *pid, DWORD *tid)
{
    /* Private Mime API: do not redefine flags of RtlQueryProcessDebugInformation. */
    if (c->Pid != GetCurrentProcessId())
        return FALSE;
    typedef HANDLE (NTAPI *QUERY_OWNER)(HANDLE tid, HANDLE event);
    QUERY_OWNER query = (QUERY_OWNER)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "MimeGetCriticalSectionOwner");
    DWORD owner = query ? (DWORD)(ULONG_PTR)query((HANDLE)(ULONG_PTR)c->Tid, event) : 0;
    if (!owner)
        return FALSE;
    node->ObjectType = WctCriticalSectionType;
    node->ObjectStatus = WctStatusOwned;
    *pid = c->Pid;
    *tid = owner;
    return TRUE;
}

static BOOL waited_object(const CLIENT *c, ULONG value, WAITCHAIN_NODE_INFO *node, DWORD *pid, DWORD *tid)
{
    HANDLE source = (HANDLE)(ULONG_PTR)value, from = c->Process, h;
    if (source == GetCurrentThread() || source == GetCurrentProcess()) {
        from = GetCurrentProcess();
        source = source == GetCurrentThread() ? c->Thread : c->Process;
    }
    if (!DuplicateHandle(from, source, GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS))
        return FALSE;
    union { UNICODE_STRING Type; ULONG_PTR Align; BYTE Data[256]; } info;
    BOOL found = FALSE;
    if (NT_SUCCESS(NtQueryObject(h, ObjectTypeInformation, &info, sizeof(info), nullptr))) {
        if (has_type(L"Event", &info.Type)) {
            found = critical_section(c, (HANDLE)(ULONG_PTR)value, node, pid, tid);
        } else {
            DWORD kind = 0;
            ACCESS_MASK access = 0;
            if (has_type(L"Mutant", &info.Type)) {
                kind = WctMutexType;
                access = MUTANT_QUERY_STATE;
            } else if (has_type(L"Thread", &info.Type)) {
                kind = WctThreadWaitType;
                access = THREAD_QUERY_INFORMATION;
            } else if (has_type(L"Process", &info.Type)) {
                kind = WctProcessWaitType;
                access = PROCESS_QUERY_LIMITED_INFORMATION;
            }
            /* Ask the object manager for the least required rights. Its normal DACL check applies to any
             * rights beyond the source; duplicate the already captured object, not the potentially reused handle. */
            HANDLE query;
            if (kind && DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &query, access, FALSE, 0)) {
                if (kind == WctMutexType) {
                    found = mutant(query, node, pid, tid);
                } else if (kind == WctThreadWaitType) {
                    THREAD_BASIC_INFORMATION basic;
                    found = NT_SUCCESS(NtQueryInformationThread(query, ThreadBasicInformation, &basic, sizeof(basic), nullptr));
                    if (found) {
                        *pid = (DWORD)(ULONG_PTR)basic.ClientId.UniqueProcess;
                        *tid = (DWORD)(ULONG_PTR)basic.ClientId.UniqueThread;
                    }
                } else {
                    found = (*pid = GetProcessId(query)) != 0;
                }
                if (found && kind != WctMutexType) {
                    node->ObjectType = kind;
                    node->ObjectStatus = WctStatusOwned;
                }
                CloseHandle(query);
            }
        }
    }
    CloseHandle(h);
    return found;
}

static BOOL lock_node(const CLIENT *c, WAITCHAIN_NODE_INFO *node, DWORD *pid, DWORD *tid)
{
    *pid = *tid = 0;
    LAST_CALL last;
    if (NT_SUCCESS(last_call(c->Thread, &last)) && last.SystemCallNumber == g_wait_service &&
        waited_object(c, last.FirstArgument, node, pid, tid))
        return TRUE;
    /* Do not add a GUI dependency to advapi32 at load time. */
    typedef HWND (WINAPI *GET_RECEIVER)(DWORD);
    typedef DWORD (WINAPI *GET_WINDOW_OWNER)(HWND, LPDWORD);
    HMODULE user32 = LoadLibraryW(L"user32.dll");
    HMODULE win32u = user32 ? GetModuleHandleW(L"win32u.dll") : nullptr;
    GET_RECEIVER receiver = win32u ? (GET_RECEIVER)GetProcAddress(win32u, "NtUserGetSendMessageReceiver") : nullptr;
    GET_WINDOW_OWNER window_owner = user32 ? (GET_WINDOW_OWNER)GetProcAddress(user32, "GetWindowThreadProcessId") : nullptr;
    HWND window = receiver && window_owner ? receiver(c->Tid) : nullptr;
    DWORD owner_pid = 0, owner = window ? window_owner(window, &owner_pid) : 0;
    if (user32)
        FreeLibrary(user32);
    if (owner && owner != c->Tid) {
        node->ObjectType = WctSendMessageType;
        node->ObjectStatus = WctStatusOwned;
        *tid = owner;
        *pid = owner_pid;
        return TRUE;
    }
    return FALSE;
}

static DWORD wait_chain(WCT_QUERY *q)
{
    /* Always traverse into a bounded private array so sizing and cycle detection do not depend on caller capacity. */
    WAITCHAIN_NODE_INFO nodes[WCT_MAX_NODE_COUNT] = {};
    DWORD n = 0, pid = 0, tid = q->Tid, first_pid = 0, error;
    BOOL cycle = FALSE;
    PBYTE list = snapshot(&error);
    if (!list)
        return error;
    while (n < WCT_MAX_NODE_COUNT) {
        CLIENT c;
        DWORD step = client_open(tid, &c);
        const SYSTEM_THREAD_INFORMATION *t = step ? nullptr : find_thread(list, c.Pid, tid);
        if (!t || (pid && c.Pid != pid)) {
            if (!n) {
                error = step ? step : ERROR_INVALID_THREAD_ID;
            } else if (step == ERROR_ACCESS_DENIED) {
                set_thread(&nodes[n++], nullptr, pid, tid, WctStatusNoAccess);
            } else {
                nodes[n - 1].ObjectStatus = WctStatusAbandoned;
            }
            client_close(&c);
            break;
        }
        if (!first_pid)
            first_pid = c.Pid;
        DWORD index = n++;
        BOOL is_blocked = blocked(t), stop = !is_blocked || (!(q->Flags & WCT_OUT_OF_PROC_FLAG) && c.Pid != first_pid);
        set_thread(&nodes[index], t, c.Pid, tid, is_blocked ? WctStatusBlocked : WctStatusRunning);
        for (DWORD i = 0; !stop && i < index; i++) {
            if (nodes[i].ObjectType == WctThreadType && nodes[i].ThreadObject.ProcessId == c.Pid &&
                nodes[i].ThreadObject.ThreadId == tid)
                cycle = stop = TRUE;
        }
        if (!stop && n < WCT_MAX_NODE_COUNT && lock_node(&c, &nodes[n], &pid, &tid)) {
            stop = nodes[n++].ObjectStatus != WctStatusOwned;
            if (!stop && !tid && pid && n < WCT_MAX_NODE_COUNT) {
                set_thread(&nodes[n++], nullptr, pid, 0, WctStatusPidOnly);
                stop = TRUE;
            }
        } else {
            stop = TRUE;
        }
        client_close(&c);
        if (stop)
            break;
    }
    HeapFree(GetProcessHeap(), 0, list);
    if (error)
        return error;

    /* Recheck blocked sources before publishing an edge or a cycle: a context switch can invalidate the snapshot. */
    list = snapshot(&error);
    if (!list)
        return error;
    for (DWORD i = 0; i < n; i++) {
        WAITCHAIN_NODE_INFO *node = &nodes[i];
        if (node->ObjectType != WctThreadType || node->ObjectStatus != WctStatusBlocked)
            continue;
        const SYSTEM_THREAD_INFORMATION *t = find_thread(list, node->ThreadObject.ProcessId, node->ThreadObject.ThreadId);
        if (!t || !blocked(t) || t->ContextSwitches != node->ThreadObject.ContextSwitches) {
            node->ObjectStatus = WctStatusRunning;
            n = i + 1;
            cycle = FALSE;
            break;
        }
    }
    HeapFree(GetProcessHeap(), 0, list);

    *q->Count = n;
    *q->Cycle = cycle && n <= q->Capacity;
    memset(q->Nodes, 0, q->Capacity * sizeof(*q->Nodes));
    memcpy(q->Nodes, nodes, (q->Capacity < n ? q->Capacity : n) * sizeof(*q->Nodes));
    return q->Capacity < n ? ERROR_MORE_DATA : n == WCT_MAX_NODE_COUNT && !cycle ? ERROR_TOO_MANY_THREADS : ERROR_SUCCESS;
}

static DWORD CALLBACK query_worker(PVOID param)
{
    WCT_QUERY *q = param;
    WCT_SESSION *s = q->Session;
    AcquireSRWLockExclusive(&g_lock);
    BOOL cancelled = s->Closed;
    ReleaseSRWLockExclusive(&g_lock);
    DWORD error = cancelled ? ERROR_CANCELLED : wait_chain(q);
    AcquireSRWLockExclusive(&g_lock);
    if (!s->Closed) {
        q->CallbackTid = GetCurrentThreadId();
        q->Next = s->Callbacks;
        s->Callbacks = q;
        ReleaseSRWLockExclusive(&g_lock);
        s->Callback(s, q->Context, error, q->Count, q->Nodes, q->Cycle);
        AcquireSRWLockExclusive(&g_lock);
        WCT_QUERY **link = &s->Callbacks;
        while (*link != q)
            link = &(*link)->Next;
        *link = q->Next;
    }
    ReleaseSRWLockExclusive(&g_lock);
    HeapFree(GetProcessHeap(), 0, q);
    dereference(s);
    return 0;
}

ADVAPI HANDLE WINAPI OpenThreadWaitChainSession(DWORD flags, PWAITCHAINCALLBACK callback)
{
    if ((flags & ~WCT_ASYNC_OPEN_FLAG) || ((flags & WCT_ASYNC_OPEN_FLAG) && !callback)) {
        AdvSetError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    DWORD error = calibrate();
    if (error) {
        AdvSetError(error);
        return nullptr;
    }
    WCT_SESSION *s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
    HANDLE idle = s ? CreateEventW(nullptr, FALSE, FALSE, nullptr) : nullptr;
    if (!idle) {
        if (s)
            HeapFree(GetProcessHeap(), 0, s);
        AdvSetError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    s->Flags = flags;
    s->Callback = callback;
    s->Refs = 1;
    s->Idle = idle;
    AcquireSRWLockExclusive(&g_lock);
    s->Next = g_sessions;
    g_sessions = s;
    ReleaseSRWLockExclusive(&g_lock);
    return s;
}

ADVAPI void WINAPI CloseThreadWaitChainSession(HANDLE handle)
{
    AcquireSRWLockExclusive(&g_lock);
    WCT_SESSION **link = &g_sessions;
    while (*link && *link != handle)
        link = &(*link)->Next;
    WCT_SESSION *s = *link;
    if (!s) {
        ReleaseSRWLockExclusive(&g_lock);
        AdvSetError(ERROR_INVALID_HANDLE);
        return;
    }
    *link = s->Next;
    s->Closed = TRUE;
    BOOL wait = s->Refs > 1;
    /* A callback can close its own session; the workers then release the final references. */
    for (WCT_QUERY *q = s->Callbacks; wait && q; q = q->Next)
        if (q->CallbackTid == GetCurrentThreadId())
            wait = FALSE;
    ReleaseSRWLockExclusive(&g_lock);
    if (wait)
        WaitForSingleObject(s->Idle, INFINITE);
    dereference(s);
}

ADVAPI BOOL WINAPI GetThreadWaitChain(HANDLE handle, DWORD_PTR context, DWORD flags, DWORD tid, LPDWORD count,
                                     WAITCHAIN_NODE_INFO *nodes, LPBOOL cycle)
{
    WCT_SESSION *s = reference(handle);
    if (!s) {
        AdvSetError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    DWORD capacity = count ? *count : 0, error;
    if ((flags & ~WCT_FLAGS) || !capacity || capacity > WCT_MAX_NODE_COUNT || !nodes || !cycle || !tid) {
        error = ERROR_INVALID_PARAMETER;
    } else {
        WCT_QUERY query = {s, context, flags, tid, capacity, count, nodes, cycle};
        if (s->Flags & WCT_ASYNC_OPEN_FLAG) {
            WCT_QUERY *q = HeapAlloc(GetProcessHeap(), 0, sizeof(*q));
            error = ERROR_NOT_ENOUGH_MEMORY;
            if (q) {
                *q = query;
                HANDLE worker = CreateThread(nullptr, 0, query_worker, q, 0, nullptr);
                if (worker) {
                    CloseHandle(worker);
                    AdvSetError(ERROR_IO_PENDING);
                    return FALSE;
                }
                error = GetLastError();
                HeapFree(GetProcessHeap(), 0, q);
            }
        } else {
            error = wait_chain(&query);
        }
    }
    dereference(s);
    if (error) {
        AdvSetError(error);
        return FALSE;
    }
    return TRUE;
}

/* COM traversal is not implemented; never retain or call these client pointers. */
ADVAPI void WINAPI RegisterWaitChainCOMCallback(PVOID call_state, PVOID activation_state)
{
}
#endif
