#include <mime/ntapi.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>

static unsigned failures;
static const WNF_STATE_NAME wer_start = {{0xA3BC0875, 0x41940B3A}};

static void check(BOOL passed, const char *description)
{
    char line[320];
    int length = _snprintf(line, sizeof(line), "%s %s\r\n", passed ? "PASS" : "FAIL", description);
    if (length > 0)
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, length, nullptr, nullptr);
    failures += !passed;
}

#ifdef _WIN64
typedef struct DEBUG_STATE {
    ULONG State;
    CLIENT_ID Client;
    union {
        struct {
            EXCEPTION_RECORD Record;
            ULONG FirstChance;
        } Exception;
        HANDLE Handles[3];
    } Info;
} DEBUG_STATE;

static void check_debugger(HANDLE process, HANDLE thread)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    NTSTATUS (NTAPI *create)(PHANDLE, ACCESS_MASK, PVOID, ULONG) =
        (void *)GetProcAddress(ntdll, "NtCreateDebugObject");
    NTSTATUS (NTAPI *attach)(HANDLE, HANDLE) = (void *)GetProcAddress(ntdll, "NtDebugActiveProcess");
    NTSTATUS (NTAPI *wait)(HANDLE, BOOLEAN, PLARGE_INTEGER, PVOID) =
        (void *)GetProcAddress(ntdll, "NtWaitForDebugEvent");
    NTSTATUS (NTAPI *resume)(HANDLE, PCLIENT_ID, NTSTATUS) = (void *)GetProcAddress(ntdll, "NtDebugContinue");
    HANDLE port = nullptr;
    BOOL attached = create && attach && wait && resume &&
                    !create(&port, 0x001F000F, nullptr, 1) && !attach(process, port);
    ResumeThread(thread);

    BOOL fast_fail = FALSE;
    LARGE_INTEGER timeout = {.QuadPart = -50000000LL};
    for (unsigned i = 0; attached && i < 128; i++) {
        DEBUG_STATE event = {};
        if (wait(port, FALSE, &timeout, &event))
            break;
        NTSTATUS continuation = 0x00010002;
        if (event.State == 3 || event.State == 9) {
            unsigned handles = event.State == 3 ? 3 : 1;
            for (unsigned j = 0; j < handles; j++)
                if (event.Info.Handles[j])
                    CloseHandle(event.Info.Handles[j]);
        } else if (event.State == 6 && event.Info.Exception.Record.ExceptionCode == STATUS_STACK_BUFFER_OVERRUN) {
            const EXCEPTION_RECORD *record = &event.Info.Exception.Record;
            fast_fail = !event.Info.Exception.FirstChance && (record->ExceptionFlags & EXCEPTION_NONCONTINUABLE) &&
                        record->NumberParameters == 1 && record->ExceptionInformation[0] == 7;
            continuation = (NTSTATUS)0x80010001;
        }
        if (resume(port, &event.Client, continuation) || event.State == 5)
            break;
    }
    check(fast_fail, "debugger receives second-chance noncontinuable fast fail code 7");
    if (port)
        CloseHandle(port);
}
#endif

static void check_exception(const WCHAR *mode, DWORD expected, BOOL debug, const char *description)
{
    WCHAR image[MAX_PATH], command[MAX_PATH + 40];
    DWORD length = GetModuleFileNameW(nullptr, image, MAX_PATH);
    STARTUPINFOW startup = {sizeof(startup)};
    PROCESS_INFORMATION child;
    if (!length || length >= MAX_PATH ||
        _snwprintf(command, RTL_NUMBER_OF(command), L"\"%ls\" %ls", image, mode) < 0 ||
        !CreateProcessW(image, command, nullptr, nullptr, FALSE, debug ? CREATE_SUSPENDED : 0,
                        nullptr, nullptr, &startup, &child)) {
        check(FALSE, description);
        return;
    }
#ifdef _WIN64
    if (debug)
        check_debugger(child.hProcess, child.hThread);
#endif
    CloseHandle(child.hThread);
    DWORD code = 0;
    DWORD result = WaitForSingleObject(child.hProcess, 35000);
    check(result == WAIT_OBJECT_0 && GetExitCodeProcess(child.hProcess, &code) && code == expected, description);
    if (result != WAIT_OBJECT_0)
        TerminateProcess(child.hProcess, 1);
    CloseHandle(child.hProcess);
}

static HANDLE open_ready(ACCESS_MASK access)
{
    static WCHAR path[] = L"\\KernelObjects\\SystemErrorPortReady";
    UNICODE_STRING name = RTL_CONSTANT_STRING(path);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    HANDLE event = nullptr;
    return NT_SUCCESS(NtOpenEvent(&event, access, &attributes)) ? event : nullptr;
}

void mainCRTStartup(void)
{
    LPCWSTR command = GetCommandLineW();
    if (wcsstr(command, L" --fault-av")) {
        volatile BYTE *page = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS);
        if (!page)
            ExitProcess(3);
        *page = 1;
        ExitProcess(2);
    }
    if (wcsstr(command, L" --fault-fast")) {
        __fastfail(7);
        ExitProcess(2);
    }

    HANDLE ready = open_ready(SYNCHRONIZE);
    check(ready && WaitForSingleObject(ready, 0) == WAIT_TIMEOUT, "error port exists and starts unready");
    HANDLE write_access = open_ready(EVENT_MODIFY_STATE);
    check(!write_access, "ordinary client cannot signal SystemErrorPortReady");
    if (write_access)
        CloseHandle(write_access);
    WCHAR port[] = L"\\WindowsErrorReportingServicePort";
    check(NtSetSystemInformation((SYSTEM_INFORMATION_CLASS)114, port, sizeof(port)) == STATUS_PRIVILEGE_NOT_HELD,
          "ordinary client cannot register the system error port");

    ULONG subscribers = 0;
    check(NT_SUCCESS(NtQueryWnfStateNameInformation(&wer_start, WnfInfoSubscribersPresent, nullptr, &subscribers,
                                                  sizeof(subscribers))) && subscribers,
          "the SCM subscribes to WNF_WER_SERVICE_START");
    check_exception(L"--fault-av", (DWORD)STATUS_ACCESS_VIOLATION, FALSE, "unhandled AV preserves exit status");
    check(ready && WaitForSingleObject(ready, 1000) == WAIT_OBJECT_0, "unhandled AV triggered a ready error port");
#ifdef _WIN64
    check_exception(L"--fault-fast", (DWORD)STATUS_STACK_BUFFER_OVERRUN, TRUE, "fast fail preserves exit status");
#else
    check_exception(L"--fault-fast", (DWORD)STATUS_STACK_BUFFER_OVERRUN, FALSE, "fast fail preserves exit status");
#endif
    if (ready)
        CloseHandle(ready);
    check(!failures, "BATCH9F WER REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
