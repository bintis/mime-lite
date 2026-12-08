#include <mime/ntrtlsec.h>
#include <mime/win32/winbase.h>

typedef struct { DWORD DesiredAccess; PSID Self; PVOID Types; DWORD TypeCount; PVOID Arguments; } REQUEST;
typedef struct { DWORD Count; DWORD *Granted, *Audit, *Error; } REPLY;
DECLSPEC_IMPORT BOOL WINAPI AuthzInitializeResourceManager(DWORD, PVOID, PVOID, PVOID, PCWSTR, HANDLE *);
DECLSPEC_IMPORT BOOL WINAPI AuthzInitializeContextFromToken(DWORD, HANDLE, HANDLE, PLARGE_INTEGER, LUID, PVOID, HANDLE *);
DECLSPEC_IMPORT BOOL WINAPI AuthzInitializeContextFromSid(DWORD, PSID, HANDLE, PLARGE_INTEGER, LUID, PVOID, HANDLE *);
DECLSPEC_IMPORT BOOL WINAPI AuthzAccessCheck(DWORD, HANDLE, REQUEST *, HANDLE, PVOID, PVOID *, DWORD, REPLY *, HANDLE *);
DECLSPEC_IMPORT BOOL WINAPI AuthzCachedAccessCheck(DWORD, HANDLE, REQUEST *, HANDLE, REPLY *);
DECLSPEC_IMPORT BOOL WINAPI AuthzGetInformationFromContext(HANDLE, DWORD, DWORD, DWORD *, PVOID);
DECLSPEC_IMPORT BOOL WINAPI AuthzFreeContext(HANDLE);
DECLSPEC_IMPORT BOOL WINAPI AuthzFreeResourceManager(HANDLE);
DECLSPEC_IMPORT BOOL WINAPI AuthzFreeHandle(HANDLE);
DECLSPEC_IMPORT BOOL WINAPI OpenProcessToken(HANDLE, DWORD, HANDLE *);
DECLSPEC_IMPORT BOOL WINAPI GetTokenInformation(HANDLE, DWORD, PVOID, DWORD, DWORD *);
DECLSPEC_IMPORT BOOL WINAPI CreateRestrictedToken(HANDLE, DWORD, DWORD, SID_AND_ATTRIBUTES *, DWORD, PVOID,
                                                  DWORD, SID_AND_ATTRIBUTES *, HANDLE *);
DECLSPEC_IMPORT BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(PCWSTR, DWORD, PVOID *, DWORD *);
DECLSPEC_IMPORT BOOL WINAPI ConvertStringSidToSidW(PCWSTR, PSID *);
DECLSPEC_IMPORT BOOL WINAPI InitializeSecurityDescriptor(PVOID, DWORD);
DECLSPEC_IMPORT BOOL WINAPI SetSecurityDescriptorOwner(PVOID, PSID, BOOL);
DECLSPEC_IMPORT BOOL WINAPI SetSecurityDescriptorGroup(PVOID, PSID, BOOL);
DECLSPEC_IMPORT BOOL WINAPI SetSecurityDescriptorDacl(PVOID, BOOL, PVOID, BOOL);
DECLSPEC_IMPORT BOOL WINAPI GetSecurityDescriptorDacl(PVOID, BOOL *, PVOID *, BOOL *);

