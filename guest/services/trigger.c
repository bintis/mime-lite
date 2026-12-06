/* Service starts requested through custom ETW providers in the UBPM real-time session (plus WNF mirror where used). */
#include "services.h"
#include <mime/ntapi.h>
#include <mime/ntrtl.h>

#define SERVICE_TRIGGER_TYPE_CUSTOM 20
#define SERVICE_TRIGGER_ACTION_SERVICE_START 1

typedef UINT64 TRACEHANDLE_;
#define INVALID_TRACE_ ((TRACEHANDLE_)-1)
#define EVENT_TRACE_REAL_TIME_MODE_ 0x100
#define PROCESS_TRACE_MODE_EVENT_RECORD_ 0x10000000
#define EVENT_ENABLE_PROPERTY_ENABLE_KEYWORD_0_ 0x40
#define UBPM_NAME L"UBPM"

typedef struct TRACE_PROPERTIES {
    ULONG WnodeSize, ProviderId;
    UINT64 HistoricalContext;
    INT64 TimeStamp;
    GUID Guid;
    ULONG ClientContext, Flags;
    ULONG BufferSize, MinimumBuffers, MaximumBuffers, MaximumFileSize, LogFileMode, FlushTimer, EnableFlags;
    LONG AgeLimit;
    ULONG NumberOfBuffers, FreeBuffers, EventsLost, BuffersWritten, LogBuffersLost, RealTimeBuffersLost;
    HANDLE LoggerThreadId;
    ULONG LogFileNameOffset, LoggerNameOffset;
} TRACE_PROPERTIES;

typedef struct TRACE_ENABLE {
    ULONG Version, EnableProperty, ControlFlags;
    GUID SourceId;
    void *Filters;
    ULONG FilterCount;
} TRACE_ENABLE;

typedef struct TRACE_LOGFILE {
    PWSTR LogFileName, LoggerName;
    INT64 CurrentTime;
    ULONG BuffersRead, ProcessTraceMode;
#ifdef _WIN64
    BYTE Middle[392];
#else
    BYTE Middle[376];
#endif
    void(WINAPI *EventRecordCallback)(void *record);
    ULONG IsKernelTrace;
    PVOID Context;
} TRACE_LOGFILE;

DECLSPEC_IMPORT ULONG WINAPI StartTraceW(TRACEHANDLE_ *handle, LPCWSTR name, TRACE_PROPERTIES *properties);
DECLSPEC_IMPORT ULONG WINAPI EnableTraceEx2(TRACEHANDLE_ handle, const GUID *provider, ULONG control, UCHAR level,
                                            ULONGLONG any, ULONGLONG all, ULONG timeout, TRACE_ENABLE *parameters);
DECLSPEC_IMPORT TRACEHANDLE_ WINAPI OpenTraceW(TRACE_LOGFILE *log);
DECLSPEC_IMPORT ULONG WINAPI ProcessTrace(TRACEHANDLE_ *handles, ULONG count, FILETIME *start, FILETIME *end);

static const struct {
    GUID Provider;
    WNF_STATE_NAME Name;
} g_wnf_triggers[] = {
    {{0xe46eead8, 0x0c54, 0x4489, {0x98, 0x98, 0x8f, 0xa7, 0x9d, 0x05, 0x9e, 0x0e}}, {{0xA3BC0875, 0x41940B3A}}},
};

typedef struct CUSTOM_TRIGGER {
    struct CUSTOM_TRIGGER *Next;
    WCHAR Service[SVC_NAME_MAX + 1];
    GUID Provider;
    PVOID Subscription;
} CUSTOM_TRIGGER;

static CUSTOM_TRIGGER *g_custom;

static void start_triggered_service(const WCHAR *name)
{
    EnterCriticalSection(&g_lock);
    SERVICE *service = DbFind(name);
    if (service && DbLoadRecord(service) && service->Status.dwCurrentState == SERVICE_STOPPED)
        RunStart(service, 0, nullptr, START_CLIENT);
    LeaveCriticalSection(&g_lock);
}

static NTSTATUS NTAPI wnf_trigger_fired(WNF_STATE_NAME name, WNF_CHANGE_STAMP stamp, PWNF_TYPE_ID type, PVOID context,
                                        const VOID *buffer, ULONG size)
{
    CUSTOM_TRIGGER *trigger = context;
    start_triggered_service(trigger->Service);
    return STATUS_SUCCESS;
}

static void WINAPI etw_trigger_event(void *record)
{
    const GUID *provider = (const GUID *)((BYTE *)record + 24);
    for (CUSTOM_TRIGGER *c = g_custom; c; c = c->Next)
        if (!memcmp(&c->Provider, provider, sizeof(GUID)))
            start_triggered_service(c->Service);
}

