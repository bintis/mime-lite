/* Service starts requested through a WNF-backed custom trigger. */
#include "services.h"
#include <mime/ntapi.h>
#include <mime/ntrtl.h>

#define SERVICE_TRIGGER_TYPE_CUSTOM 20
#define SERVICE_TRIGGER_ACTION_SERVICE_START 1

static const GUID wer_provider = {0xe46eead8, 0x0c54, 0x4489, {0x98, 0x98, 0x8f, 0xa7, 0x9d, 0x05, 0x9e, 0x0e}};
static const WNF_STATE_NAME wer_start = {{0xA3BC0875, 0x41940B3A}};

typedef struct TRIGGER {
    WCHAR Service[SVC_NAME_MAX + 1];
    PVOID Subscription;
} TRIGGER;

static NTSTATUS NTAPI trigger_fired(WNF_STATE_NAME name, WNF_CHANGE_STAMP stamp, PWNF_TYPE_ID type, PVOID context,
                                    const VOID *buffer, ULONG size)
{
    TRIGGER *trigger = context;
    EnterCriticalSection(&g_lock);
    SERVICE *service = DbFind(trigger->Service);
    if (service && DbLoadRecord(service) && service->Status.dwCurrentState == SERVICE_STOPPED)
        RunStart(service, 0, nullptr, START_CLIENT);
    LeaveCriticalSection(&g_lock);
    return STATUS_SUCCESS;
}

static void read_service(HKEY services, const WCHAR *name)
{
    WCHAR path[SVC_NAME_MAX + 16];
    _snwprintf(path, RTL_NUMBER_OF(path), L"%ls\\TriggerInfo", name);
    HKEY triggers;
    if (RegOpenKeyExW(services, path, 0, KEY_READ, &triggers) != ERROR_SUCCESS)
        return;
    WCHAR entry[32];
    for (DWORD i = 0; ; i++) {
        DWORD chars = RTL_NUMBER_OF(entry);
        LSTATUS status = RegEnumKeyExW(triggers, i, entry, &chars, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS)
            break;
        HKEY key;
        if (status || RegOpenKeyExW(triggers, entry, 0, KEY_READ, &key))
            continue;
        DWORD action, type, size = sizeof(GUID), value_type = 0;
        GUID provider;
        BOOL matches = DbReadDword(key, L"Action", &action) && action == SERVICE_TRIGGER_ACTION_SERVICE_START &&
                       DbReadDword(key, L"Type", &type) && type == SERVICE_TRIGGER_TYPE_CUSTOM &&
                       !RegQueryValueExW(key, L"GUID", nullptr, &value_type, (BYTE *)&provider, &size) &&
                       value_type == REG_BINARY && size == sizeof(provider) && !memcmp(&provider, &wer_provider, sizeof(provider));
        RegCloseKey(key);
        if (!matches)
            continue;
        TRIGGER *trigger = SvcAllocZero(sizeof(*trigger));
        if (trigger) {
            wcscpy(trigger->Service, name);
            if (!NT_SUCCESS(RtlSubscribeWnfStateChangeNotification(&trigger->Subscription, wer_start, 0xFFFFFFFF,
                                                                   trigger_fired, trigger, nullptr, 0, 0)))
                SvcFree(trigger);
        }
        break;
    }
    RegCloseKey(triggers);
}

void TriggerStart(void)
{
    HKEY services;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services", 0, KEY_READ, &services))
        return;
    WCHAR name[SVC_NAME_MAX + 1];
    for (DWORD i = 0; ; i++) {
        DWORD chars = RTL_NUMBER_OF(name);
        LSTATUS status = RegEnumKeyExW(services, i, name, &chars, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS)
            break;
        if (!status)
            read_service(services, name);
    }
    RegCloseKey(services);
}
