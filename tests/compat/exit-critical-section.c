/* Build this as an executable and, with COMPAT_CS_FIXTURE, as its same-name sibling DLL. */
#include <mime/win32/shellapi.h>
#include <mime/win32/winuser.h>

static void print(PCSTR text)
{
    DWORD n = 0, written;
    while (text[n]) n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, n, &written, nullptr);
}

#ifdef COMPAT_CS_FIXTURE
static CRITICAL_SECTION lock;
static HANDLE completed;

static DWORD WINAPI hold_lock(PVOID ready)
{
    EnterCriticalSection(&lock);
    SetEvent(ready);
    Sleep(INFINITE);
    return 0;
}

__declspec(dllexport) BOOL PrepareExitLock(HANDLE witness, BOOL contended)
{
    InitializeCriticalSection(&lock);
    if (contended) {
        HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ready)
            return FALSE;
        HANDLE thread = CreateThread(nullptr, 0, hold_lock, ready, 0, nullptr);
        if (!thread) {
            CloseHandle(ready);
            return FALSE;
        }
        CloseHandle(thread);
        /* If the worker isn't ready the child will exit, so don't close an event it might still use. */
        if (WaitForSingleObject(ready, 2000) != WAIT_OBJECT_0)
            return FALSE;
        CloseHandle(ready);
    }
    completed = witness;
    return TRUE;
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_DETACH && reserved && completed) {
        print("PROCESS_DETACH: entering critical section\n");
        EnterCriticalSection(&lock);
        EnterCriticalSection(&lock); /* recursive, still uncontended when the first call acquired it */
        LeaveCriticalSection(&lock);
        LeaveCriticalSection(&lock);
        SetEvent(completed);
    }
    return TRUE;
}
#else
static BOOL fixture_path(WCHAR exe[MAX_PATH], BOOL dll)
{
    DWORD size = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (size < 5 || size >= MAX_PATH || exe[size - 4] != L'.')
        return FALSE;
    if (dll) {
        exe[size - 3] = L'd';
        exe[size - 2] = L'l';
        exe[size - 1] = L'l';
    }
    return TRUE;
}

static void child(BOOL contended, PCWSTR event_name)
{
    WCHAR dll[MAX_PATH];
    HANDLE witness = OpenEventW(EVENT_MODIFY_STATE, FALSE, event_name);
    if (!witness || !fixture_path(dll, TRUE))
        ExitProcess(2);
    HMODULE module = LoadLibraryW(dll);
    BOOL (*prepare)(HANDLE, BOOL) = module ? (void *)GetProcAddress(module, "PrepareExitLock") : nullptr;
    if (!prepare || !prepare(witness, contended))
        ExitProcess(3);
    ExitProcess(37);
}

static BOOL run_test(BOOL contended)
{
    WCHAR exe[MAX_PATH], name[80], cmd[MAX_PATH + 115];
    if (!fixture_path(exe, FALSE))
        return FALSE;
    wsprintfW(name, L"Mime-ExitCS-%08x-%08x-%u", GetCurrentProcessId(), GetTickCount(), contended);
    HANDLE witness = CreateEventW(nullptr, TRUE, FALSE, name);
    if (!witness)
        return FALSE;
    wsprintfW(cmd, L"\"%ls\" %u %ls", exe, contended, name);
    STARTUPINFOW si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, cmd, nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(witness);
        return FALSE;
    }
    CloseHandle(pi.hThread);
    DWORD exit_code = 0;
    DWORD state = WaitForSingleObject(pi.hProcess, 4200);
    if (state != WAIT_OBJECT_0) {
        print("FAIL: child did not exit promptly; cleaning up this test child\n");
        if (!TerminateProcess(pi.hProcess, 4) || WaitForSingleObject(pi.hProcess, 1500) != WAIT_OBJECT_0)
            print("FAIL: child cleanup not confirmed\n");
    }
    BOOL ok = state == WAIT_OBJECT_0 && GetExitCodeProcess(pi.hProcess, &exit_code) && exit_code == 37 &&
              WaitForSingleObject(witness, 0) == (contended ? WAIT_TIMEOUT : WAIT_OBJECT_0);
    CloseHandle(pi.hProcess);
    CloseHandle(witness);
    print(contended ? (ok ? "contended detach exits with code 37: PASS\n" : "contended detach: FAIL\n")
                    : (ok ? "uncontended and recursive detach still work: PASS\n" : "uncontended detach: FAIL\n"));
    return ok;
}

void mainCRTStartup(void)
{
    int argc = 0;
    PWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv)
        ExitProcess(2);
    if (argc == 3)
        child(argv[1][0] == L'1', argv[2]);
    LocalFree(argv);
    BOOL clean = run_test(FALSE);
    BOOL busy = run_test(TRUE);
    if (clean && busy)
        print("EXIT CRITICAL SECTION REGRESSION PASS\n");
    ExitProcess(clean && busy ? 0 : 1);
}
#endif
