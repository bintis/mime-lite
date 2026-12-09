#include <mime/win32/winbase.h>

static unsigned g_failures;

static void log_line(const char *prefix, const char *msg)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD w;
    WriteFile(out, prefix, (DWORD)lstrlenA(prefix), &w, nullptr);
    WriteFile(out, msg, (DWORD)lstrlenA(msg), &w, nullptr);
    WriteFile(out, "\r\n", 2, &w, nullptr);
}

static void check(BOOL ok, const char *name)
{
    if (ok) {
        log_line("PASS ", name);
    } else {
        log_line("FAIL ", name);
        g_failures++;
    }
}

typedef struct CLIENT_ID_T {
    HANDLE UniqueProcess;
    HANDLE UniqueThread;
} CLIENT_ID_T;

typedef struct DBGUI_WAIT_STATE_CHANGE_T {
    ULONG NewState;
    ULONG Pad;
    CLIENT_ID_T AppClientId;
    UCHAR StateInfo[0xB8 - 0x18];
} DBGUI_WAIT_STATE_CHANGE_T;

#define DBG_CONTINUE_CODE ((NTSTATUS)0x00010002L)
#define STATUS_PORT_NOT_SET_CODE ((NTSTATUS)0xC0000353L)
#define DEBUG_ALL_ACCESS_MASK 0x001F000Fu

typedef NTSTATUS(NTAPI *PFN_NtCreateDebugObject)(PHANDLE, ACCESS_MASK, PVOID, ULONG);
typedef NTSTATUS(NTAPI *PFN_NtSetInformationDebugObject)(HANDLE, ULONG, PVOID, ULONG, PULONG);
typedef NTSTATUS(NTAPI *PFN_NtDebugActiveProcess)(HANDLE, HANDLE);
typedef NTSTATUS(NTAPI *PFN_NtRemoveProcessDebug)(HANDLE, HANDLE);
typedef NTSTATUS(NTAPI *PFN_NtWaitForDebugEvent)(HANDLE, BOOLEAN, PLARGE_INTEGER, PVOID);
typedef NTSTATUS(NTAPI *PFN_NtDebugContinue)(HANDLE, CLIENT_ID_T *, NTSTATUS);
typedef NTSTATUS(NTAPI *PFN_NtQueryInformationProcess)(HANDLE, ULONG, PVOID, ULONG, PULONG);

static BOOL has_arg(LPCWSTR cmd, LPCWSTR needle)
{
    if (!cmd)
        return FALSE;
    int nlen = lstrlenW(needle);
    for (int i = 0; cmd[i]; i++) {
        int j = 0;
        while (j < nlen && cmd[i + j] == needle[j])
            j++;
        if (j == nlen)
            return TRUE;
    }
    return FALSE;
}

static void run_child(BOOL do_break)
{
    HMODULE m = LoadLibraryW(L"version.dll");
    if (do_break)
        DebugBreak();
    if (m)
        FreeLibrary(m);
    ExitProcess(42);
}

