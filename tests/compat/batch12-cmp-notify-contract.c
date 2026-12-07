#include <mime/win32/cfgmgr32.h>
#include <mime/win32/winbase.h>

static unsigned failures;
static void check(BOOL ok, const char *label)
{
    DWORD n = 0, written;
    while (label[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), label, n, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &written, 0);
    failures += !ok;
}

static DWORD CALLBACK dummy_notify_callback(HCMNOTIFICATION notify, PVOID context, CM_NOTIFY_ACTION action,
                                            PCM_NOTIFY_EVENT_DATA event_data, DWORD event_data_size)
{
    (void)notify;
    (void)context;
    (void)action;
    (void)event_data;
    (void)event_data_size;
    return ERROR_SUCCESS;
}

#ifndef _WIN64
static BOOL run_child_capture(PCWSTR app, PWSTR cmdline, DWORD *exit_code, char *buf, DWORD buf_cap, DWORD *got_bytes)
{
    SECURITY_ATTRIBUTES sa = {sizeof(sa), 0, TRUE};
    HANDLE rpipe = 0, wpipe = 0;
    if (!CreatePipe(&rpipe, &wpipe, &sa, 0))
        return FALSE;
    SetHandleInformation(rpipe, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wpipe;
    si.hStdError = wpipe;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi = {};
    BOOL created = CreateProcessW(app, cmdline, 0, 0, TRUE, 0, 0, 0, &si, &pi);
    CloseHandle(wpipe);
    if (!created) {
        CloseHandle(rpipe);
        return FALSE;
    }
    DWORD total = 0;
    for (;;) {
        DWORD chunk = 0;
        char scratch[256];
        DWORD want = total + 1 < buf_cap ? (buf_cap - 1 - total < sizeof(scratch) ? buf_cap - 1 - total : sizeof(scratch))
                                         : sizeof(scratch);
        if (!ReadFile(rpipe, total + 1 < buf_cap ? buf + total : scratch, want, &chunk, 0) || !chunk)
            break;
        if (total + 1 < buf_cap)
            total += chunk;
    }
    if (buf_cap)
        buf[total < buf_cap ? total : buf_cap - 1] = 0;
    if (got_bytes)
        *got_bytes = total;
    CloseHandle(rpipe);
    BOOL waited = WaitForSingleObject(pi.hProcess, 15000) == WAIT_OBJECT_0;
    DWORD code = 0xFFFFFFFFu;
    if (waited)
        GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exit_code)
        *exit_code = code;
    return waited;
}

static BOOL contains_ascii(const char *haystack, const char *needle)
{
    if (!*needle)
        return TRUE;
    for (const char *h = haystack; *h; h++) {
        const char *a = h, *b = needle;
        while (*a && *b && *a == *b) {
            a++;
            b++;
        }
        if (!*b)
            return TRUE;
    }
    return FALSE;
}

static void check_syswow64_shims(void)
{
    WCHAR cmd[512];
    char out[4096];
    DWORD code = 0, got = 0;

    /* 1. SysWOW64 dism.exe help forwards via Sysnative and returns 0 with usage output. */
    lstrcpyW(cmd, L"\"C:\\Windows\\SysWOW64\\dism.exe\" help");
    BOOL ok = run_child_capture(L"C:\\Windows\\SysWOW64\\dism.exe", cmd, &code, out, sizeof(out), &got);
    check(ok && code == 0 && got > 20 && contains_ascii(out, "features"),
          "x86 SysWOW64 dism.exe forwards help via Sysnative with exit 0");

    /* 2. SysWOW64 dism.exe forwards quoted argument with spaces and propagates non-zero error code. */
    lstrcpyW(cmd, L"\"C:\\Windows\\SysWOW64\\dism.exe\" status \"no such feature with spaces\"");
    ok = run_child_capture(L"C:\\Windows\\SysWOW64\\dism.exe", cmd, &code, out, sizeof(out), &got);
    check(ok && code != 0,
          "x86 SysWOW64 dism.exe preserves quoted space arg and propagates non-zero error code");

    /* 3. SysWOW64 fondue.exe help forwards via Sysnative and returns 0 without recursion. */
    lstrcpyW(cmd, L"\"C:\\Windows\\SysWOW64\\fondue.exe\" help");
    ok = run_child_capture(L"C:\\Windows\\SysWOW64\\fondue.exe", cmd, &code, out, sizeof(out), &got);
    check(ok && code == 0 && got > 20 && contains_ascii(out, "features"),
          "x86 SysWOW64 fondue.exe forwards help via Sysnative with exit 0");

    /* 4. SysWOW64 fondue.exe propagates bad-parameter error code cleanly. */
    lstrcpyW(cmd, L"\"C:\\Windows\\SysWOW64\\fondue.exe\" /invalid-flag:\"quoted value\"");
    ok = run_child_capture(L"C:\\Windows\\SysWOW64\\fondue.exe", cmd, &code, out, sizeof(out), &got);
    check(ok && code == 87,
          "x86 SysWOW64 fondue.exe forwards quoted bad flag and returns ERROR_INVALID_PARAMETER (87)");
}
#endif

