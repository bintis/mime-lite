/*
 * sensapi.dll: System Event Notification Service connectivity queries.
 */
#include <mime/win32/winbase.h>

int _fltused = 0x9875;

#define NETWORK_ALIVE_LAN 0x00000001
#define NETWORK_ALIVE_WAN 0x00000002
#define NETWORK_ALIVE_AOL 0x00000004
#define NETWORK_ALIVE_INTERNET 0x00000008

typedef struct tagQOCINFO {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD dwInSpeed;
    DWORD dwOutSpeed;
} QOCINFO, *LPQOCINFO;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(instance);
    return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI IsNetworkAlive(LPDWORD flags)
{
    if (!flags) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *flags = NETWORK_ALIVE_LAN;
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI IsDestinationReachableW(LPCWSTR destination, LPQOCINFO qoc)
{
    if (!destination || !*destination) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (qoc) {
        if (qoc->dwSize < sizeof(QOCINFO)) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        qoc->dwFlags = NETWORK_ALIVE_LAN;
        qoc->dwInSpeed = 1000000000;
        qoc->dwOutSpeed = 1000000000;
    }
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

DECLSPEC_EXPORT BOOL WINAPI IsDestinationReachableA(LPCSTR destination, LPQOCINFO qoc)
{
    if (!destination || !*destination) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (qoc) {
        if (qoc->dwSize < sizeof(QOCINFO)) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }
        qoc->dwFlags = NETWORK_ALIVE_LAN;
        qoc->dwInSpeed = 1000000000;
        qoc->dwOutSpeed = 1000000000;
    }
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}
