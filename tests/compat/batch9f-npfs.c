#include <mime/ntapi.h>
#include <mime/win32/winbase.h>

#define FSCTL_PIPE_GET_CONNECTION_ATTRIBUTE 0x00110030
#define FILE_PIPE_DISCONNECTED_STATE 1
#define FILE_PIPE_CONNECTED_STATE 3

typedef struct PIPE_LOCAL_INFORMATION {
    ULONG Type, Configuration, MaximumInstances, CurrentInstances, InboundQuota;
    ULONG ReadDataAvailable, OutboundQuota, WriteQuotaAvailable, State, End;
} PIPE_LOCAL_INFORMATION;

static unsigned failures;

static void check(BOOL ok, const char *message)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(output, message, lstrlenA(message), nullptr, nullptr);
    WriteFile(output, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static ULONG state(HANDLE pipe)
{
    IO_STATUS_BLOCK status;
    PIPE_LOCAL_INFORMATION info;
    return NT_SUCCESS(NtQueryInformationFile(pipe, &status, &info, sizeof(info), FilePipeLocalInformation))
           ? info.State : 0;
}

static NTSTATUS attribute(HANDLE pipe, const char *name, ULONG size, ULONG *out, ULONG out_size)
{
    IO_STATUS_BLOCK status = {0};
    return NtFsControlFile(pipe, nullptr, nullptr, nullptr, &status, FSCTL_PIPE_GET_CONNECTION_ATTRIBUTE,
                          (void *)name, size, out, out_size);
}

void mainCRTStartup(void)
{
    static const WCHAR name[] = L"\\Device\\NamedPipe\\MimeBatch9PipeReservation";
    UNICODE_STRING path = {sizeof(name) - sizeof(WCHAR), sizeof(name), (PWSTR)name};
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &path, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    HANDLE reservation = nullptr;
    IO_STATUS_BLOCK status = {0};
    LARGE_INTEGER timeout;
    timeout.QuadPart = -1000000;
    NTSTATUS opened = NtCreateNamedPipeFile(&reservation, SYNCHRONIZE | FILE_READ_ATTRIBUTES, &attributes, &status,
                                          FILE_SHARE_READ | FILE_SHARE_WRITE, 2, 0, 0, 0, 0, 1, 1024, 1024, &timeout);
    check(NT_SUCCESS(opened) && reservation, "reserve a pipe name with no data access");
    if (reservation) {
        check(state(reservation) == FILE_PIPE_DISCONNECTED_STATE, "reservation is disconnected");
        HANDLE other = CreateFileW(L"\\\\.\\pipe\\MimeBatch9PipeReservation", GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        check(other == INVALID_HANDLE_VALUE, "client cannot attach to a reserved instance");
        if (other != INVALID_HANDLE_VALUE)
            CloseHandle(other);
        CloseHandle(reservation);
    }

    const WCHAR public_name[] = L"\\\\.\\pipe\\MimeBatch9PipeConnected";
    HANDLE pipe = CreateNamedPipeW(public_name, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_WAIT,
                                  1, 1024, 1024, 100, nullptr);
    check(pipe != INVALID_HANDLE_VALUE, "create a data-capable pipe");
    if (pipe != INVALID_HANDLE_VALUE) {
        HANDLE client = CreateFileW(public_name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        check(client != INVALID_HANDLE_VALUE && state(pipe) == FILE_PIPE_CONNECTED_STATE, "data-capable instance accepts client");
        if (client != INVALID_HANDLE_VALUE) {
            ULONG result = 0, own_session = 0;
            check(!attribute(pipe, "ClientProcessId", sizeof("ClientProcessId"), &result, sizeof(result)) &&
                  result == GetCurrentProcessId(), "client process attribute reflects connected end");
            check(ProcessIdToSessionId(GetCurrentProcessId(), &own_session) &&
                  !attribute(client, "ServerSessionId", sizeof("ServerSessionId"), &result, sizeof(result)) &&
                  result == own_session, "server session attribute reflects connected end");
            check(attribute(pipe, "ClientComputerName", sizeof("ClientComputerName"), &result, sizeof(result)) ==
                  (NTSTATUS)0xc0000225, "local pipe has no client computer name");
            check(attribute(pipe, "ClientProcessId", sizeof("ClientProcessId") - 1, &result, sizeof(result)) ==
                  (NTSTATUS)0xc000000d, "unterminated attribute is refused");
            check(attribute(pipe, "ClientProcessId", sizeof("ClientProcessId"), &result, 1) == (NTSTATUS)0xc0000023,
                  "short attribute output is refused");
            CloseHandle(client);
        }
        CloseHandle(pipe);
    }
    unsigned count = failures;
    check(!count, "BATCH9F NPFS REGRESSION PASS");
    ExitProcess(count != 0);
}
