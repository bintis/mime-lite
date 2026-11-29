#include <mime/win32/iphlpapi.h>
#include <mime/win32/shellapi.h>
#include <mime/win32/wlanapi.h>

static unsigned failures;
static void check(BOOL ok, const char *label)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, label, lstrlenA(label), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

#define LOAD(name) typeof(name) *p##name = (void *)GetProcAddress(dll, #name)

void mainCRTStartup(void)
{
    int argc;
    WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv)
        ExitProcess(2);
    HMODULE dll = LoadLibraryW(argc == 2 ? argv[1] : L"wlanapi.dll");
    LocalFree(argv);
    if (!dll)
        ExitProcess(2);
    LOAD(WlanOpenHandle);
    LOAD(WlanCloseHandle);
    LOAD(WlanEnumInterfaces);
    LOAD(WlanQueryInterface);
    LOAD(WlanFreeMemory);
    if (!pWlanOpenHandle || !pWlanCloseHandle || !pWlanEnumInterfaces || !pWlanQueryInterface || !pWlanFreeMemory)
        ExitProcess(2);
    DWORD version = 0;
    HANDLE client = nullptr;
    DWORD status = pWlanOpenHandle(2, nullptr, &version, &client);
    check(status == ERROR_SUCCESS && client && version == 2, "open WLAN client version 2");
    if (status || !client)
        ExitProcess(status == ERROR_SERVICE_NOT_ACTIVE ? 3 : 1);

    WLAN_INTERFACE_INFO_LIST *list = nullptr;
    MIB_IF_TABLE2 *links = nullptr;
    DWORD wlan_status = pWlanEnumInterfaces(client, nullptr, &list);
    DWORD ip_status = GetIfTable2(&links);
    check(!wlan_status && list && !ip_status && links, "enumerate links in WLAN and IP Helper");
    if (list && links) {
        DWORD expected = 0;
        for (DWORD j = 0; j < links->NumEntries; ++j)
            expected += links->Table[j].Type == IF_TYPE_IEEE80211;
        BOOL matches = list->dwNumberOfItems == expected;
        for (DWORD i = 0; i < list->dwNumberOfItems && matches; ++i) {
            WLAN_INTERFACE_INFO *entry = &list->InterfaceInfo[i];
            NET_LUID luid;
            matches = !ConvertInterfaceGuidToLuid(&entry->InterfaceGuid, &luid) && luid.Info.IfType == IF_TYPE_IEEE80211;
            DWORD size = 0;
            PVOID state = nullptr;
            WLAN_OPCODE_VALUE_TYPE type = wlan_opcode_value_type_invalid;
            check(!pWlanQueryInterface(client, &entry->InterfaceGuid, wlan_intf_opcode_interface_state, nullptr,
                                       &size, &state, &type) && state && size == sizeof(WLAN_INTERFACE_STATE) &&
                      *(const WLAN_INTERFACE_STATE *)state == entry->isState && type == wlan_opcode_value_type_query_only,
                  "query state matches the enumerated interface");
            if (entry->isState == wlan_interface_state_connected)
                check(TRUE, "actual Wi-Fi link is connected");
            pWlanFreeMemory(state);
            size = 1;
            state = (PVOID)1;
            check(pWlanQueryInterface(client, &entry->InterfaceGuid, wlan_intf_opcode_current_connection, nullptr,
                                      &size, &state, nullptr) == ERROR_ACCESS_DENIED && !size && !state,
                  "no precise-location metadata without a grant");
        }
        check(matches, "WLAN entries are exactly the real wireless adapters");
    }
    pWlanFreeMemory(list);
    if (links)
        FreeMibTable(links);
    GUID unknown = {};
    PVOID result = (PVOID)1;
    DWORD size = 1;
    check(pWlanQueryInterface(client, &unknown, wlan_intf_opcode_interface_state, nullptr, &size, &result,
                              nullptr) == ERROR_NOT_FOUND && !size && !result, "unknown interface fails");
    check(pWlanCloseHandle(client, nullptr) == ERROR_SUCCESS, "close WLAN client");
    list = (PVOID)1;
    check(pWlanEnumInterfaces(client, nullptr, &list) == ERROR_INVALID_HANDLE && !list &&
              pWlanCloseHandle(client, nullptr) == ERROR_INVALID_HANDLE, "closed client cannot be reused");
    check(!failures, "WLAN INTERFACE REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
