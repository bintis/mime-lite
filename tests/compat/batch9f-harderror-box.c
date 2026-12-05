#include <mime/nt.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/winsvc.h>

typedef NTSTATUS (NTAPI *RAISE_ERROR)(NTSTATUS, ULONG, ULONG, ULONG_PTR *, ULONG, ULONG *);
static RAISE_ERROR raise_error;
static unsigned failures;
static const WCHAR service_name[] = L"MimeBatch9HardErrorContract";
static const WCHAR safe_argument[] = L"--batch9-harderror-service";
static const WCHAR service_exe[] = L"C:\\Windows\\Temp\\MimeBatch9HardErrorContract.exe";
static const WCHAR service_result[] = L"C:\\Windows\\Temp\\MimeBatch9HardErrorContract.result";
#ifdef _WIN64
#define WIDTH L"x64"
#else
#define WIDTH L"x86"
#endif
static const WCHAR captions[][60] = {L"Mime hard error cancel " WIDTH, L"Mime hard error OK " WIDTH,
                                    L"Mime hard error no-wait " WIDTH, L"Mime hard error suppressed " WIDTH,
                                    L"Mime hard error timeout " WIDTH, L"Mime hard error session zero " WIDTH};
static const WCHAR body[] = L"Isolated hard error test \u6D4B\u8BD5";

typedef struct CALL {
    const WCHAR *Caption;
    ULONG Option;
    UINT Style;
    DWORD Timeout;
    ULONG Response;
    NTSTATUS Status;
} CALL;

static void check(BOOL ok, const char *label)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, label, lstrlenA(label), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static DWORD WINAPI call_error(void *param)
{
    CALL *call = param;
    UNICODE_STRING text = {sizeof(body) - sizeof(WCHAR), sizeof(body), (WCHAR *)body};
    USHORT title_bytes = lstrlenW(call->Caption) * sizeof(WCHAR);
    UNICODE_STRING title = {title_bytes, title_bytes + sizeof(WCHAR), (WCHAR *)call->Caption};
    ULONG_PTR parameters[] = {(ULONG_PTR)&text, (ULONG_PTR)&title, call->Style, call->Timeout};
    call->Status = raise_error(0x40000018, ARRAYSIZE(parameters), 3, parameters, call->Option, &call->Response);
    return 0;
}

static BOOL verify_process(HWND window)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (!pid || pid == GetCurrentProcessId())
        return FALSE;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return FALSE;
    WCHAR image[MAX_PATH];
    DWORD chars = ARRAYSIZE(image);
    BOOL ok = QueryFullProcessImageNameW(process, 0, image, &chars) &&
              !lstrcmpiW(image, L"C:\\Windows\\System32\\harderror.exe");
    CloseHandle(process);
    return ok;
}

static BOOL CALLBACK match_text(HWND window, LPARAM found)
{
    WCHAR text[128];
    if (GetWindowTextW(window, text, ARRAYSIZE(text)) && !lstrcmpW(text, body)) {
        *(BOOL *)found = TRUE;
        return FALSE;
    }
    return TRUE;
}

static void visible_case(unsigned test, ULONG option, UINT style, ULONG expected)
{
    CALL call = {.Caption = captions[test], .Option = option, .Style = style,
                 .Timeout = 5000, .Response = 99, .Status = (NTSTATUS)0x80000000};
    HANDLE thread = CreateThread(nullptr, 0, call_error, &call, 0, nullptr);
    check(thread != nullptr, "start isolated caller");
    if (!thread)
        return;
    HWND window = nullptr;
    for (unsigned i = 0; !window && i < 400; ++i) {
        window = FindWindowW(nullptr, call.Caption);
        if (!window)
            Sleep(10);
    }
    check(window && verify_process(window), "real hard error window belongs to independent System32 helper");
    if (window) {
        BOOL text_ok = FALSE;
        EnumChildWindows(window, match_text, (LPARAM)&text_ok);
        check(text_ok, "user sees exact Unicode notification body");
        if (option == 7)
            check(WaitForSingleObject(thread, 1000) == WAIT_OBJECT_0,
                  "OkNoWait returns while popup remains open");
        else
            check(WaitForSingleObject(thread, 0) == WAIT_TIMEOUT,
                  "synchronous caller waits while popup is open");
        HWND control = GetDlgItem(window, IDCANCEL);
        check(control != nullptr, "expected response button exists");
        if (control)
            PostMessageW(control, BM_CLICK, 0, 0);
    }
    if (WaitForSingleObject(thread, 7000) != WAIT_OBJECT_0) {
        check(FALSE, "caller finishes after response");
        ExitProcess(1);
    }
    CloseHandle(thread);
    check(call.Status == 0 && call.Response == expected, "button maps to expected NtRaiseHardError response");
    for (unsigned i = 0; i < 120 && FindWindowW(nullptr, call.Caption); ++i)
        Sleep(10);
}