static DWORD WINAPI ubpm_reader(void *unused)
{
    TRACE_LOGFILE log;
    memset(&log, 0, sizeof(log));
    log.LoggerName = (PWSTR)UBPM_NAME;
    log.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD_ | EVENT_TRACE_REAL_TIME_MODE_;
    log.EventRecordCallback = etw_trigger_event;
    TRACEHANDLE_ handle = OpenTraceW(&log);
    if (handle == INVALID_TRACE_)
        return GetLastError();
    return ProcessTrace(&handle, 1, nullptr, nullptr);
}

static void start_ubpm_session(void)
{
    if (!g_custom)
        return;
    struct {
        TRACE_PROPERTIES Properties;
        WCHAR Name[16];
    } p;
    memset(&p, 0, sizeof(p));
    p.Properties.WnodeSize = sizeof(p);
    p.Properties.Flags = 0x00020000; /* WNODE_FLAG_TRACED_GUID */
    p.Properties.ClientContext = 1;
    p.Properties.BufferSize = 2;
    p.Properties.LogFileMode = EVENT_TRACE_REAL_TIME_MODE_;
    p.Properties.LoggerNameOffset = sizeof(TRACE_PROPERTIES);
    TRACEHANDLE_ session = 0;
    ULONG error = StartTraceW(&session, UBPM_NAME, &p.Properties);
    if (error) {
        SvcLog("triggers: UBPM session did not start: %lu", error);
        return;
    }
    TRACE_ENABLE parameters = {1, EVENT_ENABLE_PROPERTY_ENABLE_KEYWORD_0_, 0, {}, nullptr, 0};
    for (CUSTOM_TRIGGER *c = g_custom; c; c = c->Next)
        EnableTraceEx2(session, &c->Provider, 1, 255, ~0ull, 0, 0, &parameters);
    HANDLE thread = CreateThread(nullptr, 0, ubpm_reader, nullptr, 0, nullptr);
    if (thread)
        CloseHandle(thread);
}

static void add_custom_trigger(const WCHAR *service, const GUID *provider)
{
    for (CUSTOM_TRIGGER *c = g_custom; c; c = c->Next)
        if (!_wcsicmp(c->Service, service) && !memcmp(&c->Provider, provider, sizeof(GUID)))
            return;
    CUSTOM_TRIGGER *c = SvcAllocZero(sizeof(*c));
    if (!c)
        return;
    wcscpy(c->Service, service);
    c->Provider = *provider;
    c->Next = g_custom;
    g_custom = c;
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_wnf_triggers); i++) {
        if (!memcmp(&g_wnf_triggers[i].Provider, provider, sizeof(GUID))) {
            RtlSubscribeWnfStateChangeNotification(&c->Subscription, g_wnf_triggers[i].Name, 0xFFFFFFFF,
                                                   wnf_trigger_fired, c, nullptr, 0, 0);
            break;
        }
    }
}

static void read_service(HKEY services, const WCHAR *name)
{
    WCHAR path[SVC_NAME_MAX + 16];
    _snwprintf(path, RTL_NUMBER_OF(path), L"%ls\\TriggerInfo", name);
    HKEY triggers;
    if (RegOpenKeyExW(services, path, 0, KEY_READ, &triggers) != ERROR_SUCCESS)
        return;
    WCHAR entry[32];
    for (DWORD i = 0;; i++) {
        DWORD chars = RTL_NUMBER_OF(entry);
        LSTATUS status = RegEnumKeyExW(triggers, i, entry, &chars, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS)
            break;
        HKEY key;
        if (status || RegOpenKeyExW(triggers, entry, 0, KEY_READ, &key))
            continue;
        DWORD action = 0, type = 0, size = sizeof(GUID), value_type = 0;
        GUID provider;
        BOOL matches = DbReadDword(key, L"Action", &action) && action == SERVICE_TRIGGER_ACTION_SERVICE_START &&
                       DbReadDword(key, L"Type", &type) && type == SERVICE_TRIGGER_TYPE_CUSTOM &&
                       !RegQueryValueExW(key, L"GUID", nullptr, &value_type, (BYTE *)&provider, &size) &&
                       value_type == REG_BINARY && size == sizeof(provider);
        RegCloseKey(key);
        if (matches)
            add_custom_trigger(name, &provider);
    }
    RegCloseKey(triggers);
}

void TriggerStart(void)
{
    HKEY services;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services", 0, KEY_READ, &services))
        return;
    WCHAR name[SVC_NAME_MAX + 1];
    for (DWORD i = 0;; i++) {
        DWORD chars = RTL_NUMBER_OF(name);
        LSTATUS status = RegEnumKeyExW(services, i, name, &chars, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS)
            break;
        if (!status)
            read_service(services, name);
    }
    RegCloseKey(services);
    start_ubpm_session();
}