void mainCRTStartup(void)
{
    HCMNOTIFICATION notification = (HCMNOTIFICATION)(ULONG_PTR)1;
    check(CMP_Register_Notification(0, 0, 0, L"test-service", &notification) == CR_INVALID_POINTER,
          "five-argument CMP entry validates required pointers");
    check(notification == (HCMNOTIFICATION)(ULONG_PTR)1,
          "invalid-pointer failure leaves caller output untouched");
    notification = (HCMNOTIFICATION)(ULONG_PTR)1;
    check(CM_Register_Notification(0, 0, 0, &notification) == CR_INVALID_POINTER,
          "public four-argument CM entry remains compatible");
    check(notification == (HCMNOTIFICATION)(ULONG_PTR)1,
          "public invalid-pointer failure leaves caller output untouched");

    /* Bad cbSize must fail with CR_INVALID_STRUCTURE_SIZE and leave output untouched. */
    static CM_NOTIFY_FILTER bad;
    bad.cbSize = 4;
    notification = (HCMNOTIFICATION)(ULONG_PTR)2;
    check(CMP_Register_Notification(&bad, 0, dummy_notify_callback, L"test-service", &notification) ==
              CR_INVALID_STRUCTURE_SIZE &&
              notification == (HCMNOTIFICATION)(ULONG_PTR)2,
          "five-argument CMP entry rejects invalid cbSize without touching output");

    /* Valid register/unregister loop exercises x86 @20/@16 stdcall stack balance and object lifecycle. */
    static CM_NOTIFY_FILTER filter;
    filter.cbSize = sizeof(filter);
    filter.Flags = CM_NOTIFY_FILTER_FLAG_ALL_INTERFACE_CLASSES;
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
    BOOL lifecycle_ok = TRUE;
    for (int i = 0; i < 4; i++) {
        HCMNOTIFICATION h5 = 0, h4 = 0;
        if (CMP_Register_Notification(&filter, (PVOID)(ULONG_PTR)(i + 1), dummy_notify_callback, L"test-service",
                                      &h5) != CR_SUCCESS ||
            !h5)
            lifecycle_ok = FALSE;
        if (CM_Register_Notification(&filter, (PVOID)(ULONG_PTR)(i + 10), dummy_notify_callback, &h4) != CR_SUCCESS ||
            !h4)
            lifecycle_ok = FALSE;
        if (h5 && CM_Unregister_Notification(h5) != CR_SUCCESS)
            lifecycle_ok = FALSE;
        if (h4 && CM_Unregister_Notification(h4) != CR_SUCCESS)
            lifecycle_ok = FALSE;
        /* Double unregister must fail cleanly. */
        if (h5 && CM_Unregister_Notification(h5) == CR_SUCCESS)
            lifecycle_ok = FALSE;
    }
    check(lifecycle_ok, "five-arg CMP and four-arg CM register/unregister lifecycle and stack balance");

#ifndef _WIN64
    check_syswow64_shims();
#endif

    check(!failures, "BATCH12 CFGMGR32 NOTIFY REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
