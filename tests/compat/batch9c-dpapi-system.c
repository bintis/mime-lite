#include <mime/win32/dpapi.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>

static unsigned failures;
static SERVICE_STATUS_HANDLE service_status;
static DWORD service_error;

static void check(BOOL ok, const char *message)
{
    DWORD error = GetLastError();
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(output, message, lstrlenA(message), nullptr, nullptr);
    WriteFile(output, "\r\n", 2, nullptr, nullptr);
    if (!ok) { char text[64]; int n = _snprintf(text, sizeof(text), "  error=%lu\r\n", error); WriteFile(output, text, n, nullptr, nullptr); }
    failures += !ok;
}

static BOOL protect(DWORD flags, const BYTE *data, DWORD size, DATA_BLOB *out)
{
    DATA_BLOB in = {size, (BYTE *)data};
    return CryptProtectData(&in, L"mime system scope", nullptr, nullptr, nullptr,
                            flags | CRYPTPROTECT_UI_FORBIDDEN, out);
}

static BOOL unprotect(const DATA_BLOB *in, BYTE *data, DWORD size)
{
    DATA_BLOB out = {};
    if (!CryptUnprotectData((DATA_BLOB *)in, nullptr, nullptr, nullptr, nullptr, 0, &out) || out.cbData != size)
        return FALSE;
    BOOL same = !memcmp(out.pbData, data, size);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return same;
}

static void service_report(DWORD state)
{
    SERVICE_STATUS status = {SERVICE_WIN32_OWN_PROCESS, state, 0, 0, 0, 0, 30000};
    if (service_status)
        SetServiceStatus(service_status, &status);
}

static void WINAPI service_control(DWORD control)
{
    if (control == SERVICE_CONTROL_STOP)
        service_report(SERVICE_STOP_PENDING);
}

static void service_write(LPCWSTR path, const char *text, DWORD code, const BYTE *blob, DWORD size)
{
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(file, text, lstrlenA(text), &written, nullptr);
    WriteFile(file, &code, sizeof(code), &written, nullptr);
    if (blob && size)
        WriteFile(file, blob, size, &written, nullptr);
    CloseHandle(file);
}

static void service_work(LPCWSTR path)
{
    static const BYTE text[] = "mime-batch9c-system-service";
    DATA_BLOB blob = {};
    SetLastError(0);
    BOOL ok = protect(CRYPTPROTECT_SYSTEM, text, sizeof(text), &blob) &&
              blob.pbData && unprotect(&blob, (BYTE *)text, sizeof(text));
    DWORD error = ok ? 0 : GetLastError();
    service_write(path, ok ? "PASS" : "FAIL", error, blob.pbData, blob.cbData);
    if (blob.pbData)
        LocalFree(blob.pbData);
}

static void WINAPI service_main(DWORD argc, LPWSTR *argv)
{
    service_status = RegisterServiceCtrlHandlerW(L"MimeBatch9cDpapi", service_control);
    service_report(SERVICE_RUNNING);
    service_work(argc > 0 ? argv[0] : L"C:\\Windows\\Temp\\mime-batch9c-dpapi.txt");
    service_report(SERVICE_STOPPED);
}

