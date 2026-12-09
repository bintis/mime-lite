#ifndef MIME_WIN32_WLANAPI_H
#define MIME_WIN32_WLANAPI_H

#include <mime/win32/winbase.h>

#define WLAN_MAX_NAME_LENGTH 256

typedef enum WLAN_INTERFACE_STATE {
    wlan_interface_state_not_ready = 0,
    wlan_interface_state_connected,
    wlan_interface_state_ad_hoc_network_formed,
    wlan_interface_state_disconnecting,
    wlan_interface_state_disconnected,
    wlan_interface_state_associating,
    wlan_interface_state_discovering,
    wlan_interface_state_authenticating,
} WLAN_INTERFACE_STATE;

typedef struct WLAN_INTERFACE_INFO {
    GUID InterfaceGuid;
    WCHAR strInterfaceDescription[WLAN_MAX_NAME_LENGTH];
    WLAN_INTERFACE_STATE isState;
} WLAN_INTERFACE_INFO;

typedef struct WLAN_INTERFACE_INFO_LIST {
    DWORD dwNumberOfItems;
    DWORD dwIndex;
    WLAN_INTERFACE_INFO InterfaceInfo[1];
} WLAN_INTERFACE_INFO_LIST;

typedef enum WLAN_OPCODE_VALUE_TYPE {
    wlan_opcode_value_type_query_only = 0,
    wlan_opcode_value_type_set_by_group_policy,
    wlan_opcode_value_type_set_by_user,
    wlan_opcode_value_type_invalid,
} WLAN_OPCODE_VALUE_TYPE;

#define wlan_intf_opcode_interface_state 6
#define wlan_intf_opcode_current_connection 7
#define WLAN_NOTIFICATION_SOURCE_NONE 0
#define WLAN_NOTIFICATION_SOURCE_MSM 0x10

#ifndef WLANAPI_LINKAGE
#define WLANAPI_LINKAGE DECLSPEC_IMPORT
#endif
WLANAPI_LINKAGE DWORD WINAPI WlanOpenHandle(DWORD client_version, PVOID reserved, PDWORD negotiated, PHANDLE client);
WLANAPI_LINKAGE DWORD WINAPI WlanCloseHandle(HANDLE client, PVOID reserved);
WLANAPI_LINKAGE PVOID WINAPI WlanAllocateMemory(DWORD size);
WLANAPI_LINKAGE VOID WINAPI WlanFreeMemory(PVOID memory);
WLANAPI_LINKAGE DWORD WINAPI WlanEnumInterfaces(HANDLE client, PVOID reserved, WLAN_INTERFACE_INFO_LIST **list);
WLANAPI_LINKAGE DWORD WINAPI WlanQueryInterface(HANDLE client, const GUID *interface_guid, DWORD op_code, PVOID reserved,
                                               PDWORD size, PVOID *data, WLAN_OPCODE_VALUE_TYPE *value_type);

#endif
