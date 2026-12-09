/* The qWAVE ABI is available, but there is no guest QoS provider. */
#include <mime/win32/qos2.h>

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, PVOID reserved)
{
    return TRUE;
}

BOOL WINAPI QOSCreateHandle(PQOS_VERSION version, PHANDLE handle)
{
    if (handle)
        *handle = nullptr;
    SetLastError(!handle || !version || version->MajorVersion != 1 || version->MinorVersion != 0
                     ? ERROR_INVALID_PARAMETER : ERROR_NOT_SUPPORTED);
    return FALSE;
}

BOOL WINAPI QOSCloseHandle(HANDLE handle)
{
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
}

BOOL WINAPI QOSAddSocketToFlow(HANDLE handle, SOCKET socket, PSOCKADDR destination,
                              QOS_TRAFFIC_TYPE type, DWORD flags, PQOS_FLOWID flow)
{
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
}

BOOL WINAPI QOSRemoveSocketFromFlow(HANDLE handle, SOCKET socket, QOS_FLOWID flow, DWORD flags)
{
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
}

BOOL WINAPI QOSSetFlow(HANDLE handle, QOS_FLOWID flow, QOS_SET_FLOW operation, ULONG size,
                       PVOID buffer, DWORD flags, LPOVERLAPPED overlapped)
{
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
}
