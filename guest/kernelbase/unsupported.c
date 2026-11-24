/*
 * calls that need parts of the system that are not here, and answer with the error that says so: process snapshots,
 * which copy the memory and handles of a process, mailslots, which need the mailslot file system, and the scatter and
 * gather file calls, which need the kernel to read into and write from page segments.
 */
#include "kernelbase_private.h"

typedef PVOID HPSS;

WINBASEAPI DWORD WINAPI PssCaptureSnapshot(HANDLE process, DWORD flags, DWORD context_flags, HPSS *snapshot)
{
    if (!snapshot)
        return ERROR_INVALID_PARAMETER;
    *snapshot = nullptr;
    if (!process)
        return ERROR_INVALID_HANDLE;
    return ERROR_NOT_SUPPORTED;
}

/* no snapshot is ever made, so none is handed back. */
WINBASEAPI DWORD WINAPI PssFreeSnapshot(HANDLE process, HPSS snapshot)
{
    return ERROR_INVALID_PARAMETER;
}

WINBASEAPI DWORD WINAPI PssQuerySnapshot(HPSS snapshot, DWORD information_class, PVOID buffer, DWORD length)
{
    return ERROR_INVALID_PARAMETER;
}

#define MIME_MAILSLOT_MAX 32
#define MIME_MAILSLOT_NO_MESSAGE 0xFFFFFFFFu

typedef struct _MIME_MAILSLOT {
    HANDLE ReadEnd;
    HANDLE WriteEnd;
    DWORD MaxMessage;
    DWORD Timeout;
    WCHAR Name[MAX_PATH];
} MIME_MAILSLOT;

static MIME_MAILSLOT g_mailslots[MIME_MAILSLOT_MAX];
static RTL_SRWLOCK g_mailslot_lock;
static volatile LONG g_mailslot_count;

static LPCWSTR mailslot_tail(LPCWSTR name)
{
    if (!name || name[0] != L'\\' || name[1] != L'\\')
        return nullptr;
    if ((name[2] != L'.' && name[2] != L'*') || name[3] != L'\\')
        return nullptr;
    if (_wcsnicmp(name + 4, L"mailslot\\", 9) != 0 || !name[13])
        return nullptr;
    return name + 13;
}

HANDLE KbOpenMailslot(LPCWSTR name)
{
    LPCWSTR tail = mailslot_tail(name);
    if (!tail)
        return nullptr;
    HANDLE dup = INVALID_HANDLE_VALUE;
    if (g_mailslot_count) {
        RtlAcquireSRWLockShared(&g_mailslot_lock);
        for (int i = 0; i < MIME_MAILSLOT_MAX; i++) {
            if (g_mailslots[i].ReadEnd && !_wcsicmp(g_mailslots[i].Name, tail)) {
                if (!DuplicateHandle(GetCurrentProcess(), g_mailslots[i].WriteEnd, GetCurrentProcess(), &dup, 0, FALSE,
                                     DUPLICATE_SAME_ACCESS))
                    dup = INVALID_HANDLE_VALUE;
                break;
            }
        }
        RtlReleaseSRWLockShared(&g_mailslot_lock);
    }
    if (dup == INVALID_HANDLE_VALUE)
        KbSetError(ERROR_FILE_NOT_FOUND);
    return dup;
}

void KbCloseMailslot(HANDLE handle)
{
    if (!g_mailslot_count || !handle || handle == INVALID_HANDLE_VALUE)
        return;
    HANDLE write_end = nullptr;
    RtlAcquireSRWLockExclusive(&g_mailslot_lock);
    for (int i = 0; i < MIME_MAILSLOT_MAX; i++) {
        if (g_mailslots[i].ReadEnd == handle) {
            write_end = g_mailslots[i].WriteEnd;
            g_mailslots[i].ReadEnd = nullptr;
            g_mailslots[i].WriteEnd = nullptr;
            g_mailslots[i].Name[0] = 0;
            InterlockedDecrement(&g_mailslot_count);
            break;
        }
    }
    RtlReleaseSRWLockExclusive(&g_mailslot_lock);
    if (write_end)
        NtClose(write_end);
}

