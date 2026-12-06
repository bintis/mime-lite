/*
 * Contract test for 9F 86199fa0 equivalent:
 * Verifies real elevation request via ShellExecuteExW("runas") from both x86 and x64 callers
 * passes arguments, returns a valid process handle without 32/64 handle truncation, spawns
 * an actually elevated process (TokenElevation == 1), and roundtrips exact exit code 42.
 */
#include <mime/win32/shellapi.h>
#include <mime/win32/winbase.h>

static unsigned failures;
static void check(BOOL ok, const char *s)
{
    HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(o, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(o, s, lstrlenA(s), nullptr, nullptr);
    WriteFile(o, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

void mainCRTStartup(void)
{
    const WCHAR *cmd = GetCommandLineW();
    if (wcsstr(cmd, L"--elevated-child")) {
        HANDLE tok = nullptr;
        DWORD elev = 0;
        ULONG len = 0;
        BOOL ok = NT_SUCCESS(NtOpenProcessToken(NtCurrentProcess(), 0x0008, &tok)) &&
                  NT_SUCCESS(NtQueryInformationToken(tok, 20 /* TokenElevation */, &elev, sizeof(elev), &len)) && elev != 0;
        if (tok)
            CloseHandle(tok);
        BOOL arg_ok = wcsstr(cmd, L"TOKEN_ARG_9F8619") != nullptr;
        ExitProcess((ok && arg_ok) ? 42 : 7);
    }

    WCHAR exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    SHELLEXECUTEINFOW sei = {sizeof(sei)};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = exe;
    sei.lpParameters = L"--elevated-child TOKEN_ARG_9F8619";
    sei.nShow = SW_HIDE;

    check(ShellExecuteExW(&sei) && sei.hProcess != nullptr, "ShellExecuteExW(runas) launches elevated child and returns hProcess");
    if (sei.hProcess) {
        DWORD wr = WaitForSingleObject(sei.hProcess, 10000);
        check(wr == WAIT_OBJECT_0, "elevated child terminates cleanly");
        DWORD code = 0;
        check(GetExitCodeProcess(sei.hProcess, &code) && code == 42,
              "elevated child confirmed TokenElevation==1 and exact argument roundtrip (rc=42)");
        CloseHandle(sei.hProcess);
    }
    check(!failures, "BATCH9F ELEVATE X86/X64 REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
