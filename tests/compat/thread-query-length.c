#include <mime/win32/winbase.h>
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

void mainCRTStartup(void)
{
    HANDLE self = NtCurrentThread();
    ULONG buf4 = 0xDEADBEEFu;
    UCHAR bytes[4] = {0xAA, 0xBB, 0xCC, 0xDD};
    ULONG ret = 0x55555555u;

    NTSTATUS st = NtQueryInformationThread(self, ThreadHideFromDebugger, &buf4, sizeof(buf4), nullptr);
    check(st == STATUS_INFO_LENGTH_MISMATCH, "ThreadHideFromDebugger rejects length 4 before set");

    st = NtQueryInformationThread(self, ThreadHideFromDebugger, &buf4, 0, nullptr);
    check(st == STATUS_INFO_LENGTH_MISMATCH, "ThreadHideFromDebugger rejects length 0");

    st = NtQueryInformationThread(self, ThreadHideFromDebugger, &bytes[1], 1, &ret);
    check(NT_SUCCESS(st) && bytes[1] == 0 && ret == 1,
          "ThreadHideFromDebugger accepts unaligned 1-byte buffer and reports 0 initially");

    st = NtSetInformationThread(self, ThreadHideFromDebugger, &bytes[1], 1);
    check(st == STATUS_INFO_LENGTH_MISMATCH, "NtSetInformationThread(ThreadHideFromDebugger) rejects non-zero length");

    st = NtSetInformationThread(self, ThreadHideFromDebugger, nullptr, 0);
    check(NT_SUCCESS(st), "NtSetInformationThread(ThreadHideFromDebugger) succeeds with length 0");

    st = NtQueryInformationThread(self, ThreadHideFromDebugger, &buf4, sizeof(buf4), nullptr);
    check(st == STATUS_INFO_LENGTH_MISMATCH, "ThreadHideFromDebugger rejects length 4 after set");

    bytes[1] = 0;
    ret = 0;
    st = NtQueryInformationThread(self, ThreadHideFromDebugger, &bytes[1], 1, &ret);
    check(NT_SUCCESS(st) && bytes[1] == 1 && ret == 1,
          "ThreadHideFromDebugger reports 1 after NtSetInformationThread");

    struct {
        THREAD_BASIC_INFORMATION basic;
        ULONG extra;
    } big_basic = {};
    st = NtQueryInformationThread(self, ThreadBasicInformation, &big_basic, sizeof(big_basic), nullptr);
    check(st == STATUS_INFO_LENGTH_MISMATCH, "ThreadBasicInformation rejects oversized buffer");
    st = NtQueryInformationThread(self, ThreadBasicInformation, &big_basic.basic, sizeof(big_basic.basic), nullptr);
    check(NT_SUCCESS(st), "ThreadBasicInformation accepts exact buffer size");

    ULONG64 big_times[5] = {};
    st = NtQueryInformationThread(self, ThreadTimes, big_times, sizeof(big_times), nullptr);
    check(st == STATUS_INFO_LENGTH_MISMATCH, "ThreadTimes rejects oversized buffer");
    st = NtQueryInformationThread(self, ThreadTimes, big_times, 4 * sizeof(ULONG64), nullptr);
    check(NT_SUCCESS(st), "ThreadTimes accepts exact buffer size");

    ULONG64 big_last = 0;
    ULONG last = 0;
    st = NtQueryInformationThread(self, ThreadAmILastThread, &big_last, sizeof(big_last), nullptr);
    check(st == STATUS_INFO_LENGTH_MISMATCH, "ThreadAmILastThread rejects oversized buffer");
    st = NtQueryInformationThread(self, ThreadAmILastThread, &last, sizeof(last), nullptr);
    check(NT_SUCCESS(st), "ThreadAmILastThread accepts exact buffer size");

    check(failures == 0, failures == 0 ? "REGRESSION PASS" : "REGRESSION FAIL");
    ExitProcess(failures ? 1 : 0);
}