WINBASEAPI HANDLE WINAPI CreateMailslotW(LPCWSTR name, DWORD maximum_message, DWORD timeout,
                                         LPSECURITY_ATTRIBUTES attributes)
{
    if (!name) {
        KbSetError(ERROR_PATH_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }
    LPCWSTR tail = mailslot_tail(name);
    if (!tail || name[2] != L'.') {
        KbSetError(ERROR_INVALID_NAME);
        return INVALID_HANDLE_VALUE;
    }
    SIZE_T len = wcslen(tail);
    if (len >= MAX_PATH) {
        KbSetError(ERROR_FILENAME_EXCED_RANGE);
        return INVALID_HANDLE_VALUE;
    }
    HANDLE r = nullptr, w = nullptr;
    DWORD buf_size = maximum_message ? maximum_message : 65536;
    if (!CreatePipe(&r, &w, attributes, buf_size))
        return INVALID_HANDLE_VALUE;
    RtlAcquireSRWLockExclusive(&g_mailslot_lock);
    int free_slot = -1;
    BOOL exists = FALSE;
    for (int i = 0; i < MIME_MAILSLOT_MAX; i++) {
        if (g_mailslots[i].ReadEnd) {
            if (!_wcsicmp(g_mailslots[i].Name, tail)) {
                exists = TRUE;
                break;
            }
        } else if (free_slot < 0) {
            free_slot = i;
        }
    }
    if (exists || free_slot < 0) {
        RtlReleaseSRWLockExclusive(&g_mailslot_lock);
        NtClose(r);
        NtClose(w);
        KbSetError(exists ? ERROR_ALREADY_EXISTS : ERROR_NO_SYSTEM_RESOURCES);
        return INVALID_HANDLE_VALUE;
    }
    g_mailslots[free_slot].ReadEnd = r;
    g_mailslots[free_slot].WriteEnd = w;
    g_mailslots[free_slot].MaxMessage = maximum_message;
    g_mailslots[free_slot].Timeout = timeout;
    memcpy(g_mailslots[free_slot].Name, tail, (len + 1) * sizeof(WCHAR));
    InterlockedIncrement(&g_mailslot_count);
    RtlReleaseSRWLockExclusive(&g_mailslot_lock);
    KbSetError(ERROR_SUCCESS);
    return r;
}

WINBASEAPI HANDLE WINAPI CreateMailslotA(LPCSTR name, DWORD maximum_message, DWORD timeout,
                                         LPSECURITY_ATTRIBUTES attributes)
{
    if (!name) {
        KbSetError(ERROR_PATH_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }
    PWSTR wide = KbAnsiToWide(name);
    if (!wide)
        return INVALID_HANDLE_VALUE;
    HANDLE h = CreateMailslotW(wide, maximum_message, timeout, attributes);
    KbFree(wide);
    return h;
}

WINBASEAPI BOOL WINAPI GetMailslotInfo(HANDLE mailslot, LPDWORD maximum_message, LPDWORD next_size, LPDWORD count,
                                       LPDWORD timeout)
{
    DWORD max_msg = 0, to = 0;
    BOOL found = FALSE;
    if (g_mailslot_count && mailslot && mailslot != INVALID_HANDLE_VALUE) {
        RtlAcquireSRWLockShared(&g_mailslot_lock);
        for (int i = 0; i < MIME_MAILSLOT_MAX; i++) {
            if (g_mailslots[i].ReadEnd == mailslot) {
                max_msg = g_mailslots[i].MaxMessage;
                to = g_mailslots[i].Timeout;
                found = TRUE;
                break;
            }
        }
        RtlReleaseSRWLockShared(&g_mailslot_lock);
    }
    if (!found) {
        KbSetError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    DWORD avail = 0;
    PeekNamedPipe(mailslot, nullptr, 0, nullptr, &avail, nullptr);
    if (maximum_message)
        *maximum_message = max_msg;
    if (next_size)
        *next_size = avail ? avail : MIME_MAILSLOT_NO_MESSAGE;
    if (count)
        *count = avail ? 1 : 0;
    if (timeout)
        *timeout = to;
    return TRUE;
}

WINBASEAPI BOOL WINAPI SetMailslotInfo(HANDLE mailslot, DWORD timeout)
{
    BOOL found = FALSE;
    if (g_mailslot_count && mailslot && mailslot != INVALID_HANDLE_VALUE) {
        RtlAcquireSRWLockExclusive(&g_mailslot_lock);
        for (int i = 0; i < MIME_MAILSLOT_MAX; i++) {
            if (g_mailslots[i].ReadEnd == mailslot) {
                g_mailslots[i].Timeout = timeout;
                found = TRUE;
                break;
            }
        }
        RtlReleaseSRWLockExclusive(&g_mailslot_lock);
    }
    if (!found) {
        KbSetError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    return TRUE;
}
