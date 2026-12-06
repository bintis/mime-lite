/*
 * what programs ask of the rpcss hint table. the service owns the table; this side maps it for reading and submits a
 * registration through the request section. the class id of an out of process runtime class is derived from the class
 * name, and the activation property that names it is read with the layout combase pickles into a DCOM activation.
 */
#include "orpc.h"
#include <mime/rpcss_hints.h>

static SRWLOCK g_hint_lock = SRWLOCK_INIT;
static HANDLE g_hint_mapping, g_request_mapping, g_wake;
static BYTE *g_hints;
static RP_HINT_REQUESTS *g_requests;
static BOOL g_hint_attached;

static ULONG64 process_created(DWORD pid)
{
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return 0;
    FILETIME creation, exit, kernel, user;
    ULONG64 value = GetProcessTimes(process, &creation, &exit, &kernel, &user)
                        ? ((ULONG64)creation.dwHighDateTime << 32) | creation.dwLowDateTime
                        : 0;
    CloseHandle(process);
    return value;
}

static BOOL hint_attach(void)
{
    if (g_hint_attached)
        return TRUE;
    AcquireSRWLockExclusive(&g_hint_lock);
    if (!g_hint_attached) {
        if (g_hints) {
            UnmapViewOfFile(g_hints);
            g_hints = nullptr;
        }
        if (g_requests) {
            UnmapViewOfFile(g_requests);
            g_requests = nullptr;
        }
        if (g_hint_mapping) {
            CloseHandle(g_hint_mapping);
            g_hint_mapping = nullptr;
        }
        if (g_request_mapping) {
            CloseHandle(g_request_mapping);
            g_request_mapping = nullptr;
        }
        if (g_wake) {
            CloseHandle(g_wake);
            g_wake = nullptr;
        }
        g_hint_mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Global\\RotHintTable");
        g_request_mapping = OpenFileMappingW(FILE_MAP_WRITE, FALSE, L"Global\\RotHintRequests");
        g_wake = OpenEventW(0x00100002, FALSE, L"Global\\RotHintWake");
        if (g_hint_mapping)
            g_hints = MapViewOfFile(g_hint_mapping, FILE_MAP_READ, 0, 0, RP_HINT_BYTES);
        if (g_request_mapping)
            g_requests = MapViewOfFile(g_request_mapping, FILE_MAP_WRITE, 0, 0, sizeof(RP_HINT_REQUESTS));
        if (g_hints && g_requests && g_wake && g_requests->Magic == RP_HINT_MAGIC)
            g_hint_attached = TRUE;
    }
    ReleaseSRWLockExclusive(&g_hint_lock);
    return g_hint_attached;
}

/* -1 when the service has no table, else the byte of the moniker's comparison key. */
int OrpcRotHintState(const WCHAR *key)
{
    if (!hint_attach())
        return -1;
    return g_hints[RpHintOf(key)];
}

/* sets the byte of the key, waiting for rpcss to accept the registration. */
HRESULT OrpcRotHintPublish(const WCHAR *key)
{
    if (!key || !key[0])
        return E_INVALIDARG;
    SIZE_T length = wcslen(key);
    if (length >= RP_HINT_KEY_CHARS)
        return E_INVALIDARG;
    ULONGLONG deadline = GetTickCount64() + 1000;
    while (!hint_attach() && GetTickCount64() < deadline)
        Sleep(5);
    if (!hint_attach())
        return E_UNEXPECTED;
    RP_HINT_SLOT *slot = nullptr;
    for (ULONG i = 0; i < RP_HINT_SLOTS && !slot; i++) {
        LONG previous = InterlockedCompareExchange((LONG volatile *)&g_requests->Slots[i].State, RP_HINT_CLAIMED,
                                                   RP_HINT_FREE);
        if (previous == RP_HINT_FREE)
            slot = &g_requests->Slots[i];
    }
    if (!slot)
        return HRESULT_FROM_WIN32(ERROR_BUSY);
    slot->Index = RpHintOf(key);
    slot->Pid = GetCurrentProcessId();
    slot->Created = process_created(slot->Pid);
    slot->Tick = GetTickCount64();
    memcpy(slot->Key, key, (length + 1) * sizeof(WCHAR));
    MemoryBarrier();
    InterlockedExchange((LONG volatile *)&slot->State, RP_HINT_READY);
    SetEvent(g_wake);
    for (ULONG waited = 0; waited < 2000; waited++) {
        ULONG state = slot->State;
        if (state == RP_HINT_DONE) {
            InterlockedExchange((LONG volatile *)&slot->State, RP_HINT_FREE);
            return S_OK;
        }
        if (state == RP_HINT_REFUSED) {
            InterlockedExchange((LONG volatile *)&slot->State, RP_HINT_FREE);
            return E_ACCESSDENIED;
        }
        Sleep(1);
    }
    InterlockedExchange((LONG volatile *)&slot->State, RP_HINT_FREE);
    return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
}

