#include <mime/win32/vault.h>

static unsigned failures;

static const GUID web_vault = {0x4BF4C442, 0x9B8A, 0x41A0, {0xB3, 0x80, 0xDD, 0x4A, 0x70, 0x4D, 0xDB, 0x28}};
static const GUID web_schema = {0x3CCD5499, 0x87A8, 0x4B10, {0xA2, 0x15, 0x60, 0x88, 0x88, 0xDD, 0x3B, 0x55}};

static void check(BOOL ok, const char *message)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(output, message, lstrlenA(message), nullptr, nullptr);
    WriteFile(output, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static VAULT_ITEM_ELEMENT element(VAULT_SCHEMA_ELEMENT_ID id, WCHAR *text)
{
    VAULT_ITEM_ELEMENT value = {};
    value.SchemaElementId = id;
    value.ItemValue.Type = ElementType_String;
    value.ItemValue.Value.String = text;
    return value;
}

static void remove_previous(VAULT_HANDLE vault)
{
    WCHAR resource[] = L"mime-batch9c-vault-api", identity[] = L"api-user";
    VAULT_ITEM_ELEMENT r = element(ElementId_Resource, resource), u = element(ElementId_Identity, identity);
    VaultRemoveItem(vault, &web_schema, &r, &u, nullptr, 0);
}

void mainCRTStartup(void)
{
    VAULT_HANDLE vault = nullptr;
    DWORD opened = VaultOpenVault((GUID *)&web_vault, 0, &vault);
    if (opened) { char text[64]; int n = _snprintf(text, sizeof(text), "open error=%lu\r\n", opened); WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, n, nullptr, nullptr); }
    check(opened == ERROR_SUCCESS && vault, "open the web vault");
    if (!vault) {
        check(!failures, "BATCH9C VAULT API REGRESSION PASS");
        ExitProcess(failures ? 1 : 0);
    }
    VAULT_INFORMATION info = {.Type = InfoVaultId};
    check(VaultGetInformation(vault, 0, &info) == ERROR_SUCCESS && info.Type == InfoVaultId &&
              !memcmp(&info.Value.VaultId, &web_vault, sizeof(GUID)),
          "vault information reports its id");

    DWORD count = 0;
    GUID *vaults = nullptr;
    check(VaultEnumerateVaults(0, &count, &vaults) == ERROR_SUCCESS && count >= 1 && vaults &&
              !memcmp(vaults, &web_vault, sizeof(GUID)),
          "enumerate vaults returns the web vault");
    VaultFree(vaults);

    VAULT_ITEM_SCHEMA *schema = nullptr;
    check(VaultEnumerateItemTypes(vault, 0, &count, &schema) == ERROR_SUCCESS,
          "enumerate materialized item schemas");
    VaultFree(schema);
    schema = nullptr;
    check(VaultGetItemType(vault, &web_schema, 0, &schema) == ERROR_SUCCESS && schema,
          "get the web password schema by id");
    VaultFree(schema);
    ULONG units = 1;
    SETTING_UNIT *setting_units = nullptr;
    check(GetSettingUnits(nullptr, &units, &setting_units) == ERROR_SUCCESS && (units == 0 || setting_units),
          "settings enumeration returns the current materialized units");
    check(TriggerSync(nullptr) == ERROR_SUCCESS, "trigger settings sync");

    remove_previous(vault);
    WCHAR resource[] = L"mime-batch9c-vault-api", identity[] = L"api-user", password[] = L"api-secret";
    VAULT_ITEM_ELEMENT r = element(ElementId_Resource, resource), u = element(ElementId_Identity, identity),
                       p = element(ElementId_Authenticator, password);
    VAULT_ITEM item = {};
    item.SchemaId = web_schema;
    item.pResourceElement = &r;
    item.pIdentityElement = &u;
    item.pAuthenticatorElement = &p;
    check(VaultAddItem(vault, &item, nullptr, nullptr, 0) == ERROR_SUCCESS, "add a web password item");

    VAULT_ITEM *found = nullptr;
    check(VaultGetItem(vault, &web_schema, &r, &u, nullptr, nullptr, 0, &found) == ERROR_SUCCESS && found &&
              !lstrcmpW(found->pAuthenticatorElement->ItemValue.Value.String, password),
          "get the item and its authenticator");
    VaultFree(found);

    VAULT_ITEM *items = nullptr;
    for (int by_resource = 1; by_resource >= 0; by_resource--) {
        VAULT_ITEM_ELEMENT value = by_resource ? r : u;
        count = 0;
        check(VaultFindItems(vault, &web_schema, &value, nullptr, 0, &count, &items) == ERROR_SUCCESS &&
                  count == 1 && items && !lstrcmpW(items[0].pResourceElement->ItemValue.Value.String, resource),
              by_resource ? "find by resource" : "find by user");
        if (items) {
            VaultFree(items);
            items = nullptr;
        }
    }

    count = 0;
    check(VaultEnumerateItems(vault, 0, &count, &items) == ERROR_SUCCESS && count >= 1 && items,
          "enumerate all items");
    if (items) {
        VaultFree(items);
        items = nullptr;
    }

    check(VaultRemoveItem(vault, &web_schema, &r, &u, nullptr, 0) == ERROR_SUCCESS, "remove the item");
    found = nullptr;
    check(VaultGetItem(vault, &web_schema, &r, &u, nullptr, nullptr, 0, &found) == ERROR_NOT_FOUND,
          "removed item is not found");
    DWORD closed = VaultCloseVault(&vault);
    if (closed || vault) { char text[80]; int n = _snprintf(text, sizeof(text), "close error=%lu handle=%p\r\n", closed, vault); WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, n, nullptr, nullptr); }
    check(closed == ERROR_SUCCESS && !vault, "close the vault");
    check(!failures, "BATCH9C VAULT API REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
