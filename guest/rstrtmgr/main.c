/*
 * rstrtmgr.dll: the restart manager. a session is a number the library gives out, and the resources registered with it
 * are not remembered, because there is no way here to find which processes hold a file open. so a list of the
 * applications that use the resources is empty and there is nothing to shut down or restart.
 */
#include <mime/win32/winbase.h>
#include <rtl.h>

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, PVOID reserved)
{
    return TRUE;
}

#define CCH_RM_SESSION_KEY 32
#define ERROR_MAX_SESSIONS_REACHED_ 353
#define SESSION_MAX 64

typedef struct {
    DWORD dwProcessId;
    FILETIME ProcessStartTime;
} RM_UNIQUE_PROCESS;

typedef enum { RmNoRestart = 1, RmNoShutdown } RM_FILTER_ACTION;
typedef enum { RmFilterTriggerFile = 1, RmFilterTriggerProcess, RmFilterTriggerService } RM_FILTER_TRIGGER;

typedef struct {
    RM_FILTER_ACTION FilterAction;
    RM_FILTER_TRIGGER FilterTrigger;
    DWORD cbNextOffset;
    union {
        LPWSTR strFilename;
        RM_UNIQUE_PROCESS Process;
        LPWSTR strServiceShortName;
    };
} RM_FILTER_INFO;

typedef struct RM_FILTER {
    struct RM_FILTER *next;
    RM_FILTER_ACTION action;
    RM_FILTER_TRIGGER trigger;
    RM_UNIQUE_PROCESS process;
    DWORD name_bytes;
    WCHAR name[];
} RM_FILTER;

static SRWLOCK g_lock = SRWLOCK_INIT;
static BOOL g_session_open[SESSION_MAX];
static RM_FILTER *g_filters[SESSION_MAX];
static DWORD g_next;