/* ------------------------------------------------------------------ out of process runtime classes */

/*
 * the class id of a runtime class served by another process. it is a hash of the class name, so the server and every
 * client name the same class table entry without a registry write that either could forge. the bytes of a guid have no
 * invalid value and the reserved version nibble is not part of the comparison.
 */
void WINAPI OrpcRuntimeClassClsid(const WCHAR *name, CLSID *clsid)
{
    static const char salt[] = "mime.windows.runtime.activation.v1";
    ULONG64 low = 14695981039346656037ull, high = 0x9E3779B97F4A7C15ull;
    for (SIZE_T i = 0; i < sizeof(salt) - 1; i++) {
        low = (low ^ (BYTE)salt[i]) * 1099511628211ull;
        high = (high ^ (BYTE)salt[i]) * 0xC2B2AE3D27D4EB4Full;
    }
    const BYTE *bytes = (const BYTE *)name;
    for (SIZE_T i = 0; i < wcslen(name) * sizeof(WCHAR); i++) {
        low = (low ^ bytes[i]) * 1099511628211ull;
        high = (high ^ bytes[i]) * 0xC2B2AE3D27D4EB4Full;
    }
    memcpy(clsid, &low, sizeof(low));
    memcpy((BYTE *)clsid + sizeof(low), &high, sizeof(high));
}

/*
 * the activatable class id in a ComWinRTActivationPropertiesData of combase 26300. a type pickled value has the 64 byte
 * flat part whose first field is the user marshal marker, then the deferred data, the HSTRING user marshal magic, its
 * size in bytes, and the characters. every offset and size is bounded before it is used.
 */
#define USER_MARSHAL_MARKER 0x72657355
#define HSTRING_WIRE_MAGIC 0x50746457
#define RUNTIME_FLAT_BYTES 64

HRESULT WINAPI OrpcRuntimeClassFromProperties(const BYTE *data, ULONG size, CLSID *clsid)
{
    if (!data || !clsid || size < RUNTIME_FLAT_BYTES + 8)
        return E_INVALIDARG;
    ULONG marker, magic, bytes;
    memcpy(&marker, data, sizeof(marker));
    memcpy(&magic, data + RUNTIME_FLAT_BYTES, sizeof(magic));
    memcpy(&bytes, data + RUNTIME_FLAT_BYTES + 4, sizeof(bytes));
    if (marker != USER_MARSHAL_MARKER || magic != HSTRING_WIRE_MAGIC || !bytes || (bytes & 1) ||
        bytes / 2 >= 256 || bytes > size - RUNTIME_FLAT_BYTES - 8)
        return E_INVALIDARG;
    WCHAR name[256];
    memcpy(name, data + RUNTIME_FLAT_BYTES + 8, bytes);
    name[bytes / 2] = 0;
    for (ULONG i = 0; i < bytes / 2; i++)
        if (!name[i])
            return E_INVALIDARG;
    OrpcRuntimeClassClsid(name, clsid);
    return S_OK;
}
