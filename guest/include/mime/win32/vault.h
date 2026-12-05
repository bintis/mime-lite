/* the public Vault API types and entry points, as vaultclient.h declares them. */
#ifndef MIME_WIN32_VAULT_H
#define MIME_WIN32_VAULT_H

#include <mime/win32/winbase.h>
#include <mime/win32/wincrypt.h>

#ifdef MIME_VAULT_BUILD
#undef WINBASEAPI
#define WINBASEAPI
#endif

typedef void *VAULT_HANDLE;

typedef enum VAULT_SCHEMA_ELEMENT_ID {
    ElementId_Illegal = 0,
    ElementId_Resource = 1,
    ElementId_Identity = 2,
    ElementId_Authenticator = 3,
    ElementId_Tag = 4,
    ElementId_PackageSid = 5,
    ElementId_AppStart = 100,
    ElementId_AppEnd = 10000
} VAULT_SCHEMA_ELEMENT_ID;

typedef enum VAULT_ELEMENT_TYPE {
    ElementType_Undefined = -1,
    ElementType_Boolean = 0,
    ElementType_Short = 1,
    ElementType_UnsignedShort = 2,
    ElementType_Integer = 3,
    ElementType_UnsignedInteger = 4,
    ElementType_Double = 5,
    ElementType_Guid = 6,
    ElementType_String = 7,
    ElementType_ByteArray = 8,
    ElementType_TimeStamp = 9,
    ElementType_ProtectedArray = 10,
    ElementType_Attribute = 11,
    ElementType_Sid = 12,
    ElementType_Last = 13
} VAULT_ELEMENT_TYPE;

typedef enum VAULT_ELEMENT_PROTECTION {
    SchemaElement_Start = -1,
    SchemaElement_ProtectedAlways = 0,
    SchemaElement_ProtectedRoaming = 1,
    SchemaElement_Clear = 2,
    SchemaElement_End = 3
} VAULT_ELEMENT_PROTECTION;

typedef struct VAULT_SCHEMA_ELEMENT {
    VAULT_SCHEMA_ELEMENT_ID SchemaElementId;
    VAULT_ELEMENT_TYPE ElementType;
    VAULT_ELEMENT_PROTECTION ElementProtection;
    DWORD dwElementFlags;
} VAULT_SCHEMA_ELEMENT;

typedef struct VAULT_ITEM_SCHEMA {
    GUID SchemaId;
    PWSTR pszSchemaFriendlyName;
    VAULT_SCHEMA_ELEMENT *pResourceElement;
    VAULT_SCHEMA_ELEMENT *pIdentityElement;
    VAULT_SCHEMA_ELEMENT *pAuthenticatorElement;
    DWORD dwPropertiesCount;
    VAULT_SCHEMA_ELEMENT *pPropertyElements;
} VAULT_ITEM_SCHEMA;

typedef struct VAULT_ITEM_SCHEMA_ARRAY {
    DWORD SchemaCount;
    VAULT_ITEM_SCHEMA *Schemas;
} VAULT_ITEM_SCHEMA_ARRAY;

typedef struct VAULT_CAUB {
    DWORD NumBytes;
    BYTE *pByteArray;
} VAULT_CAUB;

typedef struct VAULT_ATTRIBUTE {
    PWSTR pszName;
    DWORD dwFlags;
    VAULT_CAUB Value;
} VAULT_ATTRIBUTE;

typedef struct VAULT_SID_IDENTIFIER_AUTHORITY {
    BYTE Value[6];
} VAULT_SID_IDENTIFIER_AUTHORITY;

typedef struct VAULT_SID {
    BYTE Revision;
    BYTE SubAuthorityCount;
    VAULT_SID_IDENTIFIER_AUTHORITY IdentifierAuthority;
    DWORD SubAuthority[1];
} VAULT_SID;

typedef union VAULT_VARIANT_VALUE {
    BYTE Boolean;
    SHORT Short;
    USHORT UnsignedShort;
    LONG Int;
    ULONG UnsignedInt;
    double Double;
    GUID Guid;
    PWSTR String;
    VAULT_CAUB ByteArray;
    VAULT_CAUB ProtectedArray;
    VAULT_ATTRIBUTE *Attribute;
    VAULT_SID *Sid;
} VAULT_VARIANT_VALUE;

typedef struct VAULT_VARIANT {
    VAULT_ELEMENT_TYPE Type;
    VAULT_VARIANT_VALUE Value;
} VAULT_VARIANT;

typedef struct VAULT_ITEM_ELEMENT {
    VAULT_SCHEMA_ELEMENT_ID SchemaElementId;
    VAULT_VARIANT ItemValue;
} VAULT_ITEM_ELEMENT;

typedef struct VAULT_FILETIME {
    DWORD dwLowDateTime;
    DWORD dwHighDateTime;
} VAULT_FILETIME;

typedef struct VAULT_ITEM {
    GUID SchemaId;
    PWSTR pszCredentialFriendlyName;
    VAULT_ITEM_ELEMENT *pResourceElement;
    VAULT_ITEM_ELEMENT *pIdentityElement;
    VAULT_ITEM_ELEMENT *pAuthenticatorElement;
    VAULT_ITEM_ELEMENT *pPackageSid;
    VAULT_FILETIME LastModified;
    DWORD dwFlags;
    DWORD dwPropertiesCount;
    VAULT_ITEM_ELEMENT *pPropertyElements;
} VAULT_ITEM;

