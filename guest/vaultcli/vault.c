#define VAULT_CLIENT_ONLY
#include "vaultcli_private.h"
#include <mime/win32/rpc.h>
#include <mime/win32/winsvc.h>
#include "vaultsvc/vault.h"

#define SERVICE_QUERY_STATUS_ 0x4
#define SERVICE_START_ 0x10
#define SC_MANAGER_CONNECT_ 0x1

void *WINAPI MIDL_user_allocate(size_t size)
{
    return HeapAlloc(GetProcessHeap(), 0, size ? size : 1);
}

void WINAPI MIDL_user_free(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

/* the stub description names the rundown of the context handle, which only the service runs. */
void WINAPI VAULT_HANDLE_rundown(void *handle)
{
}

/* VaultStartService: the service is started and waited for ten seconds, its exit code when it stops. */
static DWORD start_service(void)
{
    SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT_);
    if (!manager)
        return GetLastError();
    SC_HANDLE service = OpenServiceW(manager, L"VaultSvc", SERVICE_QUERY_STATUS_ | SERVICE_START_);
    DWORD error = service ? 0 : GetLastError();
    if (service && !StartServiceW(service, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)
        error = GetLastError();
    for (int i = 0; service && !error && i < 20; i++) {
        SERVICE_STATUS status;
        if (!QueryServiceStatus(service, &status)) {
            error = GetLastError();
            break;
        }
        if (status.dwCurrentState == SERVICE_RUNNING)
            break;
        if (status.dwCurrentState == SERVICE_STOPPED) {
            error = status.dwWin32ExitCode;
            break;
        }
        Sleep(500);
        if (i == 19)
            error = ERROR_TIMEOUT;
    }
    if (service)
        CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return error;
}

/* Connect only through the validated local authority transport. */
static RPC_STATUS bind_service(RPC_BINDING_HANDLE *out)
{
    *out = nullptr;
    DWORD status = start_service();
    if (status)
        return status;
    RPC_WSTR text = nullptr;
    status = RpcStringBindingComposeW(nullptr, (RPC_WSTR)L"ncalrpc", nullptr, (RPC_WSTR)L"Vault", nullptr, &text);
    if (!status)
        status = RpcBindingFromStringBindingW(text, out);
    if (text)
        RpcStringFreeW(&text);
    return status;
}

static void unbind_service(RPC_BINDING_HANDLE *binding)
{
    if (*binding)
        RpcBindingFree(binding);
}

#define CALL(expression)                                                                                               \
    RPC_BINDING_HANDLE b;                                                                                              \
    DWORD error = bind_service(&b);                                                                                    \
    if (!b)                                                                                                            \
        return error;                                                                                                  \
    __try {                                                                                                            \
        error = expression;                                                                                            \
    }                                                                                                                  \
    __except (EXCEPTION_EXECUTE_HANDLER) {                                                                             \
        error = __exception_code();                                                                                    \
    }                                                                                                                  \
    unbind_service(&b)

DWORD WINAPI VaultOpenVault(GUID *VaultId, DWORD Flags, HANDLE *Vault)
{
    CALL(vault_VltOpenVault(b, VaultId, Flags, Vault));
    return error;
}

DWORD WINAPI VaultCloseVault(HANDLE *Vault)
{
    CALL(vault_VltCloseVault(b, Vault));
    return error;
}

DWORD WINAPI VaultAddItem(HANDLE Vault, VAULT_ITEM *Item, void *Reserved, HWND Parent, DWORD Flags)
{
    CALL(vault_VltAddItem(b, Vault, Item, (unsigned long)(ULONG_PTR)Reserved, (UINT_PTR)Parent, Flags));
    return error;
}

DWORD WINAPI VaultGetItem(HANDLE Vault, GUID *SchemaId, VAULT_ITEM_ELEMENT *Resource, VAULT_ITEM_ELEMENT *Identity,
                          VAULT_ITEM_ELEMENT *PackageSid, HWND Owner, DWORD Flags, VAULT_ITEM **Item)
{
    if (!Item || *Item)
        return ERROR_INVALID_PARAMETER;
    CALL(vault_VltGetItem(b, Vault, SchemaId, Resource, Identity, PackageSid, (UINT_PTR)Owner, Flags, Item));
    return error;
}

DWORD WINAPI VaultRemoveItem(HANDLE Vault, GUID *SchemaId, VAULT_ITEM_ELEMENT *Resource, VAULT_ITEM_ELEMENT *Identity,
                             VAULT_ITEM_ELEMENT *PackageSid, DWORD Flags)
{
    CALL(vault_VltRemoveItem(b, Vault, SchemaId, Resource, Identity, PackageSid, Flags));
    return error;
}

DWORD WINAPI VaultFindItems(HANDLE Vault, GUID *SchemaId, VAULT_ITEM_ELEMENT *Value, HWND Parent, DWORD Flags,
                            DWORD *Count, VAULT_ITEM **Items)
{
    if (!Count || !Items)
        return ERROR_INVALID_PARAMETER;
    VAULT_ITEM_ARRAY found = {};
    CALL(vault_VltFindItems(b, Vault, SchemaId, Value, (UINT_PTR)Parent, Flags, &found));
    if (!error) {
        *Count = found.ItemsCount;
        *Items = found.Items;
    }
    return error;
}

DWORD WINAPI VaultEnumerateItems(HANDLE Vault, DWORD Flags, DWORD *Count, VAULT_ITEM **Items)
{
    if (!Count || !Items)
        return ERROR_INVALID_PARAMETER;
    VAULT_ITEM_ARRAY found = {};
    CALL(vault_VltEnumerateItems(b, Vault, Flags, &found));
    if (!error) {
        *Count = found.ItemsCount;
        *Items = found.Items;
    }
    return error;
}

DWORD WINAPI VaultEnumerateVaults(DWORD Flags, DWORD *Count, GUID **Vaults)
{
    if (!Count || !Vaults)
        return ERROR_INVALID_PARAMETER;
    VAULT_ARRAY found = {};
    CALL(vault_VltEnumerateVaults(b, Flags, &found));
    if (!error) {
        *Count = found.VaultsCount;
        *Vaults = found.VaultGuids;
    }
    return error;
}

DWORD WINAPI VaultGetInformation(HANDLE Vault, DWORD Flags, VAULT_INFORMATION *Information)
{
    CALL(vault_VltGetInformation(b, Vault, Flags, Information));
    return error;
}

/* the calls on the types of a vault name it by its id, none for a null or invalid handle. */
static DWORD vault_id(HANDLE vault, GUID *id)
{
    memset(id, 0, sizeof(*id));
    if (!vault || vault == INVALID_HANDLE_VALUE)
        return 0;
    VAULT_INFORMATION info = {};
    info.Type = InfoVaultId;
    DWORD error = VaultGetInformation(vault, 0, &info);
    if (!error)
        *id = info.Value.VaultId;
    return error;
}

DWORD WINAPI VaultEnumerateItemTypes(HANDLE Vault, DWORD Flags, DWORD *Count, VAULT_ITEM_SCHEMA **Types)
{
    if (!Count || !Types)
        return ERROR_INVALID_PARAMETER;
    GUID id;
    DWORD failed = vault_id(Vault, &id);
    if (failed)
        return failed;
    VAULT_ITEM_SCHEMA_ARRAY found = {};
    CALL(vault_VltEnumerateItemTypes(b, &id, Flags, &found));
    if (!error) {
        *Count = found.SchemaCount;
        *Types = found.Schemas;
    }
    return error;
}

DWORD WINAPI VaultGetItemType(HANDLE Vault, GUID *SchemaId, DWORD Flags, VAULT_ITEM_SCHEMA **Type)
{
    if (!Type)
        return ERROR_INVALID_PARAMETER;
    VAULT_ITEM_SCHEMA_ARRAY found = {};
    CALL(vault_VltGetItemType(b, Vault, SchemaId, Flags, &found));
    if (!error)
        *Type = found.Schemas;
    return error;
}

DWORD WINAPI VaultCreateItemType(HANDLE Vault, VAULT_ITEM_SCHEMA *Schema, DWORD Flags)
{
    GUID id;
    DWORD failed = vault_id(Vault, &id);
    if (failed)
        return failed;
    CALL(vault_VltCreateItemType(b, &id, *Schema, Flags));
    return error;
}

DWORD WINAPI VaultDeleteItemType(HANDLE Vault, GUID *SchemaId, DWORD Flags)
{
    GUID id;
    DWORD failed = vault_id(Vault, &id);
    if (failed)
        return failed;
    CALL(vault_VltDeleteItemType(b, &id, SchemaId, Flags));
    return error;
}

void WINAPI VaultFree(void *Memory)
{
    if (!Memory)
        return;
    SIZE_T size = HeapSize(GetProcessHeap(), 0, Memory);
    if (size != (SIZE_T)-1)
        SecureZeroMemory(Memory, size);
    MIDL_user_free(Memory);
}

/* ------------------------------------------------------------------ the setting units of the settings sync */

DWORD WINAPI GetSettingUnits(const WCHAR *SyncContext, ULONG *Count, SETTING_UNIT **Units)
{
    if (SyncContext || !Count || !Units || *Units)
        return ERROR_INVALID_PARAMETER;
    SETTING_UNIT_ARRAY found = {};
    CALL(vault_VltEnumerateSettingUnits(b, 0, &found));
    if (!error) {
        *Count = found.ItemsCount;
        *Units = found.Items;
    }
    return error;
}

DWORD WINAPI GetSettingUnit(const WCHAR *SyncContext, const WCHAR *Id, SETTING_UNIT **Unit)
{
    if (SyncContext || !Id || !Unit || *Unit)
        return ERROR_INVALID_PARAMETER;
    CALL(vault_VltGetSettingUnit(b, (unsigned short *)Id, 0, Unit));
    return error;
}

DWORD WINAPI ApplySettingUnit(const WCHAR *SyncContext, SETTING_UNIT *Unit)
{
    if (SyncContext || !Unit)
        return ERROR_INVALID_PARAMETER;
    CALL(vault_VltApplySettingUnit(b, 0, Unit));
    return error;
}

DWORD WINAPI RemoveSettingUnit(const WCHAR *SyncContext, const WCHAR *Id)
{
    if (SyncContext || !Id)
        return ERROR_INVALID_PARAMETER;
    CALL(vault_VltRemoveSettingUnit(b, (unsigned short *)Id, 0));
    return error;
}

DWORD WINAPI TriggerSync(const WCHAR *SyncContext)
{
    if (SyncContext)
        return ERROR_INVALID_PARAMETER;
    CALL(vault_VltTriggerSync(b, 0));
    return error;
}

DWORD WINAPI GetSettingUnitInfo(const WCHAR *Id, WCHAR **Account, WCHAR **Provider, WCHAR **Authority, GUID *ProviderId)
{
    if (!Id || !Account || !Provider || !Authority || !ProviderId)
        return ERROR_INVALID_PARAMETER;
    *Account = *Provider = *Authority = nullptr;
    memset(ProviderId, 0, sizeof(*ProviderId));
    unsigned short *account = nullptr, *provider = nullptr, *authority = nullptr;
    CALL(vault_VltGetSettingUnitInfo(b, 0, (unsigned short *)Id, &account, &provider, &authority, ProviderId));
    if (error) {
        MIDL_user_free(account);
        MIDL_user_free(provider);
        MIDL_user_free(authority);
        memset(ProviderId, 0, sizeof(*ProviderId));
        return error;
    }
    *Account = (WCHAR *)account;
    *Provider = (WCHAR *)provider;
    *Authority = (WCHAR *)authority;
    return 0;
}

void WINAPI FreeSettingUnits(ULONG Count, SETTING_UNIT *Units)
{
    VaultFree(Units);
}
