#include <mime/win32/vault.h>
#include <mime/win32/dpapi.h>
#include <mime/ntapi.h>
#include <mime/win32/bcrypt.h>
static unsigned failures;
int _fltused;
static const GUID web={0x4bf4c442,0x9b8a,0x41a0,{0xb3,0x80,0xdd,0x4a,0x70,0x4d,0xdb,0x28}};
static const GUID schema_id={0x8f76a420,0x154c,0x4d51,{0x91,0x08,0xab,0x78,0xc1,0x22,0x8d,0x31}};
static const GUID provider={0xdf9d8cd0,0x1501,0x11d1,{0x8c,0x7a,0,0xc0,0x4f,0xc2,0x97,0xeb}};
static void check(BOOL ok,const char *s){HANDLE h=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(h,ok?"PASS ":"FAIL ",5,0,0);WriteFile(h,s,lstrlenA(s),0,0);WriteFile(h,"\r\n",2,0,0);failures+=!ok;}
static VAULT_ITEM_ELEMENT string_element(int id,WCHAR *s){VAULT_ITEM_ELEMENT e={};e.SchemaElementId=id;e.ItemValue.Type=ElementType_String;e.ItemValue.Value.String=s;return e;}
static BOOL peer(const WCHAR *name,ULONG expected){HANDLE h=CreateFileW(name,0x12019b,0,0,OPEN_EXISTING,0,0);if(h==INVALID_HANDLE_VALUE)return FALSE;IO_STATUS_BLOCK io={};ULONG value=0,pid=0;char attr[]="MimeAuthorityId";BOOL ok=GetNamedPipeServerProcessId(h,&pid)&&pid&&pid!=GetCurrentProcessId()&&NtFsControlFile(h,0,0,0,&io,0x00110030,attr,sizeof(attr),&value,sizeof(value))>=0&&value==expected;CloseHandle(h);return ok;}
static BOOL policy(VAULT_HANDLE v){VAULT_INFORMATION info={.Type=InfoVaultLocation};if(VaultGetInformation(v,0,&info)||info.Type!=InfoVaultLocation||!info.Value.Location)return FALSE;WCHAR path[MAX_PATH+64];_snwprintf(path,RTL_NUMBER_OF(path),L"%ls\\Policy.vpol",info.Value.Location);VaultFree(info.Value.Location);HANDLE h=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,0,OPEN_EXISTING,0,0);if(h==INVALID_HANDLE_VALUE)return FALSE;BYTE data[4096];DWORD n=0;BOOL ok=ReadFile(h,data,sizeof(data),&n,0);CloseHandle(h);if(!ok)return FALSE;for(DWORD i=8;i+44<n;i++){if(!memcmp(data+i,&provider,16)){DWORD size;memcpy(&size,data+i-8,4);DWORD flags;memcpy(&flags,data+i+36,4);if(size>n-(i-4)||!(flags&CRYPTPROTECT_SYSTEM))continue;DATA_BLOB in={size,data+i-4},out={};SetLastError(0);BOOL opened=CryptUnprotectData(&in,0,0,0,0,0,&out);DWORD err=GetLastError();if(out.pbData)LocalFree(out.pbData);check(!opened&&err==ERROR_ACCESS_DENIED,"ordinary process cannot decrypt LSASS policy blob");opened=CryptUnprotectData(&in,0,0,0,0,CRYPTPROTECT_SYSTEM,&out);err=GetLastError();if(out.pbData)LocalFree(out.pbData);check(!opened&&err==ERROR_ACCESS_DENIED,"forged SYSTEM flag cannot decrypt LSASS policy blob");return TRUE;}}return FALSE;}
static BOOL digest(LPCWSTR algorithm, BYTE *secret, ULONG secret_size, BYTE *data, ULONG size, BYTE *out, ULONG out_size)
{
    BCRYPT_ALG_HANDLE h = 0;
    if (BCryptOpenAlgorithmProvider(&h, algorithm, 0, secret ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0) < 0)
        return FALSE;
    BOOL ok = BCryptHash(h, secret, secret_size, data, size, out, out_size) >= 0;
    BCryptCloseAlgorithmProvider(h, 0);
    return ok;
}
static BYTE *blob_field(BYTE **cursor, DWORD *size)
{
    memcpy(size, *cursor, 4); *cursor += 4;
    BYTE *value = *cursor; *cursor += *size;
    return value;
}
static BOOL rejects_public_header_key(void)
{
    BYTE payload[7] = "tamper";
    DATA_BLOB in = {sizeof(payload), payload}, blob = {}, opened = {};
    if (!CryptProtectData(&in, L"", 0, 0, 0, CRYPTPROTECT_UI_FORBIDDEN, &blob))
        return FALSE;
    BYTE *at = blob.pbData + 44;
    DWORD n, salt_size, sign_key_size, data_size, sign_size;
    blob_field(&at, &n); at += 8;
    BYTE *salt = blob_field(&at, &salt_size);
    blob_field(&at, &n); at += 8;
    BYTE *sign_key = blob_field(&at, &sign_key_size);
    BYTE *data = blob_field(&at, &data_size), *signed_end = at;
    BYTE *signature = blob_field(&at, &sign_size);
    GUID id; memcpy(&id, blob.pbData + 24, sizeof(id));
    WCHAR name[37];
    _snwprintf(name,37,L"%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",id.Data1,id.Data2,id.Data3,
               id.Data4[0],id.Data4[1],id.Data4[2],id.Data4[3],id.Data4[4],id.Data4[5],id.Data4[6],id.Data4[7]);
    BYTE header[64] = {2}, hashed[20], session[64], signed_data[1024], plain[16], iv[16] = {};
    memcpy(header+12,name,52);
    BOOL ok = salt_size==32 && sign_key_size==32 && data_size==16 && sign_size==64 &&
        digest(BCRYPT_SHA1_ALGORITHM,0,0,header,sizeof(header),hashed,sizeof(hashed)) &&
        digest(BCRYPT_SHA512_ALGORITHM,hashed,sizeof(hashed),salt,salt_size,session,sizeof(session));
    memset(plain,16-sizeof(payload),sizeof(plain));memcpy(plain,payload,sizeof(payload));
    BCRYPT_ALG_HANDLE alg=0;BCRYPT_KEY_HANDLE key=0;ULONG written=0;
    ok = ok && BCryptOpenAlgorithmProvider(&alg,BCRYPT_AES_ALGORITHM,0,0)>=0 &&
        BCryptSetProperty(alg,BCRYPT_CHAINING_MODE,(BYTE*)BCRYPT_CHAIN_MODE_CBC,sizeof(BCRYPT_CHAIN_MODE_CBC),0)>=0 &&
        BCryptGenerateSymmetricKey(alg,&key,0,0,session,32,0)>=0 &&
        BCryptEncrypt(key,plain,sizeof(plain),0,iv,sizeof(iv),data,data_size,&written,0)>=0 && written==16;
    if(key)BCryptDestroyKey(key);if(alg)BCryptCloseAlgorithmProvider(alg,0);
    ULONG body=(ULONG)(signed_end-(blob.pbData+20));
    if (body+sign_key_size>sizeof(signed_data))ok=FALSE;
    if(ok){memcpy(signed_data,sign_key,sign_key_size);memcpy(signed_data+sign_key_size,blob.pbData+20,body);
        ok=digest(BCRYPT_SHA512_ALGORITHM,hashed,sizeof(hashed),signed_data,body+sign_key_size,signature,sign_size);}
    if(ok){SetLastError(0);BOOL accepted=CryptUnprotectData(&blob,0,0,0,0,0,&opened);DWORD error=GetLastError();
        ok=!accepted && error==ERROR_INVALID_DATA;}
    if(opened.pbData)LocalFree(opened.pbData);LocalFree(blob.pbData);
    SecureZeroMemory(session,sizeof(session));return ok;
}