static void fallback_when_hidden(void)
{
    CALL timeout = {.Caption = captions[4], .Option = 2, .Style = MB_OKCANCEL, .Timeout = 800, .Response = 99};
    HANDLE thread = CreateThread(nullptr, 0, call_error, &timeout, 0, nullptr);
    check(thread != nullptr, "start no-response timeout case");
    if (!thread)
        return;
    BOOL visible = FALSE;
    for (unsigned i = 0; i < 70; ++i) {
        if (FindWindowW(nullptr, timeout.Caption)) {
            visible = TRUE;
            break;
        }
        Sleep(10);
    }
    check(visible, "timed notification appears without any control input");
    BOOL finished = WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0;
    check(finished, "timed notification closes itself");
    if (!finished)
        ExitProcess(1);
    check(timeout.Status == 0 && timeout.Response == 6 && !FindWindowW(nullptr, timeout.Caption),
          "timeout reports the default response and removes popup");
    CloseHandle(thread);
}

static void service_test_entry(void)
{
    CALL call = {.Caption = captions[5], .Option = 2, .Style = MB_OKCANCEL, .Timeout = 4000, .Response = 99};
    DWORD session = ~0u;
    ULONGLONG start = GetTickCount64();
    call_error(&call);
    BOOL passed = ProcessIdToSessionId(GetCurrentProcessId(), &session) && !session &&
                  call.Status == 0 && call.Response == 6 && GetTickCount64() - start < 1500 &&
                  !FindWindowW(nullptr, call.Caption);
    HANDLE file = CreateFileW(service_result, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(file, &passed, sizeof(passed), &written, nullptr);
        CloseHandle(file);
    }
    ExitProcess(passed ? 0 : 1);
}

static void test_noninteractive_session(void)
{
    WCHAR exe[MAX_PATH], command[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
    CreateDirectoryW(L"C:\\Windows\\Temp", nullptr);
    BOOL copied = CopyFileW(exe, service_exe, TRUE);
    check(copied, "copy contract executable for disposable System session");
    if (!copied)
        return;
    lstrcpyW(command, L"\"");
    lstrcatW(command, service_exe);
    lstrcatW(command, L"\" ");
    lstrcatW(command, safe_argument);
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    SC_HANDLE service = manager ? CreateServiceW(manager, service_name, service_name, SERVICE_ALL_ACCESS,
                                                SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                                command, nullptr, nullptr, nullptr, nullptr, nullptr) : nullptr;
    check(service != nullptr, "install disposable session 0 fixture in isolated SCM");
    if (service)
        StartServiceW(service, 0, nullptr);
    BOOL passed = FALSE, reported = FALSE;
    for (unsigned n = 0; service && n < 100; ++n) {
        HANDLE file = CreateFileW(service_result, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD received = 0;
            reported = ReadFile(file, &passed, sizeof(passed), &received, nullptr) && received == sizeof(passed);
            CloseHandle(file);
            if (reported)
                break;
        }
        Sleep(20);
    }
    check(reported && passed, "actual session 0 returns default response promptly without a popup");
    if (service) {
        DeleteService(service);
        CloseServiceHandle(service);
    }
    if (manager)
        CloseServiceHandle(manager);
    DeleteFileW(service_result);
    DeleteFileW(service_exe);
}

void mainCRTStartup(void)
{
    raise_error = (RAISE_ERROR)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtRaiseHardError");
    LPCWSTR args = GetCommandLineW();
    LPCWSTR tail = args + lstrlenW(args);
    while (tail > args && tail[-1] != L' ')
        --tail;
    if (raise_error && !lstrcmpW(tail, safe_argument))
        service_test_entry();
    check(raise_error != nullptr, "native hard error entry");
    if (!raise_error)
        ExitProcess(1);
    visible_case(0, 2, MB_OKCANCEL | MB_ICONERROR, 3);
    visible_case(1, 1, MB_OK | MB_ICONINFORMATION, 6);
    visible_case(2, 7, MB_OK | MB_ICONINFORMATION, 6);

    fallback_when_hidden();
    test_noninteractive_session();
    UINT previous = SetErrorMode(SEM_FAILCRITICALERRORS);
    CALL silent = {.Caption = captions[3], .Option = 2, .Style = MB_OKCANCEL, .Response = 99};
    call_error(&silent);
    check(silent.Status == 0 && silent.Response == 0 && !FindWindowW(nullptr, silent.Caption),
          "process suppression remains effective without a popup");
    SetErrorMode(previous);
    check(!failures, "BATCH9F HARD ERROR BOX REGRESSION PASS");
    ExitProcess(failures != 0);
}
