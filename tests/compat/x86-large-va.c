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

void mainCRTStartup(void)
{
    static const wchar_t *const dlls[] = {
        L"advapi32.dll", L"ole32.dll", L"shell32.dll", L"iphlpapi.dll",
        L"mfplat.dll", L"dwmapi.dll", L"shcore.dll", L"propsys.dll",
        L"winhttp.dll", L"cfgmgr32.dll", L"combase.dll", L"gdiplus.dll",
        L"comctl32.dll", L"shlwapi.dll", L"ucrtbase.dll", L"msvcrt.dll",
    };
    unsigned loaded = 0;
    for (unsigned i = 0; i < sizeof(dlls) / sizeof(dlls[0]); i++) {
        if (LoadLibraryW(dlls[i]))
            loaded++;
    }
    check(loaded == sizeof(dlls) / sizeof(dlls[0]), "loaded system DLLs without failure");

    /* 512 MiB contiguous VA reservation must succeed even with many system DLLs loaded. */
    LPVOID big = VirtualAlloc(nullptr, 0x20000000u, MEM_RESERVE, PAGE_NOACCESS);
    check(big != nullptr, "VirtualAlloc(512 MiB) contiguous reservation succeeds");
    if (big)
        VirtualFree(big, 0, MEM_RELEASE);

    if (!failures)
        check(TRUE, "REGRESSION PASS x86-large-va");
    ExitProcess(failures ? 1 : 0);
}
