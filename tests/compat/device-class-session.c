#include <mime/win32/cfgmgr32.h>
#include <mime/win32/setupapi.h>

DECLSPEC_IMPORT HANDLE WINAPI WTSOpenServerA(LPSTR server);
DECLSPEC_IMPORT HANDLE WINAPI WTSOpenServerExW(LPWSTR server);
DECLSPEC_IMPORT void WINAPI WTSCloseServer(HANDLE server);

static unsigned failures;

static void check(BOOL passed, PCSTR message)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, passed ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, message, lstrlenA(message), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !passed;
}

void mainCRTStartup(void)
{
    GUID class_id;
    check(CM_Enumerate_Classes(0, &class_id, 0) == CR_SUCCESS, "enumerate a device setup class");
    check(CM_Enumerate_Classes(0, &class_id, 2) == CR_INVALID_FLAG, "invalid enumeration flags are rejected");
    check(CM_Enumerate_Classes(0, nullptr, 0) == CR_INVALID_POINTER, "null class output is rejected");
    check(CM_Enumerate_Classes(4096, &class_id, 0) == CR_NO_SUCH_VALUE, "end of class enumeration");
    static const GUID display = {0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
    DWORD size = 0;
    char name[256] = {0};
    check(!SetupDiGetClassDescriptionA(&display, nullptr, 0, &size) &&
              GetLastError() == ERROR_INSUFFICIENT_BUFFER && size > 1 && size <= sizeof(name),
          "class description reports its ANSI buffer size");
    check(SetupDiGetClassDescriptionA(&display, name, sizeof(name), &size) && lstrlenA(name) + 1 == (int)size,
          "class description returns a nonempty ANSI string");
    HANDLE server = WTSOpenServerA("localhost");
    check(server && server != INVALID_HANDLE_VALUE, "ANSI session server opens the console");
    if (server && server != INVALID_HANDLE_VALUE)
        WTSCloseServer(server);
    server = WTSOpenServerExW(L".");
    check(server && server != INVALID_HANDLE_VALUE, "extended Unicode session server opens the console");
    if (server && server != INVALID_HANDLE_VALUE)
        WTSCloseServer(server);
    check(WTSOpenServerA("nonexistent.invalid") == INVALID_HANDLE_VALUE && GetLastError() == ERROR_BAD_NETPATH,
          "ANSI session server rejects a remote machine");
    if (!failures)
        check(TRUE, "REGRESSION PASS device-class-session");
    ExitProcess(failures != 0);
}