static unsigned failures;
static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, 0, 0);
    WriteFile(out, name, lstrlenA(name), 0, 0);
    WriteFile(out, "\r\n", 2, 0, 0);
    failures += !ok;
}
static PVOID sd(PCWSTR text)
{
    PVOID out = nullptr;
    check(ConvertStringSecurityDescriptorToSecurityDescriptorW(text, 1, &out, nullptr), "create descriptor fixture");
    return out;
}
static BOOL access(HANDLE context, PVOID descriptor, DWORD wanted, DWORD expected, DWORD error)
{
    REQUEST request = {.DesiredAccess = wanted};
    DWORD granted = 0xCC, result = 0xCC, audit = 0xCC;
    REPLY reply = {1, &granted, &audit, &result};
    return AuthzAccessCheck(0, context, &request, 0, descriptor, 0, 0, &reply, 0) &&
           granted == expected && result == error;
}
void mainCRTStartup(void)
{
    HANDLE token = nullptr, manager = nullptr, context = nullptr;
    LUID id = {0x12345678, 0xABCD};
    check(OpenProcessToken(GetCurrentProcess(), 8, &token), "open token with TOKEN_QUERY only");
    check(AuthzInitializeResourceManager(1, 0, 0, 0, L"Batch16", &manager), "initialize resource manager");
    check(AuthzInitializeContextFromToken(0, token, manager, 0, id, 0, &context),
          "query-only token initializes an independent authorization snapshot");
    BYTE user[256];
    DWORD needed = 0;
    check(GetTokenInformation(token, 1, user, sizeof(user), &needed), "read actual user SID");
    CloseHandle(token);
    PVOID allow = sd(L"O:SYG:SYD:(A;;0x3;;;WD)S:(AU;SAFA;0x3;;;WD)");
    PVOID deny = sd(L"O:SYG:SYD:(D;;0x2;;;WD)(A;;0x3;;;WD)");
    PVOID empty = sd(L"O:SYG:SYD:");
    check(context && access(context, allow, 3, 3, 0), "snapshot remains valid after closing source token");
    check(access(context, deny, 2, 0, 5), "explicit deny takes precedence over a later allow");
    check(access(context, empty, 1, 0, 5), "empty DACL denies specific access");
    check(access(context, deny, 0x02000000, 1, 0), "maximum allowed omits denied bits");
    check(access(context, allow, 0x01000000, 0, 1314), "security access requires an enabled security privilege");
    HANDLE base = nullptr, restricted = nullptr, filtered = nullptr;
    check(OpenProcessToken(GetCurrentProcess(), 0xF01FF, &base), "open source token for restricted-token fixtures");
    PSID everyone = nullptr, administrators = nullptr;
    ConvertStringSidToSidW(L"S-1-1-0", &everyone);
    ConvertStringSidToSidW(L"S-1-5-32-544", &administrators);
    SID_AND_ATTRIBUTES restriction = {everyone, 0}, disable = {administrators, 0};
    check(CreateRestrictedToken(base, 1, 0, nullptr, 0, nullptr, 1, &restriction, &restricted),
          "create a token with an actual restricting SID");
    HANDLE restricted_context = nullptr;
    check(restricted && AuthzInitializeContextFromToken(0, restricted, manager, 0, id, 0, &restricted_context) &&
          access(restricted_context, allow, 1, 1, 0), "restricted-token second pass preserves explicitly allowed access");
    PVOID admin_allow = sd(L"O:SYG:SYD:(A;;0x1;;;BA)");
    check(CreateRestrictedToken(base, 1, 1, &disable, 0, nullptr, 0, nullptr, &filtered),
          "create a deny-only Administrators group fixture");
    HANDLE filtered_context = nullptr;
    check(filtered && AuthzInitializeContextFromToken(0, filtered, manager, 0, id, 0, &filtered_context) &&
          access(filtered_context, admin_allow, 1, 0, 5), "deny-only groups never satisfy allow ACEs");
    if (filtered_context) AuthzFreeContext(filtered_context);
    if (restricted_context) AuthzFreeContext(restricted_context);
    if (filtered) CloseHandle(filtered);
    if (restricted) CloseHandle(restricted);
    if (base) CloseHandle(base);
    LocalFree(everyone); LocalFree(administrators); LocalFree(admin_allow);
    LUID output = {};
    needed = 0;
    check(!AuthzGetInformationFromContext(context, 7, 0, &needed, 0) && GetLastError() == 122 && needed == 8,
          "identifier query reports exact required size");
    check(AuthzGetInformationFromContext(context, 7, sizeof(output), &needed, &output) &&
              output.LowPart == id.LowPart && output.HighPart == id.HighPart,
          "identifier is preserved across the ABI");
    check(!AuthzGetInformationFromContext(context, 7, 1024, &needed, 0) && GetLastError() == 122,
          "NULL output with large capacity does not dereference NULL");
    needed = 0;
    AuthzGetInformationFromContext(context, 2, 0, &needed, 0);
    BYTE *groups = HeapAlloc(GetProcessHeap(), 0, needed);
    check(groups && AuthzGetInformationFromContext(context, 2, needed, &needed, groups), "query snapshot groups");
    if (groups) {
        struct { DWORD Count; SID_AND_ATTRIBUTES Groups[1]; } *g = (PVOID)groups;
        BOOL valid = TRUE;
        for (DWORD i = 0; i < g->Count; i++)
            valid &= (BYTE *)g->Groups[i].Sid >= groups && (BYTE *)g->Groups[i].Sid < groups + needed;
        check(valid, "returned group SID pointers are relocated into the caller buffer");
        HeapFree(GetProcessHeap(), 0, groups);
    }
    union { ULONGLONG align; BYTE data[64]; } absolute;
    PSID system = nullptr;
    ConvertStringSidToSidW(L"S-1-5-18", &system);
    BOOL present = FALSE, def = FALSE;
    PVOID acl = nullptr;
    GetSecurityDescriptorDacl(deny, &present, &acl, &def);
    InitializeSecurityDescriptor(absolute.data, 1);
    SetSecurityDescriptorOwner(absolute.data, system, FALSE);
    SetSecurityDescriptorGroup(absolute.data, system, FALSE);
    SetSecurityDescriptorDacl(absolute.data, TRUE, acl, FALSE);
    check(access(context, absolute.data, 1, 1, 0), "absolute descriptor layout works in this pointer width");
    SetSecurityDescriptorDacl(absolute.data, TRUE, nullptr, FALSE);
    check(access(context, absolute.data, 0x100, 0x100, 0), "NULL primary DACL grants requested specific rights");
    REQUEST request = {.DesiredAccess = 1};
    DWORD granted = 0, error = 0, audit = 0;
    REPLY reply = {1, &granted, &audit, &error};
    PVOID extra[1] = {allow};
    check(AuthzAccessCheck(0, context, &request, 0, empty, extra, 1, &reply, 0) && granted == 1 && !error,
          "optional DACLs are logically concatenated");
    check(audit == 1, "optional SACL participates in the audit decision");
    HANDLE cache = nullptr;
    check(AuthzAccessCheck(0, context, &request, 0, allow, 0, 0, &reply, &cache) && cache && audit == 1,
          "access check returns a real result cache and success-audit decision");
    check(AuthzFreeContext(context), "free context while a cached result retains its snapshot");
    request.DesiredAccess = 2;
    check(AuthzCachedAccessCheck(0, cache, &request, 0, &reply) && granted == 2 && !error,
          "cached access remains usable after context close");
    check(AuthzFreeHandle(cache), "free cached access handle");
    check(!AuthzFreeHandle(cache) && GetLastError() == 6, "double free rejects an expired cache handle");
    check(!AuthzFreeContext(context), "double free rejects an expired context handle");
    HANDLE sid_context = nullptr;
    check(AuthzInitializeContextFromSid(0, *(PSID *)user, manager, 0, id, 0, &sid_context),
          "self-hosted SAM resolves account groups for a SID context");
    if (sid_context) {
        DWORD privileges[8] = {0xCCCCCCCC};
        check(AuthzGetInformationFromContext(sid_context, 4, sizeof(privileges), &needed, privileges) && !privileges[0],
              "SID context does not borrow enabled process privileges");
        AuthzFreeContext(sid_context);
    }
    LocalFree(system);
    LocalFree(allow);
    LocalFree(deny);
    LocalFree(empty);
    check(AuthzFreeResourceManager(manager), "resource manager release");
    check(!AuthzFreeResourceManager(manager), "double free rejects an expired manager handle");
    check(!failures, "BATCH16 AUTHZ REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