DWORD WINAPI RmStartSession(DWORD *session, DWORD flags, WCHAR key[CCH_RM_SESSION_KEY + 1])
{
    if (!session || !key || flags)
        return ERROR_INVALID_PARAMETER;
    DWORD found = 0;
    AcquireSRWLockExclusive(&g_lock);
    for (DWORD i = 0; i < SESSION_MAX && !found; i++) {
        DWORD candidate = (g_next + i) % SESSION_MAX;
        if (!g_session_open[candidate]) {
            g_session_open[candidate] = TRUE;
            g_next = candidate + 1;
            found = candidate + 1;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (!found)
        return ERROR_MAX_SESSIONS_REACHED_;
    *session = found;
    /* the key that lets another process join, as 32 hex digits made of the session and the process. */
    static const WCHAR digits[] = L"0123456789ABCDEF";
    DWORD parts[4] = {found, GetCurrentProcessId(), GetTickCount(), 0x52737472};
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 8; j++)
            key[i * 8 + j] = digits[(parts[i] >> (28 - 4 * j)) & 15];
    key[CCH_RM_SESSION_KEY] = 0;
    return ERROR_SUCCESS;
}

static BOOL session_exists(DWORD session)
{
    AcquireSRWLockShared(&g_lock);
    BOOL open = session >= 1 && session <= SESSION_MAX && g_session_open[session - 1];
    ReleaseSRWLockShared(&g_lock);
    return open;
}

/* Caller holds g_lock. */
static RM_FILTER **session_filters(DWORD session)
{
    return session >= 1 && session <= SESSION_MAX && g_session_open[session - 1] ? &g_filters[session - 1] : nullptr;
}

DWORD WINAPI RmJoinSession(DWORD *session, const WCHAR key[CCH_RM_SESSION_KEY + 1])
{
    if (!session || !key)
        return ERROR_INVALID_PARAMETER;
    DWORD number = 0;
    for (int j = 0; j < 8; j++) {
        WCHAR c = key[j];
        number = number << 4 | (c >= L'A' ? (DWORD)(c - L'A' + 10) : (DWORD)(c - L'0'));
    }
    if (!session_exists(number))
        return ERROR_INVALID_HANDLE;
    *session = number;
    return ERROR_SUCCESS;
}

DWORD WINAPI RmEndSession(DWORD session)
{
    AcquireSRWLockExclusive(&g_lock);
    RM_FILTER **filters = session_filters(session);
    if (!filters) {
        ReleaseSRWLockExclusive(&g_lock);
        return ERROR_INVALID_HANDLE;
    }
    RM_FILTER *filter = *filters;
    *filters = nullptr;
    g_session_open[session - 1] = FALSE;
    ReleaseSRWLockExclusive(&g_lock);
    while (filter) {
        RM_FILTER *next = filter->next;
        HeapFree(GetProcessHeap(), 0, filter);
        filter = next;
    }
    return ERROR_SUCCESS;
}

static DWORD change_filter(DWORD session, LPCWSTR module, const RM_UNIQUE_PROCESS *process, LPCWSTR service,
                           RM_FILTER_ACTION action)
{
    if ((module != nullptr) + (process != nullptr) + (service != nullptr) != 1)
        return ERROR_BAD_ARGUMENTS;
    LPCWSTR name = module ? module : service;
    if ((name && !*name) || (process && !process->dwProcessId))
        return ERROR_BAD_ARGUMENTS;
    SIZE_T length = name ? wcslen(name) + 1 : 0;
    if (length > (0xFFFFFFFFu - sizeof(RM_FILTER_INFO) - sizeof(void *)) / sizeof(WCHAR))
        return ERROR_BAD_ARGUMENTS;
    DWORD name_bytes = (DWORD)(length * sizeof(WCHAR));
    RM_FILTER_TRIGGER trigger = module ? RmFilterTriggerFile : service ? RmFilterTriggerService : RmFilterTriggerProcess;

    AcquireSRWLockExclusive(&g_lock);
    RM_FILTER **slot = session_filters(session);
    if (!slot) {
        ReleaseSRWLockExclusive(&g_lock);
        return ERROR_INVALID_HANDLE;
    }
    for (; *slot; slot = &(*slot)->next) {
        RM_FILTER *candidate = *slot;
        if (candidate->trigger == trigger &&
            (name ? !_wcsicmp(candidate->name, name) :
             candidate->process.dwProcessId == process->dwProcessId &&
             !CompareFileTime(&candidate->process.ProcessStartTime, &process->ProcessStartTime)))
            break;
    }

    DWORD status = ERROR_SUCCESS;
    if (!action) {
        RM_FILTER *filter = *slot;
        if (filter) {
            *slot = filter->next;
            HeapFree(GetProcessHeap(), 0, filter);
        } else {
            status = ERROR_FILE_NOT_FOUND;
        }
    } else if (*slot) {
        (*slot)->action = action;
    } else {
        RM_FILTER *filter = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*filter) + name_bytes);
        if (filter) {
            filter->action = action;
            filter->trigger = trigger;
            filter->name_bytes = name_bytes;
            if (name)
                memcpy(filter->name, name, name_bytes);
            else
                filter->process = *process;
            *slot = filter;
        } else {
            status = ERROR_NOT_ENOUGH_MEMORY;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return status;
}

DWORD WINAPI RmAddFilter(DWORD session, LPCWSTR module, const RM_UNIQUE_PROCESS *process, LPCWSTR service,
                         RM_FILTER_ACTION action)
{
    if (action != RmNoRestart && action != RmNoShutdown)
        return ERROR_BAD_ARGUMENTS;
    return change_filter(session, module, process, service, action);
}

DWORD WINAPI RmRemoveFilter(DWORD session, LPCWSTR module, const RM_UNIQUE_PROCESS *process, LPCWSTR service)
{
    return change_filter(session, module, process, service, 0);
}

static SIZE_T filter_record_size(const RM_FILTER *filter)
{
    return (sizeof(RM_FILTER_INFO) + filter->name_bytes + sizeof(void *) - 1) & ~(sizeof(void *) - 1);
}

DWORD WINAPI RmGetFilterList(DWORD session, BYTE *buffer, DWORD size, DWORD *needed)
{
    if (!needed)
        return ERROR_MORE_DATA;
    *needed = 0;
    AcquireSRWLockShared(&g_lock);
    RM_FILTER **filters = session_filters(session);
    if (!filters) {
        ReleaseSRWLockShared(&g_lock);
        return ERROR_INVALID_HANDLE;
    }
    for (RM_FILTER *filter = *filters; filter; filter = filter->next) {
        SIZE_T bytes = filter_record_size(filter);
        if (bytes > 0xFFFFFFFFu - *needed) {
            ReleaseSRWLockShared(&g_lock);
            return ERROR_NOT_ENOUGH_MEMORY;
        }
        *needed += (DWORD)bytes;
    }
    if (*needed && (!buffer || size < *needed)) {
        ReleaseSRWLockShared(&g_lock);
        return ERROR_MORE_DATA;
    }
    for (RM_FILTER *filter = *filters; filter; filter = filter->next) {
        DWORD bytes = (DWORD)filter_record_size(filter);
        RM_FILTER_INFO *info = (RM_FILTER_INFO *)buffer;
        memset(info, 0, bytes);
        info->FilterAction = filter->action;
        info->FilterTrigger = filter->trigger;
        info->cbNextOffset = filter->next ? bytes : 0;
        if (filter->trigger == RmFilterTriggerProcess) {
            info->Process = filter->process;
        } else {
            info->strFilename = (LPWSTR)(info + 1);
            memcpy(info->strFilename, filter->name, filter->name_bytes);
        }
        buffer += bytes;
    }
    ReleaseSRWLockShared(&g_lock);
    return ERROR_SUCCESS;
}

DWORD WINAPI RmRegisterResources(DWORD session, UINT files, LPCWSTR *file_names, UINT applications, PVOID application_list,
                                 UINT services, LPCWSTR *service_names)
{
    if (!session_exists(session))
        return ERROR_INVALID_HANDLE;
    if ((files && !file_names) || (applications && !application_list) || (services && !service_names))
        return ERROR_INVALID_PARAMETER;
    return ERROR_SUCCESS;
}

DWORD WINAPI RmGetList(DWORD session, UINT *needed, UINT *count, PVOID applications, LPDWORD reboot_reasons)
{
    if (!session_exists(session))
        return ERROR_INVALID_HANDLE;
    if (!needed || !count || !reboot_reasons)
        return ERROR_INVALID_PARAMETER;
    *needed = 0;
    *count = 0;
    *reboot_reasons = 0;
    return ERROR_SUCCESS;
}

DWORD WINAPI RmShutdown(DWORD session, ULONG flags, PVOID status_callback)
{
    return session_exists(session) ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}

DWORD WINAPI RmRestart(DWORD session, DWORD flags, PVOID status_callback)
{
    return session_exists(session) ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}

DWORD WINAPI RmCancelCurrentTask(DWORD session)
{
    return session_exists(session) ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}
