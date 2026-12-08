#include <mime/ntrtlsec.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>

DECLSPEC_IMPORT BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(PCWSTR, DWORD, PVOID *, DWORD *);
DECLSPEC_IMPORT BOOL WINAPI OpenProcessToken(HANDLE, DWORD, HANDLE *);
DECLSPEC_IMPORT BOOL WINAPI OpenThreadToken(HANDLE, DWORD, BOOL, HANDLE *);
DECLSPEC_IMPORT BOOL WINAPI GetTokenInformation(HANDLE, DWORD, PVOID, DWORD, DWORD *);
DECLSPEC_IMPORT BOOL WINAPI EqualSid(PVOID, PVOID);
DECLSPEC_IMPORT BOOL WINAPI GetSecurityDescriptorSacl(PVOID, BOOL *, PVOID *, BOOL *);
DECLSPEC_IMPORT BOOL WINAPI GetSecurityDescriptorDacl(PVOID, BOOL *, PVOID *, BOOL *);
NTSYSAPI NTSTATUS NTAPI RtlAcquirePrivilege(ULONG *, ULONG, ULONG, PVOID *);
NTSYSAPI void NTAPI RtlReleasePrivilege(PVOID);
static unsigned failures;
static void check(BOOL ok, const char *name)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, name, lstrlenA(name), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}
static void error_code(const char *name)
{
    char text[] = "ERROR 0x00000000\r\n";
    DWORD error = GetLastError(), written;
    for (DWORD i = 0; i < 8; i++) text[8 + i] = "0123456789abcdef"[(error >> (28 - 4 * i)) & 15];
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), name, lstrlenA(name), &written, nullptr);
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, sizeof(text) - 1, &written, nullptr);
}
void mainCRTStartup(void)
{
    ULONG security = 8;
    PVOID state = nullptr;
    HANDLE process = nullptr;
    BYTE before[2048], after[2048];
    DWORD n = 0, m = 0;
    check(OpenProcessToken(GetCurrentProcess(), 8, &process) &&
          GetTokenInformation(process, 3, before, sizeof(before), &n), "capture process privileges before thread scope");
    check(NT_SUCCESS(RtlAcquirePrivilege(&security, 1, 0, &state)) && state,
          "acquire a security privilege on a temporary thread token");
    HANDLE thread = nullptr;
    check(OpenThreadToken(GetCurrentThread(), 8, TRUE, &thread), "privilege scope creates an impersonation token");
    if (thread) CloseHandle(thread);
    check(GetTokenInformation(process, 3, after, sizeof(after), &m) && n == m && !memcmp(before, after, n),
          "acquiring a thread privilege leaves process privileges unchanged");
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
    check(manager != nullptr, "open manager as an administrator");
    WCHAR name[] = L"Batch16.Service.Security";
    SC_HANDLE service = manager ? CreateServiceW(manager, name, name, 0x010F01FF,
                                SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                L"C:\\Batch16.NoSuchService.exe", nullptr, nullptr, nullptr, nullptr, nullptr) : nullptr;
    check(service != nullptr, "create a disposable service with security-management access");
    if (service) {
        DWORD needed = 0;
        check(!QueryServiceObjectSecurity(service, 4, nullptr, 0, &needed) && GetLastError() == 122 && needed >= 20,
              "security query reports required self-relative buffer length");
        PVOID descriptor = nullptr;
        check(ConvertStringSecurityDescriptorToSecurityDescriptorW(
                  L"O:SYG:SYD:P(D;;DC;;;WD)(A;;GA;;;SY)(A;;GA;;;BA)S:P(AU;SAFA;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;WD)",
                  1, &descriptor, nullptr), "create protected DACL and SACL fixture");
        BOOL set = descriptor && SetServiceObjectSecurity(service, 4 | 8 | 0x80000000u | 0x40000000u, descriptor);
        if (!set) error_code("SetServiceObjectSecurity: ");
        check(set,
              "persist a protected service DACL and SACL");
        BYTE output[2048]; needed = 0;
        check(QueryServiceObjectSecurity(service, 4 | 8, output, sizeof(output), &needed),
              "query both persisted ACLs with a security-privileged handle");
        BOOL present = FALSE, def = FALSE;
        PVOID acl = nullptr;
        check(GetSecurityDescriptorSacl(output, &present, &acl, &def) && present && acl &&
              *(WORD *)((BYTE *)acl + 4) == 1, "SACL audit ACE survives write and read");
        SC_HANDLE denied = OpenServiceW(manager, name, SERVICE_CHANGE_CONFIG);
        check(!denied && GetLastError() == 5, "explicit service deny overrides administrator allow");
        if (denied) CloseServiceHandle(denied);
        SC_HANDLE read = OpenServiceW(manager, name, SERVICE_QUERY_STATUS);
        check(read != nullptr, "query-status permission remains available after DACL update");
        if (read) CloseServiceHandle(read);
        check(DeleteService(service), "delete test service through its existing authorized handle");
        CloseServiceHandle(service);
        LocalFree(descriptor);
        check(!OpenServiceW(manager, name, SERVICE_QUERY_STATUS) && GetLastError() == 1060,
              "deleted test service is absent from the database");
    }
    if (manager) CloseServiceHandle(manager);
    if (state) RtlReleasePrivilege(state);
    check(GetTokenInformation(process, 3, after, sizeof(after), &m) && n == m && !memcmp(before, after, n),
          "released scope restores process privilege state");
    thread = nullptr;
    check(!OpenThreadToken(GetCurrentThread(), 8, TRUE, &thread) && GetLastError() == 1008,
          "released scope removes the temporary impersonation token");
    if (thread) CloseHandle(thread);
    if (process) CloseHandle(process);
    ULONG unavailable = 0xFFFF;
    state = nullptr;
    check(!NT_SUCCESS(RtlAcquirePrivilege(&unavailable, 1, 0, &state)), "unavailable privilege is refused");
    check(!OpenThreadToken(GetCurrentThread(), 8, TRUE, &thread) && GetLastError() == 1008,
          "failed privilege acquisition also restores thread identity");
    if (thread) CloseHandle(thread);
    check(!failures, "BATCH16 SERVICE SECURITY REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