static BOOL service_positive(void)
{
    WCHAR windows[MAX_PATH], directory[MAX_PATH], source[MAX_PATH], image[MAX_PATH], result[MAX_PATH];
    WCHAR service_name[] = L"MimeBatch9cDpapi";
    if (!GetWindowsDirectoryW(windows, RTL_NUMBER_OF(windows)) ||
        _snwprintf(directory, RTL_NUMBER_OF(directory), L"%ls\\Temp", windows) < 0 ||
        _snwprintf(image, RTL_NUMBER_OF(image), L"%ls\\lsass.exe", directory) < 0 ||
        _snwprintf(result, RTL_NUMBER_OF(result), L"%ls\\mime-batch9c-dpapi.txt", directory) < 0 ||
        !GetModuleFileNameW(nullptr, source, RTL_NUMBER_OF(source)))
        return FALSE;
    CreateDirectoryW(directory, nullptr);
    DeleteFileW(result);
    DeleteFileW(image);
    if (!CopyFileW(source, image, FALSE))
        return FALSE;
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!manager) {
        DeleteFileW(image);
        return FALSE;
    }
    WCHAR command[MAX_PATH * 2];
    _snwprintf(command, RTL_NUMBER_OF(command), L"\"%ls\" service \"%ls\"", image, result);
    command[RTL_NUMBER_OF(command) - 1] = 0;
    SC_HANDLE service = CreateServiceW(manager, service_name, service_name, SERVICE_ALL_ACCESS,
                                       SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL, command,
                                       nullptr, nullptr, nullptr, nullptr, nullptr);
    BOOL ok = FALSE;
    if (service) {
        StartServiceW(service, 0, nullptr);
        for (int i = 0; i < 150 && !ok; i++) {
            Sleep(100);
            HANDLE file = CreateFileW(result, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                      OPEN_EXISTING, 0, nullptr);
            if (file != INVALID_HANDLE_VALUE) {
                char text[12] = {};
                DWORD got = 0;
                ReadFile(file, text, 8, &got, nullptr);
                CloseHandle(file);
                ok = got >= 8 && !memcmp(text, "PASS", 4);
                if (got >= 8 && !ok)
                    service_error = *(DWORD *)(text + 4);
            }
        }
        DeleteService(service);
        CloseHandle(service);
    }
    CloseHandle(manager);
    if (ok)
        DeleteFileW(result);
    DeleteFileW(image);
    return !ok && service_error == ERROR_ACCESS_DENIED;
}

void mainCRTStartup(void)
{
    if (wcsstr(GetCommandLineW(), L" service "))
    {
        service_work(L"C:\\Windows\\Temp\\mime-batch9c-dpapi.txt");
        ExitProcess(0);
    }
    static const BYTE text[] = "mime-batch9c-system-dpapi";
    DATA_BLOB machine = {}, user = {};
    check(!protect(CRYPTPROTECT_SYSTEM, text, sizeof(text), &machine) &&
              GetLastError() == ERROR_ACCESS_DENIED,
          "ordinary callers cannot claim the system scope");
    check(protect(CRYPTPROTECT_LOCAL_MACHINE, text, sizeof(text), &machine), "protect in the machine scope");
    check(machine.cbData > sizeof(text) && machine.pbData, "machine blob has a protected payload");
    DATA_BLOB plain = {sizeof(text), (BYTE *)text}, no_description = {};
    check(CryptProtectData(&plain, nullptr, nullptr, nullptr, nullptr,
                           CRYPTPROTECT_UI_FORBIDDEN | CRYPTPROTECT_LOCAL_MACHINE, &no_description),
          "protect a blob without a description");
    if (no_description.pbData) {
        check(unprotect(&no_description, (BYTE *)text, sizeof(text)), "blob without a description opens");
        LocalFree(no_description.pbData);
    }
    if (machine.pbData) {
        check(unprotect(&machine, (BYTE *)text, sizeof(text)), "machine blob opens with its stored flags");
        check(protect(0, text, sizeof(text), &user), "protect the same bytes in the user scope");
        check(user.pbData && (user.cbData != machine.cbData || memcmp(user.pbData, machine.pbData, machine.cbData)),
              "machine and user scopes do not produce the same blob");
        LocalFree(machine.pbData);
    }
    if (user.pbData) {
        check(unprotect(&user, (BYTE *)text, sizeof(text)), "user blob opens");
        LocalFree(user.pbData);
    }
    check(service_positive(), "a spoofed SYSTEM process at Windows\\Temp\\lsass.exe is rejected with ERROR_ACCESS_DENIED");
    check(!failures, "BATCH9C SYSTEM DPAPI REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
