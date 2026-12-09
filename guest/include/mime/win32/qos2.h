#ifndef MIME_QOS2_H
#define MIME_QOS2_H

#include <mime/win32/winsock2.h>

typedef struct _QOS_VERSION {
    USHORT MajorVersion;
    USHORT MinorVersion;
} QOS_VERSION, *PQOS_VERSION;

typedef ULONG QOS_FLOWID, *PQOS_FLOWID;
typedef enum _QOS_TRAFFIC_TYPE {
    QOSTrafficTypeBestEffort, QOSTrafficTypeBackground, QOSTrafficTypeExcellentEffort,
    QOSTrafficTypeAudioVideo, QOSTrafficTypeVoice, QOSTrafficTypeControl,
} QOS_TRAFFIC_TYPE;
typedef enum _QOS_SET_FLOW {
    QOSSetTrafficType, QOSSetOutgoingRate, QOSSetOutgoingDSCPValue,
} QOS_SET_FLOW;

BOOL WINAPI QOSCreateHandle(PQOS_VERSION version, PHANDLE handle);
BOOL WINAPI QOSCloseHandle(HANDLE handle);
BOOL WINAPI QOSAddSocketToFlow(HANDLE handle, SOCKET socket, PSOCKADDR destination,
                              QOS_TRAFFIC_TYPE type, DWORD flags, PQOS_FLOWID flow);
BOOL WINAPI QOSRemoveSocketFromFlow(HANDLE handle, SOCKET socket, QOS_FLOWID flow, DWORD flags);
BOOL WINAPI QOSSetFlow(HANDLE handle, QOS_FLOWID flow, QOS_SET_FLOW operation, ULONG size,
                       PVOID buffer, DWORD flags, LPOVERLAPPED overlapped);

#endif