typedef struct VAULT_ITEM_ARRAY {
    DWORD ItemsCount;
    VAULT_ITEM *Items;
} VAULT_ITEM_ARRAY;

typedef enum VAULT_INFORMATION_TYPE {
    InfoInvalidInformation = 0,
    InfoFriendlyName = 1,
    InfoDefaultProtection = 2,
    InfoVaultId = 3,
    InfoVaultLocation = 4
} VAULT_INFORMATION_TYPE;

typedef union VAULT_INFORMATION_VALUE {
    PWSTR FriendlyName;
    GUID ProtectionType;
    GUID VaultId;
    PWSTR Location;
} VAULT_INFORMATION_VALUE;

typedef struct VAULT_INFORMATION {
    VAULT_INFORMATION_TYPE Type;
    VAULT_INFORMATION_VALUE Value;
} VAULT_INFORMATION;

typedef struct VAULT_ARRAY {
    DWORD VaultsCount;
    GUID *VaultGuids;
} VAULT_ARRAY;

typedef struct SETTING_BLOB {
    DWORD cbSize;
    BYTE *pbData;
} SETTING_BLOB;

typedef struct SETTING_UNIT {
    PWSTR pwszId;
    DWORD uVersion;
    VAULT_FILETIME ftLastModified;
    SETTING_BLOB settingData;
    BYTE bDataPresent;
} SETTING_UNIT;

typedef struct SETTING_UNIT_ARRAY {
    DWORD ItemsCount;
    SETTING_UNIT *Items;
} SETTING_UNIT_ARRAY;

WINBASEAPI DWORD WINAPI VaultOpenVault(GUID *VaultId, DWORD Flags, VAULT_HANDLE *Vault);
WINBASEAPI DWORD WINAPI VaultCloseVault(VAULT_HANDLE *Vault);
WINBASEAPI DWORD WINAPI VaultAddItem(VAULT_HANDLE Vault, const VAULT_ITEM *Item, void *Reserved, HWND Parent,
                                     DWORD Flags);
WINBASEAPI DWORD WINAPI VaultGetItem(VAULT_HANDLE Vault, const GUID *SchemaId, const VAULT_ITEM_ELEMENT *Resource,
                                     const VAULT_ITEM_ELEMENT *Identity, const VAULT_ITEM_ELEMENT *PackageSid,
                                     HWND Owner, DWORD Flags, VAULT_ITEM **Item);
WINBASEAPI DWORD WINAPI VaultRemoveItem(VAULT_HANDLE Vault, const GUID *SchemaId, const VAULT_ITEM_ELEMENT *Resource,
                                        const VAULT_ITEM_ELEMENT *Identity, const VAULT_ITEM_ELEMENT *PackageSid,
                                        DWORD Flags);
WINBASEAPI DWORD WINAPI VaultFindItems(VAULT_HANDLE Vault, const GUID *SchemaId, const VAULT_ITEM_ELEMENT *Value,
                                       HWND Parent, DWORD Flags, DWORD *Count, VAULT_ITEM **Items);
WINBASEAPI DWORD WINAPI VaultEnumerateItems(VAULT_HANDLE Vault, DWORD Flags, DWORD *Count, VAULT_ITEM **Items);
WINBASEAPI DWORD WINAPI VaultEnumerateVaults(DWORD Flags, DWORD *Count, GUID **Vaults);
WINBASEAPI DWORD WINAPI VaultGetInformation(VAULT_HANDLE Vault, DWORD Flags, VAULT_INFORMATION *Information);
WINBASEAPI DWORD WINAPI VaultCreateItemType(VAULT_HANDLE Vault, const VAULT_ITEM_SCHEMA *Schema, DWORD Flags);
WINBASEAPI DWORD WINAPI VaultDeleteItemType(VAULT_HANDLE Vault, const GUID *SchemaId, DWORD Flags);
WINBASEAPI DWORD WINAPI VaultEnumerateItemTypes(VAULT_HANDLE Vault, DWORD Flags, DWORD *Count,
                                                VAULT_ITEM_SCHEMA **Types);
WINBASEAPI DWORD WINAPI VaultGetItemType(VAULT_HANDLE Vault, const GUID *SchemaId, DWORD Flags,
                                         VAULT_ITEM_SCHEMA **Type);
WINBASEAPI void WINAPI VaultFree(void *Memory);
WINBASEAPI DWORD WINAPI GetSettingUnits(PCWSTR SyncContext, ULONG *Count, SETTING_UNIT **Units);
WINBASEAPI DWORD WINAPI GetSettingUnit(PCWSTR SyncContext, PCWSTR Id, SETTING_UNIT **Unit);
WINBASEAPI DWORD WINAPI ApplySettingUnit(PCWSTR SyncContext, SETTING_UNIT *Unit);
WINBASEAPI DWORD WINAPI RemoveSettingUnit(PCWSTR SyncContext, PCWSTR Id);
WINBASEAPI DWORD WINAPI TriggerSync(PCWSTR SyncContext);
WINBASEAPI DWORD WINAPI GetSettingUnitInfo(PCWSTR Id, PWSTR *Account, PWSTR *Provider, PWSTR *Authority,
                                           GUID *ProviderId);
WINBASEAPI void WINAPI FreeSettingUnits(ULONG Count, SETTING_UNIT *Units);

#endif
