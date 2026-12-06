/*
 * the service side of the running object table hint table. rpcss creates Global\RotHintTable with the 251 bytes every
 * program opens for reading, and applies the registrations clients write to Global\RotHintRequests. a registration is
 * accepted only with the process creation time of its writer and the index its comparison key hashes to, so a dead
 * process, a stale slot or a wrong index cannot set a hint.
 */
#include <mime/rpcss_hints.h>

WINBASEAPI BOOL WINAPI ConvertStringSecurityDescriptorToSecurityDescriptorW(LPCWSTR text, DWORD revision,
                                                                            PSECURITY_DESCRIPTOR *sd, PULONG size);

static HANDLE g_hint_mapping, g_requests_mapping, g_wake;
static BYTE *g_hints;
static RP_HINT_REQUESTS *g_requests;
static volatile LONG g_started;

static PSECURITY_DESCRIPTOR make_descriptor(LPCWSTR text)
{
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(text, 1, &sd, nullptr))
        return nullptr;
    return sd;
}

static HANDLE open_section(const WCHAR *name, ULONG size, LPCWSTR text)
{
    PSECURITY_DESCRIPTOR sd = make_descriptor(text);
    SECURITY_ATTRIBUTES attributes = {sizeof(attributes), sd, FALSE};
    HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &attributes, PAGE_READWRITE, 0, size, name);
    if (!mapping)
        mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
    if (sd)
        LocalFree(sd);
    return mapping;
}

static HANDLE open_wake(void)
{
    static const WCHAR text[] = L"D:(A;;0x1F01FF;;;SY)(A;;0x1F01FF;;;NS)(A;;0x00100002;;;WD)"
                                L"(A;;0x00100002;;;AC)(A;;0x00100002;;;BU)";
    PSECURITY_DESCRIPTOR sd = make_descriptor(text);
    SECURITY_ATTRIBUTES attributes = {sizeof(attributes), sd, FALSE};
    HANDLE event = CreateEventW(&attributes, TRUE, FALSE, L"Global\\RotHintWake");
    if (!event)
        event = OpenEventW(0x00100002, FALSE, L"Global\\RotHintWake");
    if (sd)
        LocalFree(sd);
    return event;
}

static BOOL process_matches(DWORD pid, ULONG64 created)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return GetLastError() == ERROR_ACCESS_DENIED && created;
    FILETIME creation, exit, kernel, user;
    BOOL ok = GetProcessTimes(process, &creation, &exit, &kernel, &user);
    ULONG64 value = ((ULONG64)creation.dwHighDateTime << 32) | creation.dwLowDateTime;
    CloseHandle(process);
    return ok && value && value == created;
}

static BOOL key_terminated(const WCHAR *key)
{
    for (ULONG i = 0; i < RP_HINT_KEY_CHARS; i++)
        if (!key[i])
            return i != 0;
    return FALSE;
}

static BOOL accept(RP_HINT_SLOT *slot)
{
    if (slot->Index >= RP_HINT_BYTES)
        return FALSE;
    if (!key_terminated(slot->Key))
        return FALSE;
    if (RpHintOf(slot->Key) != slot->Index)
        return FALSE;
    return process_matches(slot->Pid, slot->Created);
}

static DWORD WINAPI hint_thread(void *unused)
{
    for (;;) {
        /* polling makes a lost wake harmless; the event only shortens the handoff. */
        WaitForSingleObject(g_wake, 10);
        ULONGLONG now = GetTickCount64();
        for (ULONG i = 0; i < RP_HINT_SLOTS; i++) {
            RP_HINT_SLOT *slot = &g_requests->Slots[i];
            ULONG state = slot->State;
            if (state == RP_HINT_READY &&
                InterlockedCompareExchange((LONG volatile *)&slot->State, RP_HINT_SERVING, RP_HINT_READY) ==
                    RP_HINT_READY) {
                if (accept(slot)) {
                    g_hints[slot->Index] = 1;
                    InterlockedExchange((LONG volatile *)&slot->State, RP_HINT_DONE);
                } else {
                    InterlockedExchange((LONG volatile *)&slot->State, RP_HINT_REFUSED);
                }
            } else if ((state == RP_HINT_CLAIMED || state == RP_HINT_SERVING) && slot->Tick &&
                       now - slot->Tick > 5000) {
                InterlockedExchange((LONG volatile *)&slot->State, RP_HINT_FREE);
            }
        }
        /* a request that arrives between the last inspection and this reset is picked up by the next poll. */
        ResetEvent(g_wake);
    }
    return 0;
}

void RpStartHintService(void)
{
    if (InterlockedCompareExchange(&g_started, 1, 0))
        return;
    static const WCHAR hint_text[] = L"D:(A;;0x1F01FF;;;SY)(A;;0x1F01FF;;;NS)(A;;0x0004;;;WD)"
                                     L"(A;;0x0004;;;AC)(A;;0x0004;;;BU)";
    static const WCHAR requests_text[] = L"D:(A;;0x1F01FF;;;SY)(A;;0x1F01FF;;;NS)(A;;0x0006;;;WD)"
                                         L"(A;;0x0006;;;AC)(A;;0x0006;;;BU)";
    g_hint_mapping = open_section(L"Global\\RotHintTable", RP_HINT_BYTES, hint_text);
    g_requests_mapping = open_section(L"Global\\RotHintRequests", sizeof(RP_HINT_REQUESTS), requests_text);
    g_wake = open_wake();
    if (!g_hint_mapping || !g_requests_mapping || !g_wake)
        return;
    g_hints = MapViewOfFile(g_hint_mapping, FILE_MAP_WRITE, 0, 0, RP_HINT_BYTES);
    g_requests = MapViewOfFile(g_requests_mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(RP_HINT_REQUESTS));
    if (!g_hints || !g_requests)
        return;
    HANDLE init = CreateMutexW(nullptr, FALSE, L"Global\\RotHintInit");
    if (init)
        WaitForSingleObject(init, INFINITE);
    if (g_requests->Magic != RP_HINT_MAGIC) {
        memset(g_hints, 0, RP_HINT_BYTES);
        memset(g_requests, 0, sizeof(*g_requests));
        g_requests->Magic = RP_HINT_MAGIC;
        g_requests->Version = RP_HINT_VERSION;
    }
    if (init) {
        ReleaseMutex(init);
        CloseHandle(init);
    }
    CreateThread(nullptr, 0, hint_thread, nullptr, 0, nullptr);
}