#ifdef _WIN64
static void test_debug_target(LPCWSTR target_path, const char *label, BOOL expect_break,
                              PFN_NtCreateDebugObject pCreate,
                              PFN_NtSetInformationDebugObject pSetInfo,
                              PFN_NtDebugActiveProcess pAttach,
                              PFN_NtWaitForDebugEvent pWait,
                              PFN_NtDebugContinue pContinue,
                              PFN_NtQueryInformationProcess pQueryProc)
{
    HANDLE dbg = nullptr;
    NTSTATUS st = pCreate(&dbg, DEBUG_ALL_ACCESS_MASK, nullptr, 1 /* DEBUG_KILL_ON_CLOSE */);
    check(st == 0 && dbg != nullptr, "312897a6: NtCreateDebugObject succeeds");

    ULONG kill = 0, ret = 0;
    check(pSetInfo(dbg, 1, &kill, sizeof(kill), &ret) == 0 && ret == sizeof(ULONG),
          "312897a6: NtSetInformationDebugObject(kill=0) succeeds");

    WCHAR cmd[512];
    lstrcpyW(cmd, L"\"");
    lstrcatW(cmd, target_path);
    lstrcatW(cmd, expect_break ? L"\" --child-break" : L"\" --child-plain");

    STARTUPINFOW si = {0};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {0};
    BOOL ok = CreateProcessW(target_path, cmd, nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
    check(ok, label);
    if (!ok) {
        CloseHandle(dbg);
        return;
    }

    st = pAttach(pi.hProcess, dbg);
    check(st == 0, "312897a6: NtDebugActiveProcess attaches to target");

    BOOL remote_dbg = FALSE;
    check(CheckRemoteDebuggerPresent(pi.hProcess, &remote_dbg) && remote_dbg,
          "312897a6: CheckRemoteDebuggerPresent reports TRUE while attached");

    ULONG_PTR port = 0;
    check(pQueryProc(pi.hProcess, 7 /* ProcessDebugPort */, &port, sizeof(port), nullptr) == 0 && port != 0,
          "312897a6: ProcessDebugPort returns non-zero while attached");

    HANDLE queried_dbg = nullptr;
    check(pQueryProc(pi.hProcess, 30 /* ProcessDebugObjectHandle */, &queried_dbg, sizeof(queried_dbg), nullptr) == 0 &&
              queried_dbg != nullptr,
          "312897a6: ProcessDebugObjectHandle returns valid handle while attached");
    if (queried_dbg)
        CloseHandle(queried_dbg);

    ResumeThread(pi.hThread);

    BOOL saw_create_proc = FALSE;
    BOOL saw_load_dll = FALSE;
    BOOL saw_break = FALSE;
    BOOL saw_exit_proc = FALSE;
    int dll_count = 0;
    LARGE_INTEGER timeout;
    timeout.QuadPart = -50000000LL; /* 5 seconds */

    for (int iter = 0; iter < 128 && !saw_exit_proc; iter++) {
        DBGUI_WAIT_STATE_CHANGE_T ev = {0};
        st = pWait(dbg, FALSE, &timeout, &ev);
        if (st != 0)
            break;
        if (ev.NewState == 3) {
            saw_create_proc = TRUE;
            /* Close handles handed out in CreateProcess state info (FileHandle at 0, HandleToProcess at 8, HandleToThread at 16) */
            HANDLE *hs = (HANDLE *)ev.StateInfo;
            if (hs[0]) CloseHandle(hs[0]);
            if (hs[1]) CloseHandle(hs[1]);
            if (hs[2]) CloseHandle(hs[2]);
        } else if (ev.NewState == 9) {
            saw_load_dll = TRUE;
            dll_count++;
            HANDLE fh = *(HANDLE *)ev.StateInfo;
            if (fh) CloseHandle(fh);
        } else if (ev.NewState == 6 || ev.NewState == 7) {
            saw_break = TRUE;
        } else if (ev.NewState == 5) {
            ULONG exit_code = *(ULONG *)ev.StateInfo;
            if (exit_code == 42)
                saw_exit_proc = TRUE;
        }
        pContinue(dbg, &ev.AppClientId, DBG_CONTINUE_CODE);
    }

    check(saw_create_proc, "312897a6: received DbgCreateProcessStateChange");
    check(saw_load_dll && dll_count >= 1, "312897a6: received DbgLoadDllStateChange");
    if (expect_break)
        check(saw_break, "312897a6: received breakpoint exception event");
    check(saw_exit_proc, "312897a6: received DbgExitProcessStateChange(42)");

    DWORD wr = WaitForSingleObject(pi.hProcess, 5000);
    DWORD ec = 0;
    GetExitCodeProcess(pi.hProcess, &ec);
    check(wr == WAIT_OBJECT_0 && ec == 42, "312897a6: debugged process exited cleanly with 42");

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(dbg);
}
#endif

void mainCRTStartup(void)
{
    LPCWSTR cmd = GetCommandLineW();
    if (has_arg(cmd, L"--child-break"))
        run_child(TRUE);
    if (has_arg(cmd, L"--child-plain"))
        run_child(FALSE);

    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    PFN_NtQueryInformationProcess pQueryProc =
        (PFN_NtQueryInformationProcess)GetProcAddress(ntdll, "NtQueryInformationProcess");
    check(pQueryProc != nullptr, "NtQueryInformationProcess present");

    BOOL self_dbg = TRUE;
    check(CheckRemoteDebuggerPresent(GetCurrentProcess(), &self_dbg) && !self_dbg,
          "312897a6: CheckRemoteDebuggerPresent(self) is FALSE when not debugged");

    ULONG flags = 0;
    check(pQueryProc(GetCurrentProcess(), 31 /* ProcessDebugFlags */, &flags, sizeof(flags), nullptr) == 0 && flags == 1,
          "312897a6: ProcessDebugFlags defaults to 1");

    HANDLE none = (HANDLE)(ULONG_PTR)0x1234;
    check(pQueryProc(GetCurrentProcess(), 30 /* ProcessDebugObjectHandle */, &none, sizeof(none), nullptr) ==
                  STATUS_PORT_NOT_SET_CODE &&
              none == nullptr,
          "312897a6: ProcessDebugObjectHandle returns STATUS_PORT_NOT_SET when not debugged");

#ifdef _WIN64
    PFN_NtCreateDebugObject pCreate = (PFN_NtCreateDebugObject)GetProcAddress(ntdll, "NtCreateDebugObject");
    PFN_NtSetInformationDebugObject pSetInfo =
        (PFN_NtSetInformationDebugObject)GetProcAddress(ntdll, "NtSetInformationDebugObject");
    PFN_NtDebugActiveProcess pAttach = (PFN_NtDebugActiveProcess)GetProcAddress(ntdll, "NtDebugActiveProcess");
    PFN_NtRemoveProcessDebug pRemove = (PFN_NtRemoveProcessDebug)GetProcAddress(ntdll, "NtRemoveProcessDebug");
    PFN_NtWaitForDebugEvent pWait = (PFN_NtWaitForDebugEvent)GetProcAddress(ntdll, "NtWaitForDebugEvent");
    PFN_NtDebugContinue pContinue = (PFN_NtDebugContinue)GetProcAddress(ntdll, "NtDebugContinue");
    check(pCreate && pSetInfo && pAttach && pRemove && pWait && pContinue,
          "312897a6: all NT debug syscalls exported by ntdll");

    /* Invalid flag rejected */
    HANDLE bad = nullptr;
    check(pCreate(&bad, DEBUG_ALL_ACCESS_MASK, nullptr, 0x2) != 0,
          "312897a6: NtCreateDebugObject rejects invalid flag 0x2");

    WCHAR self_path[MAX_PATH];
    DWORD len = GetModuleFileNameW(nullptr, self_path, MAX_PATH);
    check(len > 0 && len < MAX_PATH, "GetModuleFileNameW");

    /* 1. Full x64 debug session with breakpoint */
    test_debug_target(self_path, "312897a6: spawn x64 debuggee", TRUE,
                      pCreate, pSetInfo, pAttach, pWait, pContinue, pQueryProc);

    /* 2. Attach + NtRemoveProcessDebug detach */
    HANDLE dbg2 = nullptr;
    if (pCreate(&dbg2, DEBUG_ALL_ACCESS_MASK, nullptr, 0) == 0) {
        WCHAR cmd2[512];
        lstrcpyW(cmd2, L"\"");
        lstrcatW(cmd2, self_path);
        lstrcatW(cmd2, L"\" --child-plain");
        STARTUPINFOW si = {0};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi = {0};
        if (CreateProcessW(self_path, cmd2, nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
            check(pAttach(pi.hProcess, dbg2) == 0, "312897a6: attach for detach test");
            check(pRemove(pi.hProcess, dbg2) == 0, "312897a6: NtRemoveProcessDebug detaches");
            BOOL rem = TRUE;
            check(CheckRemoteDebuggerPresent(pi.hProcess, &rem) && !rem,
                  "312897a6: CheckRemoteDebuggerPresent is FALSE after detach");
            ResumeThread(pi.hThread);
            DWORD wr = WaitForSingleObject(pi.hProcess, 5000);
            DWORD ec = 0;
            GetExitCodeProcess(pi.hProcess, &ec);
            check(wr == WAIT_OBJECT_0 && ec == 42, "312897a6: detached process exits 42");
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        CloseHandle(dbg2);
    }

    /* 3. af765811: Debug 32-bit WoW64 sibling if present */
    WCHAR x86_path[MAX_PATH];
    lstrcpyW(x86_path, self_path);
    if (len >= 8 && lstrcmpiW(x86_path + len - 8, L"-x64.exe") == 0) {
        lstrcpyW(x86_path + len - 8, L"-x86.exe");
        if (GetFileAttributesW(x86_path) != INVALID_FILE_ATTRIBUTES) {
            test_debug_target(x86_path, "af765811: spawn 32-bit WoW64 debuggee", FALSE,
                              pCreate, pSetInfo, pAttach, pWait, pContinue, pQueryProc);
        }
    }
#endif

    if (g_failures == 0)
        log_line("", "BATCH9 WAVE5 DEBUG REGRESSION PASS");
    else
        log_line("FAIL ", "batch9-wave5-debug had failures");
    ExitProcess(g_failures ? 1 : 0);
}
