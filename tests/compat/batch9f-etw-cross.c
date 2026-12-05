#include <mime/win32/winbase.h>
#include "support/batch9/etw-layout.h"

DECLSPEC_IMPORT ULONG WINAPI StartTraceW(ULONGLONG *, LPCWSTR, EVENT_TRACE_PROPERTIES_ *);
DECLSPEC_IMPORT ULONG WINAPI ControlTraceW(ULONGLONG, LPCWSTR, EVENT_TRACE_PROPERTIES_ *, ULONG);
DECLSPEC_IMPORT ULONG WINAPI EnableTraceEx2(ULONGLONG, const GUID *, ULONG, UCHAR, ULONGLONG, ULONGLONG, ULONG, void *);
DECLSPEC_IMPORT ULONGLONG WINAPI OpenTraceW(EVENT_TRACE_LOGFILEW_ *);
DECLSPEC_IMPORT ULONG WINAPI ProcessTrace(ULONGLONG *, ULONG, FILETIME *, FILETIME *);
DECLSPEC_IMPORT ULONG WINAPI CloseTrace(ULONGLONG);
DECLSPEC_IMPORT ULONG WINAPI EventRegister(const GUID *, void *, void *, ULONGLONG *);
DECLSPEC_IMPORT ULONG WINAPI EventUnregister(ULONGLONG);
DECLSPEC_IMPORT ULONG WINAPI EventWrite(ULONGLONG, const void *, ULONG, const void *);

static const GUID provider = {0x91dd92a1, 0x442e, 0x4d28, {0x9c,0xe7,0x1e,0x5f,0x09,0x68,0x0f,0xb0}};
static const WCHAR trace_name[] = L"MimeBatch9EtwCross";
static const ULONG marker = 0xabc09876;
static unsigned failures, allowed, zero_keyword, extra, unlisted, tracelogging;
static DWORD producer_id, deliveries;
static ULONGLONG consumer;

typedef struct EVENT_DESC {
    USHORT Id;
    BYTE Version, Channel, Level, Opcode;
    USHORT Task;
    ULONGLONG Keyword;
} EVENT_DESC;

typedef struct EVENT_DATA {
    ULONGLONG Address;
    ULONG Size, Reserved;
} EVENT_DATA;

typedef struct FILTER_DESC {
    ULONGLONG Pointer;
    ULONG Size, Type;
} FILTER_DESC;

typedef struct FILTER_PARAMETERS {
    ULONG Version, EnableProperty, ControlFlags;
    GUID SourceId;
    const FILTER_DESC *Descriptors;
    ULONG Count;
} FILTER_PARAMETERS;

typedef struct EVENT_ID_FILTER {
    BYTE In, Reserved;
    USHORT Count, Ids[3];
} EVENT_ID_FILTER;

typedef struct TRACE_PROPS {
    EVENT_TRACE_PROPERTIES_ Properties;
    WCHAR Name[128];
} TRACE_PROPS;

