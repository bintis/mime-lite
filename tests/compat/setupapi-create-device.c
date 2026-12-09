#include <mime/win32/setupapi.h>
#include <mime/win32/shellapi.h>

static unsigned failures;
static void check(BOOL ok, const char *label)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, label, lstrlenA(label), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

#define LOAD(name) typeof(name) *p##name = (void *)GetProcAddress(dll, #name)

void mainCRTStartup(void)
{
    int argc;
    PWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv)
        ExitProcess(2);
    HMODULE dll = LoadLibraryW(argc == 2 ? argv[1] : L"setupapi.dll");
    LocalFree(argv);
    if (!dll)
        ExitProcess(2);
    LOAD(SetupDiCreateDeviceInfoA);
    LOAD(SetupDiCreateDeviceInfoW);
    LOAD(SetupDiCreateDeviceInfoList);
    LOAD(SetupDiEnumDeviceInfo);
    LOAD(SetupDiDestroyDeviceInfoList);
    check(pSetupDiCreateDeviceInfoA && pSetupDiCreateDeviceInfoW, "both CreateDeviceInfo exports");
    if (!pSetupDiCreateDeviceInfoA || !pSetupDiCreateDeviceInfoW || !pSetupDiCreateDeviceInfoList ||
        !pSetupDiEnumDeviceInfo || !pSetupDiDestroyDeviceInfoList)
        ExitProcess(1);

    const GUID klass = {0x18058bbb, 0xabcb, 0x4466, {0xa9, 0x50, 0xb1, 0x29, 0x25, 0x37, 0x19, 0xe3}};
    const GUID other = {};
    HDEVINFO list = pSetupDiCreateDeviceInfoList(&klass, nullptr);
    if (list == INVALID_HANDLE_VALUE)
        ExitProcess(2);
    SP_DEVINFO_DATA data = {.cbSize = sizeof(data), .DevInst = 77, .Reserved = 99};
    check(!pSetupDiCreateDeviceInfoW(list, L"MimeCompatOnly", &klass, nullptr, nullptr, DICD_GENERATE_ID, &data) &&
              GetLastError() == ERROR_NOT_SUPPORTED && data.DevInst == 77 && data.Reserved == 99,
          "Unicode creation returns a real failure and leaves outputs untouched");
    check(!pSetupDiCreateDeviceInfoA(list, "MimeCompatOnly", &klass, nullptr, nullptr, DICD_GENERATE_ID, nullptr) &&
              GetLastError() == ERROR_NOT_SUPPORTED, "ANSI entry point reports unsupported creation");
    check(!pSetupDiCreateDeviceInfoW(list, L"MimeCompatOnly", &other, nullptr, nullptr, DICD_GENERATE_ID, &data) &&
              GetLastError() == ERROR_CLASS_MISMATCH, "class mismatch is rejected");
    check(!pSetupDiCreateDeviceInfoW(list, L"MimeCompatOnly", &klass, nullptr, nullptr, 0x80000000u, &data) &&
              GetLastError() == ERROR_INVALID_PARAMETER, "unknown flags are rejected");
    data.cbSize = 0;
    check(!pSetupDiCreateDeviceInfoW(list, L"MimeCompatOnly", &klass, nullptr, nullptr, DICD_GENERATE_ID, &data) &&
              GetLastError() == ERROR_INVALID_USER_BUFFER, "invalid output ABI is rejected");
    check(!pSetupDiCreateDeviceInfoW(INVALID_HANDLE_VALUE, L"MimeCompatOnly", &klass, nullptr, nullptr,
                                    DICD_GENERATE_ID, nullptr) && GetLastError() == ERROR_INVALID_HANDLE,
          "invalid device set is rejected");
    data.cbSize = sizeof(data);
    check(!pSetupDiEnumDeviceInfo(list, 0, &data) && GetLastError() == ERROR_NO_MORE_ITEMS,
          "no fake device appeared in the set");
    check(pSetupDiDestroyDeviceInfoList(list), "destroy device set");
    check(!failures, "SETUPAPI CREATE DEVICE REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
