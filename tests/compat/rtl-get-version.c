#include <mime/win32/winbase.h>
#include <mime/ntrtl.h>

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

void mainCRTStartup(void)
{
    struct {
        OSVERSIONINFOW base;
        ULONG64 canary;
    } uninit;
    unsigned char *p = (unsigned char *)&uninit.base;
    for (unsigned i = 0; i < sizeof(uninit.base); i++)
        p[i] = 0xAA;
    uninit.canary = 0x1122334455667788ULL;

    NTSTATUS status = RtlGetVersion((RTL_OSVERSIONINFOEXW *)&uninit.base);
    check(status == 0 && uninit.base.dwMajorVersion >= 10 && uninit.base.dwPlatformId == VER_PLATFORM_WIN32_NT,
          "RtlGetVersion populates base fields when dwOSVersionInfoSize is 0xAAAAAAAA");
    check(uninit.canary == 0x1122334455667788ULL,
          "RtlGetVersion does not overrun OSVERSIONINFOW when dwOSVersionInfoSize is 0xAAAAAAAA");

    struct {
        OSVERSIONINFOW base;
        ULONG64 canary;
    } exact_base;
    exact_base.base.dwOSVersionInfoSize = sizeof(OSVERSIONINFOW);
    exact_base.canary = 0xCAFEBABEDEADBEEFULL;
    status = RtlGetVersion((RTL_OSVERSIONINFOEXW *)&exact_base.base);
    check(status == 0 && exact_base.base.dwMajorVersion >= 10 && exact_base.canary == 0xCAFEBABEDEADBEEFULL,
          "RtlGetVersion does not overrun OSVERSIONINFOW when dwOSVersionInfoSize is sizeof(OSVERSIONINFOW)");

    RTL_OSVERSIONINFOEXW ex = {.dwOSVersionInfoSize = sizeof(RTL_OSVERSIONINFOEXW)};
    status = RtlGetVersion(&ex);
    check(status == 0 && ex.dwMajorVersion >= 10 && ex.wProductType == 1 && ex.wSuiteMask == 0x100,
          "RtlGetVersion populates extended fields when dwOSVersionInfoSize is sizeof(RTL_OSVERSIONINFOEXW)");

    if (!failures)
        check(TRUE, "REGRESSION PASS rtl-get-version");
    ExitProcess(failures ? 1 : 0);
}
