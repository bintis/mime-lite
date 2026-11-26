#include <mime/win32/winbase.h>

static unsigned failures;

static void check(BOOL ok, const char *text)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, text, lstrlenA(text), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

static DWORD WINAPI record_teb(void *context)
{
    *(PTEB *)context = NtCurrentTeb();
    return 0;
}

void mainCRTStartup(void)
{
    PTEB previous[24];
    BOOL recorded = TRUE, distinct = TRUE;
    for (unsigned i = 0; i < RTL_NUMBER_OF(previous); i++) {
        previous[i] = nullptr;
        HANDLE thread = CreateThread(nullptr, 0, record_teb, &previous[i], 0, nullptr);
        if (!thread || WaitForSingleObject(thread, 5000) != WAIT_OBJECT_0 || !previous[i]) {
            recorded = FALSE;
            break;
        }
        CloseHandle(thread);
        if (sizeof(void *) == 8) {
            for (unsigned j = 0; j < i; j++)
                if (previous[j] == previous[i])
                    distinct = FALSE;
        }
    }
    check(recorded, "sequential workers each reported a TEB");
    if (sizeof(void *) == 8)
        check(recorded && distinct, "native TEB allocation does not immediately reuse released addresses");
    if (!failures)
        check(TRUE, "REGRESSION PASS thread-teb-reuse");
    ExitProcess(failures ? 1 : 0);
}