static void check(BOOL ok, const char *message)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(output, message, lstrlenA(message), nullptr, nullptr);
    WriteFile(output, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static void setup(TRACE_PROPS *trace)
{
    for (unsigned i = 0; i < sizeof(*trace); i++)
        ((volatile BYTE *)trace)[i] = 0;
    EVENT_TRACE_PROPERTIES_ *p = &trace->Properties;
    p->Wnode.BufferSize = sizeof(*trace);
    p->Wnode.Flags = 0x20000;
    p->Wnode.ClientContext = 2;
    p->BufferSize = 64;
    p->MinimumBuffers = 2;
    p->MaximumBuffers = 4;
    p->LogFileMode = 0x100;
    p->LoggerNameOffset = sizeof(*p);
}

static void produce(void)
{
    ULONGLONG reg = 0;
    if (EventRegister(&provider, nullptr, nullptr, &reg))
        ExitProcess(1);
    static const EVENT_DESC events[] = {
        {11, 0, 0, 4, 0, 0, 5}, /* accepted, matches any 0x4 and all 0x1 */
        {12, 0, 0, 4, 0, 0, 4}, /* rejected, lacks match-all bit */
        {13, 0, 0, 4, 0, 0, 1}, /* rejected, lacks match-any bit */
        {14, 0, 0, 6, 0, 0, 5}, /* rejected, above requested level */
        {15, 0, 0, 4, 0, 0, 0}, /* default zero keyword is accepted */
        {17, 0, 0, 4, 0, 0, 5}, /* dropped by include and exclude lists */
        {18, 0, 11, 4, 0, 0, 5}, /* TraceLogging channel bypasses event ID filter */
        {16, 0, 0, 4, 0, 0, 5}, /* end of stream */
    };
    EVENT_DATA data = {(ULONG_PTR)&marker, sizeof(marker), 0};
    ULONG error = 0;
    for (unsigned i = 0; i < ARRAYSIZE(events); i++)
        error |= EventWrite(reg, &events[i], 1, &data);
    error |= EventUnregister(reg);
    ExitProcess(error != 0);
}

static void WINAPI receive(EVENT_RECORD_ *record)
{
    deliveries++;
    if (record->ProcessId != producer_id || record->Flags != (sizeof(void *) == 8 ? 0x20 : 0x40) ||
        record->UserDataLength != sizeof(marker) || !record->UserData || *(ULONG *)record->UserData != marker)
        extra++;
    if (record->Id == 11)
        allowed++;
    else if (record->Id == 15)
        zero_keyword++;
    else if (record->Id == 17)
        unlisted++;
    else if (record->Id == 18)
        tracelogging++;
    else if (record->Id == 16)
        CloseTrace(consumer);
    else
        extra++;
}

static DWORD WINAPI watchdog(void *event)
{
    if (WaitForSingleObject(event, 5000) == WAIT_TIMEOUT)
        CloseTrace(consumer);
    return 0;
}

static BOOL run_producer(void)
{
    WCHAR path[1024], command[1060];
    DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (length < 8 || length >= ARRAYSIZE(path) - 1)
        return FALSE;
    WCHAR *arch = path + length - 8;
    lstrcpyW(arch, sizeof(void *) == 8 ? L"-x86.exe" : L"-x64.exe");
    command[0] = L'"';
    lstrcpyW(command + 1, path);
    lstrcatW(command, L"\" --produce");
    STARTUPINFOW si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(path, command, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
        return FALSE;
    producer_id = pi.dwProcessId;
    DWORD exit = 1;
    BOOL success = WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0 &&
                   GetExitCodeProcess(pi.hProcess, &exit) && !exit;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return success;
}

static void receive_batch(BOOL expect_unlisted)
{
    deliveries = allowed = zero_keyword = extra = unlisted = tracelogging = 0;
    EVENT_TRACE_LOGFILEW_ log;
    for (unsigned i = 0; i < sizeof(log); i++)
        ((volatile BYTE *)&log)[i] = 0;
    log.LoggerName = (LPWSTR)trace_name;
    log.ProcessTraceMode = 0x10000100;
    log.EventCallback = receive;
    consumer = OpenTraceW(&log);
    BOOL opened = consumer != (ULONGLONG)-1;
    check(opened, "create independent consumer");
    BOOL sent = opened && run_producer();
    check(sent, "opposite-bitness producer wrote events in a separate process");
    if (sent) {
        HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE timer = stop ? CreateThread(nullptr, 0, watchdog, stop, 0, nullptr) : nullptr;
        check(timer != nullptr, "start bounded consumer watchdog");
        if (timer) {
            ULONG status = ProcessTrace(&consumer, 1, nullptr, nullptr);
            SetEvent(stop);
            WaitForSingleObject(timer, INFINITE);
            CloseHandle(timer);
            check(status == 0 || status == 1223, "consume shared realtime session");
            check(deliveries == 4 + expect_unlisted && allowed == 1 && zero_keyword == 1 && !extra &&
                  unlisted == (unsigned)expect_unlisted && tracelogging == 1,
                  "opposite ABI, level, any/all, ID filter and TraceLogging bypass verified");
        }
        if (stop)
            CloseHandle(stop);
    }
    if (opened)
        CloseTrace(consumer);
}

void mainCRTStartup(void)
{
    LPCWSTR command = GetCommandLineW();
    int size = lstrlenW(command);
    if (size >= 10 && !lstrcmpW(command + size - 10, L" --produce"))
        produce();

    TRACE_PROPS trace;
    setup(&trace);
    ULONGLONG session = 0;
    BOOL started = StartTraceW(&session, trace_name, &trace.Properties) == ERROR_SUCCESS && session;
    check(started, "start realtime session");
    if (!started)
        ExitProcess(1);
    check(!EnableTraceEx2(session, &provider, 1, 5, 4, 1, 0, nullptr), "enable level, any and all filters");
    receive_batch(TRUE);
    EVENT_ID_FILTER filter = {TRUE, 0, 3, {11, 15, 16}};
    FILTER_DESC descriptor = {(ULONG_PTR)&filter, sizeof(EVENT_ID_FILTER), 0x80000200};
    FILTER_PARAMETERS parameters = {.Version = 2, .Descriptors = &descriptor, .Count = 1};
    descriptor.Size--;
    check(EnableTraceEx2(session, &provider, 1, 5, 4, 1, 0, &parameters) == ERROR_INVALID_PARAMETER,
          "truncated ID list rejected");
    descriptor.Size++;
    check(!EnableTraceEx2(session, &provider, 1, 5, 4, 1, 0, &parameters), "activate event ID include list");
    receive_batch(FALSE);
    descriptor.Pointer = 1;
    check(EnableTraceEx2(session, &provider, 1, 5, 4, 1, 0, &parameters) == ERROR_INVALID_PARAMETER,
          "unreadable ID list rejected without replacing prior settings");
    receive_batch(FALSE);
    descriptor.Pointer = (ULONG_PTR)&filter;
    filter.In = FALSE;
    filter.Count = 1;
    filter.Ids[0] = 17;
    descriptor.Size = 6;
    check(!EnableTraceEx2(session, &provider, 1, 5, 4, 1, 0, &parameters), "replace include with exclude list");
    receive_batch(FALSE);
    check(!EnableTraceEx2(session, &provider, 1, 5, 4, 1, 0, nullptr), "clear event ID filter on re-enable");
    receive_batch(TRUE);
    check(!ControlTraceW(session, trace_name, &trace.Properties, 1), "stop realtime session");
    unsigned count = failures;
    check(!count, "BATCH9F ETW CROSS REGRESSION PASS");
    ExitProcess(count != 0);
}
