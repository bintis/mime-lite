#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/ntapi.h>

static unsigned failures;

static void check(BOOL ok, const char *text)
{
    DWORD wrote;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &wrote, nullptr);
    WriteFile(out, text, lstrlenA(text), &wrote, nullptr);
    WriteFile(out, "\r\n", 2, &wrote, nullptr);
    failures += !ok;
}

static DWORD WINAPI waiter(void *event)
{
    return (DWORD)NtWaitForSingleObject(event, FALSE, nullptr);
}

static void last_call(void)
{
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE thread = event ? CreateThread(nullptr, 0, waiter, event, 0, nullptr) : nullptr;
    if (!thread) {
        check(FALSE, "create waiting thread");
        if (event) CloseHandle(event);
        return;
    }
    struct { ULONG_PTR arg; USHORT number; USHORT pad[sizeof(void *) == 8 ? 3 : 1]; ULONG64 wait; } out = {};
    ULONG size = 0;
    NTSTATUS status = STATUS_UNSUCCESSFUL;
    for (unsigned tries = 0; tries < 100; ++tries) {
        status = NtQueryInformationThread(thread, (THREADINFOCLASS)21, &out, sizeof(out), &size);
        if (NT_SUCCESS(status) && out.arg == (ULONG_PTR)event)
            break;
        Sleep(1);
    }
    check(NT_SUCCESS(status) && size == sizeof(out) && out.arg == (ULONG_PTR)event && out.number,
          "ThreadLastSystemCall returns the waiting service and native-width argument");
    SetEvent(event);
    check(WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0, "waiting thread exits normally");
    CloseHandle(thread);
    CloseHandle(event);
}

static void completion(void)
{
    HANDLE port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
    if (!port) {
        check(FALSE, "create completion port");
        return;
    }
    DWORD bytes;
    ULONG_PTR key;
    OVERLAPPED request = {}, *out;
    check(!GetQueuedCompletionStatus(port, &bytes, &key, &out, 10) && GetLastError() == WAIT_TIMEOUT,
          "empty completion queue returns a timeout, not a packet");
    check(PostQueuedCompletionStatus(port, 37, 5, &request) &&
              GetQueuedCompletionStatus(port, &bytes, &key, &out, 1000) && out == &request && bytes == 37 && key == 5,
          "queued completion still returns all fields");
    CloseHandle(port);
}

static void message_clock(void)
{
    MSG msg = {};
    PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);
    BOOL ordered = TRUE;
    for (unsigned i = 0; i < 64; ++i) {
        DWORD before = GetTickCount();
        if (!PostThreadMessageW(GetCurrentThreadId(), WM_APP + 1, 0, 0) ||
            !PeekMessageW(&msg, nullptr, WM_APP + 1, WM_APP + 1, PM_REMOVE)) {
            ordered = FALSE;
            break;
        }
        DWORD after = GetTickCount();
        if ((LONG)(msg.time - before) < 0 || (LONG)(after - msg.time) < 0) {
            ordered = FALSE;
            break;
        }
    }
    check(ordered, "window message timestamps use the shared GetTickCount clock");
}

void mainCRTStartup(void)
{
    PTEB teb = NtCurrentTeb();
    ULONG mode = teb->HardErrorMode;
    teb->HardErrorMode = 0x100;
    DWORD previous = ~0u;
    BOOL set = SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &previous);
    check(set && previous == 0 && teb->HardErrorMode == 0x150 &&
              GetThreadErrorMode() == (SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX),
          "thread error mode preserves unrelated TEB bits and exposes Win32 flags");
    teb->HardErrorMode = mode;
    last_call();
    completion();
    message_clock();
    check(!failures, "REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