void mainCRTStartup(void){check(rejects_public_header_key(),"reject forged DPAPI signature made with a predictable file-header key");VAULT_HANDLE v=0;DWORD status=VaultOpenVault((GUID*)&web,0,&v);check(!status&&v,"open real Vault service");if(!v)goto done;
check(peer(L"\\\\.\\pipe\\lrpc-Vault",2),"connected Vault server is kernel-attested SYSTEM LSASS");check(peer(L"\\\\.\\pipe\\lrpc-protected_storage",1),"connected DPAPI server is kernel-attested SYSTEM SCM");check(policy(v),"real policy has a bounded DPAPI_SYSTEM key blob");
VAULT_SCHEMA_ELEMENT r={ElementId_Resource,ElementType_String,SchemaElement_Clear,0},u={ElementId_Identity,ElementType_String,SchemaElement_Clear,0},a={ElementId_Authenticator,ElementType_String,SchemaElement_ProtectedAlways,0};
VAULT_SCHEMA_ELEMENT props[3]={{100,ElementType_Double,SchemaElement_ProtectedAlways,0},{101,ElementType_Guid,SchemaElement_ProtectedAlways,0},{102,ElementType_ByteArray,SchemaElement_ProtectedAlways,0}};
VAULT_ITEM_SCHEMA schema={schema_id,L"Batch9 service schema",&r,&u,&a,3,props};VaultDeleteItemType(v,&schema_id,0);check(VaultCreateItemType(v,&schema,0)==0,"create custom local schema");VAULT_ITEM_SCHEMA *read=0;check(VaultGetItemType(v,&schema_id,0,&read)==0&&read&&read->dwPropertiesCount==3,"read custom schema and property types");VaultFree(read);
GUID global_id=schema_id;global_id.Data1++;schema.SchemaId=global_id;check(VaultCreateItemType(0,&schema,1)==ERROR_ACCESS_DENIED,"ordinary caller cannot mutate global schema vault");schema.SchemaId=schema_id;
WCHAR resource[]=L"batch9-vault-service-resource",identity[]=L"batch9-service-user",password[]=L"vault-service-opaque-secret";BYTE bytes[]={0,1,0,0x80,0xff};VAULT_ITEM_ELEMENT re=string_element(1,resource),ue=string_element(2,identity),ae=string_element(3,password),pe[3]={};pe[0].SchemaElementId=100;pe[0].ItemValue.Type=ElementType_Double;pe[0].ItemValue.Value.Double=1234.125;pe[1].SchemaElementId=101;pe[1].ItemValue.Type=ElementType_Guid;pe[1].ItemValue.Value.Guid=schema_id;pe[2].SchemaElementId=102;pe[2].ItemValue.Type=ElementType_ByteArray;pe[2].ItemValue.Value.ByteArray=(VAULT_CAUB){sizeof(bytes),bytes};VAULT_ITEM item={.SchemaId=schema_id,.pszCredentialFriendlyName=L"setting-unit-roundtrip",.pResourceElement=&re,.pIdentityElement=&ue,.pAuthenticatorElement=&ae,.dwPropertiesCount=3,.pPropertyElements=pe};VaultRemoveItem(v,&schema_id,&re,&ue,0,0);check(VaultAddItem(v,&item,0,0,0)==0,"store custom item through RPC with double GUID and binary union arms");
VAULT_ITEM *found=0;status=VaultGetItem(v,&schema_id,&re,&ue,0,0,0,&found);check(!status&&found&&found->dwPropertiesCount==3&&found->pPropertyElements[0].ItemValue.Value.Double==1234.125&&!memcmp(&found->pPropertyElements[1].ItemValue.Value.Guid,&schema_id,16)&&found->pPropertyElements[2].ItemValue.Value.ByteArray.NumBytes==sizeof(bytes)&&!memcmp(found->pPropertyElements[2].ItemValue.Value.ByteArray.pByteArray,bytes,sizeof(bytes)),"custom union values survive service round trip");VaultFree(found);
ULONG count=0;SETTING_UNIT *units=0;status=GetSettingUnits(0,&count,&units);check(!status&&count&&units,"enumerate nonempty Setting Units");SETTING_UNIT *unit=0;for(ULONG i=0;i<count&&!unit;i++){SETTING_UNIT *candidate=0;if(!GetSettingUnit(0,units[i].pwszId,&candidate)&&candidate&&candidate->settingData.cbSize>=16&&!memcmp(candidate->settingData.pbData,&schema_id,16))unit=candidate;else if(candidate)FreeSettingUnits(1,candidate);}FreeSettingUnits(count,units);check(unit&&unit->bDataPresent&&unit->uVersion==1&&unit->settingData.cbSize>32,"get complete encrypted Setting Unit data");
if(unit){WCHAR saved[41];memcpy(saved,unit->pwszId,sizeof(saved));WCHAR bad[41];for(int i=0;i<40;i++)bad[i]=L'/';bad[40]=0;SETTING_UNIT *none=0;check(GetSettingUnit(0,bad,&none)==ERROR_INVALID_PARAMETER,"reject setting ID path traversal");ULONG saved_size=unit->settingData.cbSize;unit->settingData.cbSize=8;check(ApplySettingUnit(0,unit)!=0,"reject truncated Setting Unit without replacing credential");unit->settingData.cbSize=saved_size;unit->uVersion=99;check(ApplySettingUnit(0,unit)==ERROR_INVALID_PARAMETER,"reject unsupported Setting Unit version");unit->uVersion=1;check(RemoveSettingUnit(0,saved)==0,"remove Setting Unit credential");found=0;check(VaultGetItem(v,&schema_id,&re,&ue,0,0,0,&found)==ERROR_NOT_FOUND,"removed Setting Unit disappears from Vault API");VaultFree(found);check(ApplySettingUnit(0,unit)==0,"restore valid Setting Unit with original metadata");found=0;check(VaultGetItem(v,&schema_id,&re,&ue,0,0,0,&found)==0&&found&&!lstrcmpW(found->pAuthenticatorElement->ItemValue.Value.String,password),"restored Setting Unit returns original secret");VaultFree(found);WCHAR *account=0,*provider_name=0,*authority=0;GUID provider_id;check(GetSettingUnitInfo(saved,&account,&provider_name,&authority,&provider_id)==0&&!account&&!provider_name&&!authority,"setting unit metadata has no invented web account");FreeSettingUnits(1,unit);}
check(TriggerSync(0)==0&&TriggerSync(L"invalid")==ERROR_INVALID_PARAMETER,"sync entry point validates context");VaultRemoveItem(v,&schema_id,&re,&ue,0,0);check(VaultDeleteItemType(v,&schema_id,0)==0,"delete custom schema");check(VaultCloseVault(&v)==0&&!v,"close and release RPC context");
done:check(!failures,"BATCH9C VAULT SERVICE CONTRACT REGRESSION PASS");ExitProcess(failures?1:0);}
