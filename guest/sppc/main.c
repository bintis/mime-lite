/*
 * sppc.dll / slc.dll: Windows Software Licensing Client API.
 * Persists installed XrML license blobs and proof-of-purchase records in the registry and parses their
 * <tm:infoStr> metadata (applicationId, productSkuId, productName, etc.) without fabricating activation state.
 */
#include <mime/win32/winbase.h>
#include <mime/win32/objbase.h>
#include <rtl.h>
#include "kms.h"

typedef PVOID HSLC;
typedef PVOID HSLP;
typedef GUID SLID;

typedef enum _SLIDTYPE {
    SL_ID_APPLICATION = 0,
    SL_ID_PRODUCT_SKU = 1,
    SL_ID_LICENSE_FILE = 2,
    SL_ID_LICENSE = 3,
    SL_ID_PKEY = 4,
    SL_ID_ALL_LICENSES = 5,
    SL_ID_ALL_LICENSE_FILES = 6,
    SL_ID_STORE_TOKEN = 7,
    SL_ID_LAST = 8,
} SLIDTYPE;

typedef enum _SLDATATYPE {
    SL_DATA_NONE = REG_NONE,
    SL_DATA_SZ = REG_SZ,
    SL_DATA_DWORD = REG_DWORD,
    SL_DATA_BINARY = REG_BINARY,
    SL_DATA_MULTI_SZ = REG_MULTI_SZ,
    SL_DATA_SUM = 100,
} SLDATATYPE;

typedef enum _SLLICENSINGSTATUS {
    SL_LICENSING_STATUS_UNLICENSED = 0,
    SL_LICENSING_STATUS_LICENSED = 1,
    SL_LICENSING_STATUS_IN_GRACE_PERIOD = 2,
    SL_LICENSING_STATUS_NOTIFICATION = 3,
    SL_LICENSING_STATUS_LAST = 4,
} SLLICENSINGSTATUS;

typedef struct _SL_LICENSING_STATUS {
    SLID SkuId;
    SLLICENSINGSTATUS eStatus;
    DWORD dwGraceTime;
    DWORD dwTotalGraceDays;
    HRESULT hrReason;
    UINT64 qwValidityExpiration;
} SL_LICENSING_STATUS;

#define SL_E_VALUE_NOT_FOUND ((HRESULT)0xC004F012L)
#define SL_E_RIGHT_NOT_GRANTED ((HRESULT)0xC004F013L)
#define SL_E_PRODUCT_KEY_NOT_INSTALLED ((HRESULT)0xC004F014L)
#define SL_E_LICENSE_FILE_NOT_INSTALLED ((HRESULT)0xC004F015L)

#define SPP_REG_ROOT L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\SoftwareProtectionPlatform"
#define SPP_LICENSES_KEY L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\SoftwareProtectionPlatform\\MimeStore\\Licenses"
#define SPP_PKEYS_KEY L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\SoftwareProtectionPlatform\\MimeStore\\PKeys"
#define SPP_SKUPKEYS_KEY L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\SoftwareProtectionPlatform\\MimeStore\\SkuPKeys"
#define SPP_SKUCONFIG_KEY L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\SoftwareProtectionPlatform\\MimeStore\\SkuConfig"
#define SPP_ACTIVATIONS_KEY L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\SoftwareProtectionPlatform\\MimeStore\\Activations"
#define SL_REMAPPING_DF_OOB_GRACE ((HRESULT)0x4004F00CL)
#define SL_E_INVALID_PRODUCT_KEY ((HRESULT)0xC004F050L)

#define SPP_MAGIC_HANDLE ((HSLC)(ULONG_PTR)0x534C4301u)
#define SPP_POLICY_HANDLE ((HSLP)(ULONG_PTR)0x534C5001u)

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

static void guid_to_str(const GUID *g, WCHAR out[40])
{
    _snwprintf(out, 40, L"%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X", g->Data1, g->Data2, g->Data3,
               g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

static BOOL parse_hex_w(const WCHAR *s, int digits, ULONG *val)
{
    ULONG v = 0;
    for (int i = 0; i < digits; i++) {
        WCHAR c = s[i];
        ULONG d;
        if (c >= L'0' && c <= L'9')
            d = (ULONG)(c - L'0');
        else if (c >= L'a' && c <= L'f')
            d = (ULONG)(c - L'a' + 10);
        else if (c >= L'A' && c <= L'F')
            d = (ULONG)(c - L'A' + 10);
        else
            return FALSE;
        v = (v << 4) | d;
    }
    *val = v;
    return TRUE;
}

static BOOL str_to_guid_w(const WCHAR *s, GUID *g)
{
    if (!s)
        return FALSE;
    if (*s == L'{')
        s++;
    ULONG d1, d2, d3, b[8];
    if (!parse_hex_w(s, 8, &d1) || s[8] != L'-')
        return FALSE;
    if (!parse_hex_w(s + 9, 4, &d2) || s[13] != L'-')
        return FALSE;
    if (!parse_hex_w(s + 14, 4, &d3) || s[18] != L'-')
        return FALSE;
    if (!parse_hex_w(s + 19, 2, &b[0]) || !parse_hex_w(s + 21, 2, &b[1]) || s[23] != L'-')
        return FALSE;
    for (int i = 0; i < 6; i++) {
        if (!parse_hex_w(s + 24 + i * 2, 2, &b[2 + i]))
            return FALSE;
    }
    g->Data1 = d1;
    g->Data2 = (WORD)d2;
    g->Data3 = (WORD)d3;
    for (int i = 0; i < 8; i++)
        g->Data4[i] = (BYTE)b[i];
    return TRUE;
}

static BOOL str_to_guid_a(const char *s, SIZE_T len, GUID *g)
{
    WCHAR buf[48];
    if (!s || len < 36 || len >= RTL_NUMBER_OF(buf))
        return FALSE;
    for (SIZE_T i = 0; i < len; i++)
        buf[i] = (WCHAR)(unsigned char)s[i];
    buf[len] = 0;
    return str_to_guid_w(buf, g);
}

static void derive_guid(const BYTE *data, UINT size, GUID *out)
{
    UINT64 h1 = 0xCBF29CE484222325ULL;
    UINT64 h2 = 0x100000001B3ULL;
    for (UINT i = 0; i < size; i++) {
        h1 ^= data[i];
        h1 *= 0x100000001B3ULL;
        h2 ^= (UINT64)data[i] + (i * 131ULL);
        h2 *= 0x9E3779B97F4A7C15ULL;
    }
    memcpy(out, &h1, 8);
    memcpy((BYTE *)out + 8, &h2, 8);
    out->Data3 = (WORD)((out->Data3 & 0x0FFF) | 0x4000);
    out->Data4[0] = (BYTE)((out->Data4[0] & 0x3F) | 0x80);
}

/* Case-insensitive substring search in an ASCII/UTF-8 XrML blob for <tm:infoStr name="NAME">VALUE< */
static BOOL xrml_find_info(const char *xml, DWORD xml_len, const char *name, const char **val_out, SIZE_T *len_out)
{
    SIZE_T nlen = strlen(name);
    const char *p = xml;
    const char *end = xml + xml_len;
    while (p < end) {
        const char *tag = nullptr;
        for (const char *q = p; q + 18 < end; q++) {
            if (q[0] == '<' && q[1] == 't' && q[2] == 'm' && q[3] == ':' && q[4] == 'i' && q[5] == 'n' &&
                q[6] == 'f' && q[7] == 'o' && q[8] == 'S' && q[9] == 't' && q[10] == 'r') {
                tag = q;
                break;
            }
        }
        if (!tag)
            return FALSE;
        const char *gt = tag + 11;
        while (gt < end && *gt != '>')
            gt++;
        if (gt >= end)
            return FALSE;
        /* Look for name="..." inside tag..gt */
        const char *attr = tag + 11;
        BOOL matched = FALSE;
        while (attr + 7 + nlen <= gt) {
            if (attr[0] == 'n' && attr[1] == 'a' && attr[2] == 'm' && attr[3] == 'e' && attr[4] == '=' &&
                attr[5] == '"') {
                const char *v = attr + 6;
                if (v + nlen < gt && v[nlen] == '"' && _strnicmp(v, name, nlen) == 0) {
                    matched = TRUE;
                    break;
                }
            }
            attr++;
        }
        if (matched) {
            const char *vstart = gt + 1;
            const char *vend = vstart;
            while (vend < end && *vend != '<')
                vend++;
            *val_out = vstart;
            *len_out = (SIZE_T)(vend - vstart);
            return TRUE;
        }
        p = gt + 1;
    }
    return FALSE;
}

static BOOL guid_in_list(const SLID *list, UINT count, const SLID *id)
{
    for (UINT i = 0; i < count; i++) {
        if (memcmp(&list[i], id, sizeof(SLID)) == 0)
            return TRUE;
    }
    return FALSE;
}

/* Enumerates unique productSkuId or applicationId GUIDs from installed XrML license blobs. */
static HRESULT enum_xrml_guids(BOOL want_sku, const SLID *filter_app, const SLID *filter_sku, UINT *pnIds,
                               SLID **ppIds)
{
    *pnIds = 0;
    *ppIds = nullptr;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, SPP_LICENSES_KEY, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return S_OK;
    DWORD value_count = 0, max_data = 0;
    if (RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &value_count, nullptr, &max_data,
                         nullptr, nullptr) != ERROR_SUCCESS ||
        value_count == 0 || max_data == 0) {
        RegCloseKey(key);
        return S_OK;
    }
    BYTE *buf = (BYTE *)HeapAlloc(GetProcessHeap(), 0, max_data + 1);
    SLID *ids = (SLID *)LocalAlloc(LMEM_ZEROINIT, value_count * sizeof(SLID));
    if (!buf || !ids) {
        if (buf)
            HeapFree(GetProcessHeap(), 0, buf);
        if (ids)
            LocalFree(ids);
        RegCloseKey(key);
        return E_OUTOFMEMORY;
    }
    UINT count = 0;
    for (DWORD i = 0; i < value_count; i++) {
        WCHAR name[64];
        DWORD name_len = RTL_NUMBER_OF(name);
        DWORD type = 0, data_len = max_data;
        if (RegEnumValueW(key, i, name, &name_len, nullptr, &type, buf, &data_len) != ERROR_SUCCESS ||
            type != REG_BINARY || data_len < 32)
            continue;
        buf[data_len] = 0;
        const char *app_s = nullptr, *sku_s = nullptr;
        SIZE_T app_l = 0, sku_l = 0;
        GUID app_g, sku_g;
        BOOL has_app = xrml_find_info((const char *)buf, data_len, "applicationId", &app_s, &app_l) &&
                       str_to_guid_a(app_s, app_l, &app_g);
        BOOL has_sku = xrml_find_info((const char *)buf, data_len, "productSkuId", &sku_s, &sku_l) &&
                       str_to_guid_a(sku_s, sku_l, &sku_g);
        if (filter_app && (!has_app || memcmp(&app_g, filter_app, sizeof(GUID)) != 0))
            continue;
        if (filter_sku && (!has_sku || memcmp(&sku_g, filter_sku, sizeof(GUID)) != 0))
            continue;
        if (want_sku) {
            if (has_sku && !guid_in_list(ids, count, &sku_g))
                ids[count++] = sku_g;
        } else {
            if (has_app && !guid_in_list(ids, count, &app_g))
                ids[count++] = app_g;
        }
    }
    HeapFree(GetProcessHeap(), 0, buf);
    RegCloseKey(key);
    if (count == 0) {
        LocalFree(ids);
        return S_OK;
    }
    *pnIds = count;
    *ppIds = ids;
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLOpen(HSLC *phSLC)
{
    if (!phSLC)
        return E_INVALIDARG;
    *phSLC = SPP_MAGIC_HANDLE;
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLClose(HSLC hSLC)
{
    if (!hSLC)
        return E_INVALIDARG;
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLInstallLicense(HSLC hSLC, UINT cbXmlBlob, const BYTE *pbXmlBlob, SLID *pLicenseFileId)
{
    if (!hSLC || !pbXmlBlob || !cbXmlBlob)
        return E_INVALIDARG;
    HKEY key = nullptr;
    LONG err = RegCreateKeyExW(HKEY_LOCAL_MACHINE, SPP_LICENSES_KEY, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                               nullptr);
    if (err != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(err);
    SLID id;
    WCHAR name[40];
    derive_guid(pbXmlBlob, cbXmlBlob, &id);
    guid_to_str(&id, name);
    err = RegSetValueExW(key, name, 0, REG_BINARY, pbXmlBlob, cbXmlBlob);
    RegCloseKey(key);
    if (err != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(err);
    if (pLicenseFileId)
        *pLicenseFileId = id;
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLUninstallLicense(HSLC hSLC, const SLID *pLicenseFileId)
{
    if (!hSLC || !pLicenseFileId)
        return E_INVALIDARG;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, SPP_LICENSES_KEY, 0, KEY_WRITE, &key) == ERROR_SUCCESS) {
        WCHAR name[40];
        guid_to_str(pLicenseFileId, name);
        RegDeleteValueW(key, name);
        RegCloseKey(key);
    }
    return S_OK;
}

static void guid_to_str_lower(const GUID *g, WCHAR out[40])
{
    _snwprintf(out, 40, L"%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", g->Data1, g->Data2, g->Data3,
               g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

static BOOL spp_reg_read_str(const WCHAR *subkey, const WCHAR *valname, WCHAR *out, DWORD out_chars)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return FALSE;
    DWORD type = 0, cb = out_chars * sizeof(WCHAR);
    LONG rc = RegQueryValueExW(key, valname, nullptr, &type, (BYTE *)out, &cb);
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || cb < sizeof(WCHAR))
        return FALSE;
    out[out_chars - 1] = 0;
    return TRUE;
}

static BOOL spp_reg_read_dword(const WCHAR *subkey, const WCHAR *valname, DWORD *out)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return FALSE;
    DWORD type = 0, cb = sizeof(DWORD), val = 0;
    LONG rc = RegQueryValueExW(key, valname, nullptr, &type, (BYTE *)&val, &cb);
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS || type != REG_DWORD)
        return FALSE;
    *out = val;
    return TRUE;
}

static BOOL spp_reg_read_qword(const WCHAR *subkey, const WCHAR *valname, UINT64 *out)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return FALSE;
    DWORD type = 0, cb = sizeof(UINT64);
    UINT64 val = 0;
    LONG rc = RegQueryValueExW(key, valname, nullptr, &type, (BYTE *)&val, &cb);
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS || (type != REG_QWORD && type != REG_BINARY) || cb != sizeof(UINT64))
        return FALSE;
    *out = val;
    return TRUE;
}

static int spp_b64_val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static size_t spp_b64_decode(const char *in, size_t in_len, uint8_t *out, size_t out_cap)
{
    size_t o = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < in_len; i++) {
        if (in[i] == '=')
            break;
        int v = spp_b64_val(in[i]);
        if (v < 0)
            continue;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o < out_cap)
                out[o++] = (uint8_t)((acc >> bits) & 0xFF);
        }
    }
    return o;
}

static BOOL spp_valid_pkey(PCWSTR key, WCHAR partial_out[6])
{
    if (!key)
        return FALSE;
    static const WCHAR b24[] = L"BCDFGHJKMNPQRTVWXY2346789";
    WCHAR clean[26];
    int n = 0;
    for (PCWSTR p = key; *p; p++) {
        WCHAR c = *p;
        if (c == L'-' || c == L' ')
            continue;
        if (c >= L'a' && c <= L'z')
            c = (WCHAR)(c - L'a' + L'A');
        BOOL ok = FALSE;
        for (int i = 0; b24[i]; i++) {
            if (b24[i] == c) {
                ok = TRUE;
                break;
            }
        }
        if (!ok || n >= 25)
            return FALSE;
        clean[n++] = c;
    }
    if (n != 25)
        return FALSE;
    memcpy(partial_out, clean + 20, 5 * sizeof(WCHAR));
    partial_out[5] = 0;
    return TRUE;
}

/* Picks the best installed KMS client SKU (preferring non-Preview VOLUME_KMSCLIENT) for key binding. */
static BOOL spp_find_target_sku(SLID *out_sku)
{
    UINT count = 0;
    SLID *skus = nullptr;
    if (FAILED(enum_xrml_guids(TRUE, nullptr, nullptr, &count, &skus)) || !skus || count == 0)
        return FALSE;

    BOOL found_any = FALSE;
    BOOL found_kms = FALSE;
    BOOL found_non_preview_kms = FALSE;
    SLID best = skus[0];

    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, SPP_LICENSES_KEY, 0, KEY_READ, &key) == ERROR_SUCCESS) {
        DWORD value_count = 0, max_data = 0;
        if (RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &value_count, nullptr,
                             &max_data, nullptr, nullptr) == ERROR_SUCCESS &&
            value_count > 0 && max_data > 0) {
            BYTE *buf = (BYTE *)HeapAlloc(GetProcessHeap(), 0, max_data + 1);
            if (buf) {
                for (DWORD i = 0; i < value_count; i++) {
                    WCHAR vname[64];
                    DWORD vlen = RTL_NUMBER_OF(vname), type = 0, dlen = max_data;
                    if (RegEnumValueW(key, i, vname, &vlen, nullptr, &type, buf, &dlen) != ERROR_SUCCESS ||
                        type != REG_BINARY || dlen < 32)
                        continue;
                    buf[dlen] = 0;
                    const char *sku_s = nullptr, *name_s = nullptr, *desc_s = nullptr;
                    SIZE_T sku_l = 0, name_l = 0, desc_l = 0;
                    GUID g;
                    if (!xrml_find_info((const char *)buf, dlen, "productSkuId", &sku_s, &sku_l) ||
                        !str_to_guid_a(sku_s, sku_l, &g))
                        continue;
                    if (!found_any) {
                        best = g;
                        found_any = TRUE;
                    }
                    BOOL is_kms = xrml_find_info((const char *)buf, dlen, "productDescription", &desc_s, &desc_l) &&
                                  desc_l >= 3;
                    if (is_kms) {
                        char dbuf[128];
                        size_t dl = desc_l < sizeof(dbuf) - 1 ? desc_l : sizeof(dbuf) - 1;
                        memcpy(dbuf, desc_s, dl);
                        dbuf[dl] = 0;
                        is_kms = (strstr(dbuf, "KMS") != nullptr);
                    }
                    if (!is_kms)
                        continue;
                    BOOL is_preview = FALSE;
                    if (xrml_find_info((const char *)buf, dlen, "productName", &name_s, &name_l)) {
                        char nbuf[256];
                        size_t nl = name_l < sizeof(nbuf) - 1 ? name_l : sizeof(nbuf) - 1;
                        memcpy(nbuf, name_s, nl);
                        nbuf[nl] = 0;
                        if (strstr(nbuf, "Preview") != nullptr)
                            is_preview = TRUE;
                    }
                    if (!is_preview) {
                        best = g;
                        found_non_preview_kms = TRUE;
                        break;
                    } else if (!found_kms) {
                        best = g;
                        found_kms = TRUE;
                    }
                }
                HeapFree(GetProcessHeap(), 0, buf);
            }
        }
        RegCloseKey(key);
    }
    LocalFree(skus);
    (void)found_non_preview_kms;
    *out_sku = best;
    return found_any;
}

static BOOL spp_sku_has_pkey(const SLID *sku, WCHAR partial_out[6], WCHAR pkid_out[64])
{
    WCHAR sku_str[40], sub[256];
    guid_to_str_lower(sku, sku_str);
    _snwprintf(sub, RTL_NUMBER_OF(sub), L"%s\\%s", SPP_SKUPKEYS_KEY, sku_str);
    WCHAR tmp_p[16];
    if (!spp_reg_read_str(sub, L"PartialProductKey", tmp_p, RTL_NUMBER_OF(tmp_p)))
        return FALSE;
    if (partial_out) {
        memcpy(partial_out, tmp_p, 5 * sizeof(WCHAR));
        partial_out[5] = 0;
    }
    if (pkid_out) {
        if (!spp_reg_read_str(sub, L"ProductKeyID", pkid_out, 64))
            _snwprintf(pkid_out, 64, L"00000-00000-000-000000-00-1033-26300.0000-0002026");
    }
    return TRUE;
}

static BOOL spp_get_activation(const SLID *sku, DWORD *grace_min, UINT64 *expires_at, DWORD *act_iv, DWORD *ren_iv,
                               WCHAR kms_host[128], DWORD *kms_port)
{
    WCHAR sku_str[40], sub[256];
    guid_to_str_lower(sku, sku_str);
    _snwprintf(sub, RTL_NUMBER_OF(sub), L"%s\\%s", SPP_ACTIVATIONS_KEY, sku_str);
    DWORD licensed = 0;
    UINT64 exp = 0;
    if (!spp_reg_read_dword(sub, L"Licensed", &licensed) || licensed != 1)
        return FALSE;
    if (!spp_reg_read_qword(sub, L"ExpiresAt", &exp))
        return FALSE;
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    UINT64 now = ((UINT64)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    if (now >= exp)
        return FALSE;
    if (grace_min)
        *grace_min = (DWORD)((exp - now) / (60ULL * 10000000ULL));
    if (expires_at)
        *expires_at = exp;
    if (act_iv) {
        DWORD v = 120;
        spp_reg_read_dword(sub, L"VLActivationInterval", &v);
        *act_iv = v;
    }
    if (ren_iv) {
        DWORD v = 10080;
        spp_reg_read_dword(sub, L"VLRenewalInterval", &v);
        *ren_iv = v;
    }
    if (kms_host) {
        kms_host[0] = 0;
        spp_reg_read_str(sub, L"KmsHost", kms_host, 128);
    }
    if (kms_port) {
        DWORD v = 1688;
        spp_reg_read_dword(sub, L"KmsPort", &v);
        *kms_port = v;
    }
    return TRUE;
}

DECLSPEC_EXPORT HRESULT WINAPI SLInstallProofOfPurchase(HSLC hSLC, PCWSTR pwszPKeyAlgorithm, PCWSTR pwszPKeyString,
                                                        UINT cbPKeySpecificData, PBYTE pbPKeySpecificData,
                                                        SLID *pPkeyId)
{
    if (!hSLC || !pwszPKeyAlgorithm || !pwszPKeyString)
        return E_INVALIDARG;
    WCHAR partial[6];
    if (!spp_valid_pkey(pwszPKeyString, partial))
        return SL_E_INVALID_PRODUCT_KEY;
    SLID id;
    derive_guid((const BYTE *)pwszPKeyString, (UINT)(wcslen(pwszPKeyString) * sizeof(WCHAR)), &id);
    if (pPkeyId)
        *pPkeyId = id;
    WCHAR pid_str[40];
    guid_to_str(&id, pid_str);

    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, SPP_PKEYS_KEY, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) ==
        ERROR_SUCCESS) {
        RegSetValueExW(key, pid_str, 0, REG_SZ, (const BYTE *)pwszPKeyString,
                       (DWORD)((wcslen(pwszPKeyString) + 1) * sizeof(WCHAR)));
        RegCloseKey(key);
    }

    SLID target_sku;
    if (spp_find_target_sku(&target_sku)) {
        WCHAR sku_str[40], sub[256];
        guid_to_str_lower(&target_sku, sku_str);
        _snwprintf(sub, RTL_NUMBER_OF(sub), L"%s\\%s", SPP_SKUPKEYS_KEY, sku_str);
        HKEY sk = nullptr;
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, sub, 0, nullptr, 0, KEY_WRITE, nullptr, &sk, nullptr) ==
            ERROR_SUCCESS) {
            RegSetValueExW(sk, L"PartialProductKey", 0, REG_SZ, (const BYTE *)partial,
                           (DWORD)((wcslen(partial) + 1) * sizeof(WCHAR)));
            RegSetValueExW(sk, L"ProductKeyID", 0, REG_SZ, (const BYTE *)pid_str,
                           (DWORD)((wcslen(pid_str) + 1) * sizeof(WCHAR)));
            RegCloseKey(sk);
        }
    }
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLUninstallProofOfPurchase(HSLC hSLC, const SLID *pPkeyId)
{
    if (!hSLC || !pPkeyId)
        return E_INVALIDARG;
    WCHAR pid_str[40];
    guid_to_str(pPkeyId, pid_str);
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, SPP_PKEYS_KEY, 0, KEY_WRITE, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, pid_str);
        RegCloseKey(key);
    }
    /* Clear any SkuPKeys entry matching this ProductKeyID and its activation */
    HKEY skroot = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, SPP_SKUPKEYS_KEY, 0, KEY_READ | KEY_WRITE, &skroot) == ERROR_SUCCESS) {
        for (DWORD i = 0;; i++) {
            WCHAR sname[64];
            DWORD slen = RTL_NUMBER_OF(sname);
            if (RegEnumKeyExW(skroot, i, sname, &slen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
                break;
            WCHAR sub[256], stored_pid[64];
            _snwprintf(sub, RTL_NUMBER_OF(sub), L"%s\\%s", SPP_SKUPKEYS_KEY, sname);
            if (spp_reg_read_str(sub, L"ProductKeyID", stored_pid, RTL_NUMBER_OF(stored_pid)) &&
                _wcsicmp(stored_pid, pid_str) == 0) {
                HKEY sk = nullptr;
                if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub, 0, KEY_WRITE, &sk) == ERROR_SUCCESS) {
                    RegDeleteValueW(sk, L"PartialProductKey");
                    RegDeleteValueW(sk, L"ProductKeyID");
                    RegCloseKey(sk);
                }
                WCHAR act_sub[256];
                _snwprintf(act_sub, RTL_NUMBER_OF(act_sub), L"%s\\%s", SPP_ACTIVATIONS_KEY, sname);
                HKEY ak = nullptr;
                if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, act_sub, 0, KEY_WRITE, &ak) == ERROR_SUCCESS) {
                    RegDeleteValueW(ak, L"Licensed");
                    RegCloseKey(ak);
                }
            }
        }
        RegCloseKey(skroot);
    }
    return S_OK;
}

static HRESULT enum_reg_ids(LPCWSTR subkey, UINT *pnIds, SLID **ppIds)
{
    if (!pnIds || !ppIds)
        return E_INVALIDARG;
    *pnIds = 0;
    *ppIds = nullptr;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return S_OK;
    DWORD value_count = 0;
    if (RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &value_count, nullptr, nullptr,
                         nullptr, nullptr) != ERROR_SUCCESS ||
        value_count == 0) {
        RegCloseKey(key);
        return S_OK;
    }
    SLID *ids = (SLID *)LocalAlloc(LMEM_ZEROINIT, value_count * sizeof(SLID));
    if (!ids) {
        RegCloseKey(key);
        return E_OUTOFMEMORY;
    }
    UINT count = 0;
    for (DWORD i = 0; i < value_count; i++) {
        WCHAR name[64];
        DWORD name_len = RTL_NUMBER_OF(name);
        if (RegEnumValueW(key, i, name, &name_len, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
            SLID id;
            if (str_to_guid_w(name, &id))
                ids[count++] = id;
        }
    }
    RegCloseKey(key);
    if (count == 0) {
        LocalFree(ids);
        return S_OK;
    }
    *pnIds = count;
    *ppIds = ids;
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetInstalledProductKeyIds(HSLC hSLC, const SLID *pProductSkuId, UINT *pnProductKeyIds,
                                                           SLID **ppProductKeyIds)
{
    if (!hSLC || !pnProductKeyIds || !ppProductKeyIds)
        return E_INVALIDARG;
    return enum_reg_ids(SPP_PKEYS_KEY, pnProductKeyIds, ppProductKeyIds);
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetPKeyId(HSLC hSLC, PCWSTR pwszPKeyAlgorithm, PCWSTR pwszPKeyString,
                                           UINT cbPKeySpecificData, PBYTE pbPKeySpecificData, SLID *pPKeyId)
{
    if (!hSLC || !pwszPKeyAlgorithm || !pwszPKeyString || !pPKeyId)
        return E_INVALIDARG;
    derive_guid((const BYTE *)pwszPKeyString, (UINT)(wcslen(pwszPKeyString) * sizeof(WCHAR)), pPKeyId);
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetSLIDList(HSLC hSLC, SLIDTYPE eQueryIdType, const SLID *pQueryId,
                                             SLIDTYPE eReturnIdType, UINT *pnReturnIds, SLID **ppReturnIds)
{
    if (!hSLC || !pnReturnIds || !ppReturnIds)
        return E_INVALIDARG;
    HRESULT hr = S_OK;
    if (eReturnIdType == SL_ID_PRODUCT_SKU) {
        const SLID *f_app = (eQueryIdType == SL_ID_APPLICATION) ? pQueryId : nullptr;
        const SLID *f_sku = (eQueryIdType == SL_ID_PRODUCT_SKU) ? pQueryId : nullptr;
        hr = enum_xrml_guids(TRUE, f_app, f_sku, pnReturnIds, ppReturnIds);
    } else if (eReturnIdType == SL_ID_APPLICATION) {
        hr = enum_xrml_guids(FALSE, nullptr, nullptr, pnReturnIds, ppReturnIds);
    } else if (eReturnIdType == SL_ID_LICENSE_FILE || eReturnIdType == SL_ID_LICENSE ||
               eReturnIdType == SL_ID_ALL_LICENSES || eReturnIdType == SL_ID_ALL_LICENSE_FILES) {
        hr = enum_reg_ids(SPP_LICENSES_KEY, pnReturnIds, ppReturnIds);
    } else if (eReturnIdType == SL_ID_PKEY) {
        hr = enum_reg_ids(SPP_PKEYS_KEY, pnReturnIds, ppReturnIds);
    } else {
        *pnReturnIds = 0;
        *ppReturnIds = nullptr;
    }
    return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetProductSkuInformation(HSLC hSLC, const SLID *pProductSkuId, PCWSTR pwszValueName,
                                                          SLDATATYPE *peDataType, UINT *pcbValue, PBYTE *ppbValue)
{
    if (pcbValue)
        *pcbValue = 0;
    if (ppbValue)
        *ppbValue = nullptr;
    if (!hSLC || !pProductSkuId || !pwszValueName || !pcbValue || !ppbValue)
        return E_INVALIDARG;

    /* Dynamic key / KMS activation fields */
    if (_wcsicmp(pwszValueName, L"PartialProductKey") == 0 || _wcsicmp(pwszValueName, L"ProductKeyID") == 0 ||
        _wcsicmp(pwszValueName, L"ProductKeyID2") == 0) {
        WCHAR partial[6], pkid[64];
        if (!spp_sku_has_pkey(pProductSkuId, partial, pkid))
            return SL_E_VALUE_NOT_FOUND;
        const WCHAR *src = (_wcsicmp(pwszValueName, L"PartialProductKey") == 0) ? partial : pkid;
        SIZE_T cb = (wcslen(src) + 1) * sizeof(WCHAR);
        WCHAR *out = (WCHAR *)LocalAlloc(LMEM_ZEROINIT, cb);
        if (!out)
            return E_OUTOFMEMORY;
        memcpy(out, src, cb);
        if (peDataType)
            *peDataType = SL_DATA_SZ;
        *pcbValue = (UINT)cb;
        *ppbValue = (PBYTE)out;
        return S_OK;
    }
    if (_wcsicmp(pwszValueName, L"DiscoveredKeyManagementServiceMachineName") == 0 ||
        _wcsicmp(pwszValueName, L"DiscoveredKeyManagementServiceMachinePort") == 0 ||
        _wcsicmp(pwszValueName, L"VLActivationInterval") == 0 ||
        _wcsicmp(pwszValueName, L"VLRenewalInterval") == 0) {
        DWORD act_iv = 120, ren_iv = 10080, kport = 1688;
        WCHAR khost[128];
        if (!spp_get_activation(pProductSkuId, nullptr, nullptr, &act_iv, &ren_iv, khost, &kport))
            return SL_E_VALUE_NOT_FOUND;
        if (_wcsicmp(pwszValueName, L"DiscoveredKeyManagementServiceMachineName") == 0) {
            if (!khost[0])
                return SL_E_VALUE_NOT_FOUND;
            SIZE_T cb = (wcslen(khost) + 1) * sizeof(WCHAR);
            WCHAR *out = (WCHAR *)LocalAlloc(LMEM_ZEROINIT, cb);
            if (!out)
                return E_OUTOFMEMORY;
            memcpy(out, khost, cb);
            if (peDataType)
                *peDataType = SL_DATA_SZ;
            *pcbValue = (UINT)cb;
            *ppbValue = (PBYTE)out;
            return S_OK;
        }
        DWORD *dv = (DWORD *)LocalAlloc(LMEM_ZEROINIT, sizeof(DWORD));
        if (!dv)
            return E_OUTOFMEMORY;
        if (_wcsicmp(pwszValueName, L"DiscoveredKeyManagementServiceMachinePort") == 0)
            *dv = kport;
        else if (_wcsicmp(pwszValueName, L"VLActivationInterval") == 0)
            *dv = act_iv;
        else
            *dv = ren_iv;
        if (peDataType)
            *peDataType = SL_DATA_DWORD;
        *pcbValue = sizeof(DWORD);
        *ppbValue = (PBYTE)dv;
        return S_OK;
    }

    char key_name[128];
    if (_wcsicmp(pwszValueName, L"Name") == 0)
        strcpy(key_name, "productName");
    else if (_wcsicmp(pwszValueName, L"Description") == 0)
        strcpy(key_name, "productDescription");
    else if (_wcsicmp(pwszValueName, L"ApplicationId") == 0)
        strcpy(key_name, "applicationId");
    else {
        int n = WideCharToMultiByte(CP_UTF8, 0, pwszValueName, -1, key_name, sizeof(key_name), nullptr, nullptr);
        if (n <= 0)
            return SL_E_VALUE_NOT_FOUND;
    }

    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, SPP_LICENSES_KEY, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return SL_E_VALUE_NOT_FOUND;
    DWORD value_count = 0, max_data = 0;
    if (RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &value_count, nullptr, &max_data,
                         nullptr, nullptr) != ERROR_SUCCESS ||
        value_count == 0 || max_data == 0) {
        RegCloseKey(key);
        return SL_E_VALUE_NOT_FOUND;
    }
    BYTE *buf = (BYTE *)HeapAlloc(GetProcessHeap(), 0, max_data + 1);
    if (!buf) {
        RegCloseKey(key);
        return E_OUTOFMEMORY;
    }
    HRESULT hr = SL_E_VALUE_NOT_FOUND;
    for (DWORD i = 0; i < value_count; i++) {
        WCHAR vname[64];
        DWORD vname_len = RTL_NUMBER_OF(vname);
        DWORD type = 0, data_len = max_data;
        if (RegEnumValueW(key, i, vname, &vname_len, nullptr, &type, buf, &data_len) != ERROR_SUCCESS ||
            type != REG_BINARY || data_len < 32)
            continue;
        buf[data_len] = 0;
        const char *sku_s = nullptr;
        SIZE_T sku_l = 0;
        GUID sku_g;
        if (!xrml_find_info((const char *)buf, data_len, "productSkuId", &sku_s, &sku_l) ||
            !str_to_guid_a(sku_s, sku_l, &sku_g) || memcmp(&sku_g, pProductSkuId, sizeof(GUID)) != 0)
            continue;
        const char *val_s = nullptr;
        SIZE_T val_l = 0;
        if (xrml_find_info((const char *)buf, data_len, key_name, &val_s, &val_l)) {
            int wlen = MultiByteToWideChar(CP_UTF8, 0, val_s, (int)val_l, nullptr, 0);
            if (wlen >= 0) {
                WCHAR *out = (WCHAR *)LocalAlloc(LMEM_ZEROINIT, (SIZE_T)(wlen + 1) * sizeof(WCHAR));
                if (!out) {
                    hr = E_OUTOFMEMORY;
                } else {
                    if (wlen > 0)
                        MultiByteToWideChar(CP_UTF8, 0, val_s, (int)val_l, out, wlen);
                    out[wlen] = 0;
                    if (peDataType)
                        *peDataType = SL_DATA_SZ;
                    *pcbValue = (UINT)((wlen + 1) * sizeof(WCHAR));
                    *ppbValue = (PBYTE)out;
                    hr = S_OK;
                }
            }
            break;
        }
    }
    HeapFree(GetProcessHeap(), 0, buf);
    RegCloseKey(key);
    return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetPKeyInformation(HSLC hSLC, const SLID *pPKeyId, PCWSTR pwszValueName,
                                                    SLDATATYPE *peDataType, UINT *pcbValue, PBYTE *ppbValue)
{
    if (pcbValue)
        *pcbValue = 0;
    if (ppbValue)
        *ppbValue = nullptr;
    return SL_E_VALUE_NOT_FOUND;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetLicenseInformation(HSLC hSLC, const SLID *pSLLicenseId, PCWSTR pwszValueName,
                                                       SLDATATYPE *peDataType, UINT *pcbValue, PBYTE *ppbValue)
{
    if (pcbValue)
        *pcbValue = 0;
    if (ppbValue)
        *ppbValue = nullptr;
    return SL_E_VALUE_NOT_FOUND;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetServiceInformation(HSLC hSLC, PCWSTR pwszValueName, SLDATATYPE *peDataType,
                                                       UINT *pcbValue, PBYTE *ppbValue)
{
    if (pcbValue)
        *pcbValue = 0;
    if (ppbValue)
        *ppbValue = nullptr;
    return SL_E_VALUE_NOT_FOUND;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetPolicyInformation(HSLC hSLC, PCWSTR pwszValueName, SLDATATYPE *peDataType,
                                                      UINT *pcbValue, PBYTE *ppbValue)
{
    if (pcbValue)
        *pcbValue = 0;
    if (ppbValue)
        *ppbValue = nullptr;
    return SL_E_VALUE_NOT_FOUND;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetPolicyInformationDWORD(HSLC hSLC, PCWSTR pwszValueName, DWORD *pdwValue)
{
    if (!pdwValue)
        return E_INVALIDARG;
    *pdwValue = 0;
    return SL_E_VALUE_NOT_FOUND;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetLicensingStatusInformation(HSLC hSLC, const SLID *pAppID, const SLID *pProductSkuId,
                                                               PCWSTR pwszRightName, UINT *pnStatusCount,
                                                               SL_LICENSING_STATUS **ppLicensingStatus)
{
    if (!hSLC || !pnStatusCount || !ppLicensingStatus)
        return E_INVALIDARG;
    *pnStatusCount = 0;
    *ppLicensingStatus = nullptr;
    UINT count = 0;
    SLID *skus = nullptr;
    HRESULT hr = enum_xrml_guids(TRUE, pAppID, pProductSkuId, &count, &skus);
    if (FAILED(hr) || count == 0)
        return hr;
    SL_LICENSING_STATUS *st = (SL_LICENSING_STATUS *)LocalAlloc(LMEM_ZEROINIT, count * sizeof(SL_LICENSING_STATUS));
    if (!st) {
        LocalFree(skus);
        return E_OUTOFMEMORY;
    }
    for (UINT i = 0; i < count; i++) {
        st[i].SkuId = skus[i];
        DWORD grace_min = 0;
        UINT64 exp = 0;
        if (spp_get_activation(&skus[i], &grace_min, &exp, nullptr, nullptr, nullptr, nullptr)) {
            st[i].eStatus = SL_LICENSING_STATUS_LICENSED;
            st[i].dwGraceTime = grace_min;
            st[i].dwTotalGraceDays = 180;
            st[i].hrReason = S_OK;
            st[i].qwValidityExpiration = exp;
        } else if (spp_sku_has_pkey(&skus[i], nullptr, nullptr)) {
            st[i].eStatus = SL_LICENSING_STATUS_IN_GRACE_PERIOD;
            st[i].dwGraceTime = 43200;
            st[i].dwTotalGraceDays = 30;
            st[i].hrReason = SL_REMAPPING_DF_OOB_GRACE;
            st[i].qwValidityExpiration = 0;
        } else {
            st[i].eStatus = SL_LICENSING_STATUS_UNLICENSED;
            st[i].hrReason = SL_E_PRODUCT_KEY_NOT_INSTALLED;
        }
    }
    LocalFree(skus);
    *pnStatusCount = count;
    *ppLicensingStatus = st;
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLConsumeRight(HSLC hSLC, const SLID *pAppId, const SLID *pProductSkuId,
                                              PCWSTR pwszRightName, PVOID pvReserved)
{
    if (!hSLC)
        return E_INVALIDARG;
    return S_OK;
}

typedef struct SPP_POLICY_CTX {
    BOOL has_app;
    SLID app_id;
    BOOL licensed;
} SPP_POLICY_CTX;

static BOOL xrml_find_policy(const char *xml, DWORD xml_len, const char *name, SLDATATYPE *type_out,
                             const char **val_out, SIZE_T *len_out)
{
    SIZE_T nlen = strlen(name);
    const char *p = xml;
    const char *end = xml + xml_len;
    while (p < end) {
        const char *tag = nullptr;
        SLDATATYPE dt = SL_DATA_NONE;
        for (const char *q = p; q + 15 < end; q++) {
            if (q[0] == '<' && q[1] == 's' && q[2] == 'l' && q[3] == ':' && q[4] == 'p' && q[5] == 'o' &&
                q[6] == 'l' && q[7] == 'i' && q[8] == 'c' && q[9] == 'y') {
                if (q[10] == 'I' && q[11] == 'n' && q[12] == 't') {
                    tag = q;
                    dt = SL_DATA_DWORD;
                    break;
                }
                if (q[10] == 'S' && q[11] == 't' && q[12] == 'r') {
                    tag = q;
                    dt = SL_DATA_SZ;
                    break;
                }
                if (q[10] == 'B' && q[11] == 'i' && q[12] == 'n') {
                    tag = q;
                    dt = SL_DATA_BINARY;
                    break;
                }
            }
        }
        if (!tag)
            return FALSE;
        const char *gt = tag + 13;
        while (gt < end && *gt != '>')
            gt++;
        if (gt >= end)
            return FALSE;
        const char *attr = tag + 13;
        BOOL matched = FALSE;
        while (attr + 7 + nlen <= gt) {
            if (attr[0] == 'n' && attr[1] == 'a' && attr[2] == 'm' && attr[3] == 'e' && attr[4] == '=' &&
                attr[5] == '"') {
                const char *v = attr + 6;
                if (v + nlen < gt && v[nlen] == '"' && _strnicmp(v, name, nlen) == 0) {
                    matched = TRUE;
                    break;
                }
            }
            attr++;
        }
        if (matched) {
            const char *vstart = gt + 1;
            const char *vend = vstart;
            while (vend < end && *vend != '<')
                vend++;
            *type_out = dt;
            *val_out = vstart;
            *len_out = (SIZE_T)(vend - vstart);
            return TRUE;
        }
        p = gt + 1;
    }
    return FALSE;
}

DECLSPEC_EXPORT HRESULT WINAPI SLLoadApplicationPolicies(const SLID *pApplicationId, const SLID *pProductSkuId,
                                                         DWORD dwFlags, HSLP *phPolicyContext)
{
    if (!phPolicyContext)
        return E_INVALIDARG;
    SPP_POLICY_CTX *ctx = (SPP_POLICY_CTX *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(SPP_POLICY_CTX));
    if (!ctx)
        return E_OUTOFMEMORY;
    if (pApplicationId) {
        ctx->has_app = TRUE;
        ctx->app_id = *pApplicationId;
    }
    if (pProductSkuId) {
        ctx->licensed = spp_get_activation(pProductSkuId, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    } else {
        UINT count = 0;
        SLID *skus = nullptr;
        if (SUCCEEDED(enum_xrml_guids(TRUE, pApplicationId, nullptr, &count, &skus)) && skus) {
            for (UINT i = 0; i < count; i++) {
                if (spp_get_activation(&skus[i], nullptr, nullptr, nullptr, nullptr, nullptr, nullptr)) {
                    ctx->licensed = TRUE;
                    break;
                }
            }
            LocalFree(skus);
        }
    }
    *phPolicyContext = (HSLP)ctx;
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLUnloadApplicationPolicies(HSLP hPolicyContext, DWORD dwFlags)
{
    if (!hPolicyContext)
        return E_INVALIDARG;
    if (hPolicyContext != SPP_POLICY_HANDLE)
        HeapFree(GetProcessHeap(), 0, hPolicyContext);
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetApplicationPolicy(HSLP hPolicyContext, PCWSTR pwszValueName, SLDATATYPE *peDataType,
                                                      UINT *pcbValue, PBYTE *ppbValue)
{
    if (pcbValue)
        *pcbValue = 0;
    if (ppbValue)
        *ppbValue = nullptr;
    if (!hPolicyContext || !pwszValueName || !pcbValue || !ppbValue)
        return E_INVALIDARG;
    if (hPolicyContext == SPP_POLICY_HANDLE)
        return SL_E_VALUE_NOT_FOUND;
    SPP_POLICY_CTX *ctx = (SPP_POLICY_CTX *)hPolicyContext;
    if (!ctx->licensed)
        return SL_E_VALUE_NOT_FOUND;

    char pname[256];
    if (WideCharToMultiByte(CP_UTF8, 0, pwszValueName, -1, pname, sizeof(pname), nullptr, nullptr) <= 1)
        return SL_E_VALUE_NOT_FOUND;

    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, SPP_LICENSES_KEY, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return SL_E_VALUE_NOT_FOUND;
    DWORD value_count = 0, max_data = 0;
    if (RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &value_count, nullptr, &max_data,
                         nullptr, nullptr) != ERROR_SUCCESS ||
        value_count == 0 || max_data == 0) {
        RegCloseKey(key);
        return SL_E_VALUE_NOT_FOUND;
    }
    BYTE *buf = (BYTE *)HeapAlloc(GetProcessHeap(), 0, max_data + 1);
    if (!buf) {
        RegCloseKey(key);
        return E_OUTOFMEMORY;
    }
    HRESULT hr = SL_E_VALUE_NOT_FOUND;
    for (DWORD i = 0; i < value_count; i++) {
        WCHAR vname[64];
        DWORD vlen = RTL_NUMBER_OF(vname), type = 0, dlen = max_data;
        if (RegEnumValueW(key, i, vname, &vlen, nullptr, &type, buf, &dlen) != ERROR_SUCCESS || type != REG_BINARY ||
            dlen < 32)
            continue;
        buf[dlen] = 0;
        if (ctx->has_app) {
            const char *app_s = nullptr;
            SIZE_T app_l = 0;
            GUID app_g;
            if (!xrml_find_info((const char *)buf, dlen, "applicationId", &app_s, &app_l) ||
                !str_to_guid_a(app_s, app_l, &app_g) || memcmp(&app_g, &ctx->app_id, sizeof(GUID)) != 0)
                continue;
        }
        SLDATATYPE dt = SL_DATA_NONE;
        const char *vs = nullptr;
        SIZE_T vl = 0;
        if (!xrml_find_policy((const char *)buf, dlen, pname, &dt, &vs, &vl))
            continue;
        if (dt == SL_DATA_DWORD) {
            DWORD val = 0;
            for (SIZE_T k = 0; k < vl && vs[k] >= '0' && vs[k] <= '9'; k++)
                val = val * 10 + (DWORD)(vs[k] - '0');
            DWORD *out = (DWORD *)LocalAlloc(LMEM_ZEROINIT, sizeof(DWORD));
            if (!out) {
                hr = E_OUTOFMEMORY;
            } else {
                *out = val;
                if (peDataType)
                    *peDataType = SL_DATA_DWORD;
                *pcbValue = sizeof(DWORD);
                *ppbValue = (PBYTE)out;
                hr = S_OK;
            }
            break;
        } else if (dt == SL_DATA_SZ) {
            int wlen = MultiByteToWideChar(CP_UTF8, 0, vs, (int)vl, nullptr, 0);
            if (wlen >= 0) {
                WCHAR *out = (WCHAR *)LocalAlloc(LMEM_ZEROINIT, (SIZE_T)(wlen + 1) * sizeof(WCHAR));
                if (!out) {
                    hr = E_OUTOFMEMORY;
                } else {
                    if (wlen > 0)
                        MultiByteToWideChar(CP_UTF8, 0, vs, (int)vl, out, wlen);
                    out[wlen] = 0;
                    if (peDataType)
                        *peDataType = SL_DATA_SZ;
                    *pcbValue = (UINT)((wlen + 1) * sizeof(WCHAR));
                    *ppbValue = (PBYTE)out;
                    hr = S_OK;
                }
            }
            break;
        } else if (dt == SL_DATA_BINARY) {
            size_t cap = (vl * 3) / 4 + 4;
            BYTE *out = (BYTE *)LocalAlloc(LMEM_ZEROINIT, cap);
            if (!out) {
                hr = E_OUTOFMEMORY;
            } else {
                size_t n = spp_b64_decode(vs, vl, out, cap);
                if (peDataType)
                    *peDataType = SL_DATA_BINARY;
                *pcbValue = (UINT)n;
                *ppbValue = out;
                hr = S_OK;
            }
            break;
        }
    }
    HeapFree(GetProcessHeap(), 0, buf);
    RegCloseKey(key);
    return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI SLPersistApplicationPolicies(const SLID *pApplicationId, const SLID *pProductSkuId,
                                                            DWORD dwFlags)
{
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLPersistRTSPayloadOverride(HSLC hSLC, const SLID *pApplicationId,
                                                           const SLID *pProductSkuId, BYTE *pbData, DWORD cbData)
{
    if (!hSLC)
        return E_INVALIDARG;
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetAuthenticationResult(HSLC hSLC, UINT *pcbValue, PBYTE *ppbValue)
{
    if (pcbValue)
        *pcbValue = 0;
    if (ppbValue)
        *ppbValue = nullptr;
    return SL_E_VALUE_NOT_FOUND;
}

DECLSPEC_EXPORT HRESULT WINAPI SLSetAuthenticationData(HSLC hSLC, UINT cbValue, const BYTE *pbValue)
{
    if (!hSLC)
        return E_INVALIDARG;
    return S_OK;
}

static BOOL spp_get_sku_vl_policy(const SLID *sku, GUID *app_out, GUID *kms_out, DWORD *req_count_out,
                                  DWORD *validity_min_out)
{
    *kms_out = *sku;
    *req_count_out = 5;
    *validity_min_out = 259200; /* 180 days */
    memset(app_out, 0, sizeof(*app_out));

    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, SPP_LICENSES_KEY, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return FALSE;
    DWORD value_count = 0, max_data = 0;
    if (RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &value_count, nullptr, &max_data,
                         nullptr, nullptr) != ERROR_SUCCESS ||
        value_count == 0 || max_data == 0) {
        RegCloseKey(key);
        return FALSE;
    }
    BYTE *buf = (BYTE *)HeapAlloc(GetProcessHeap(), 0, max_data + 1);
    if (!buf) {
        RegCloseKey(key);
        return FALSE;
    }
    BOOL found = FALSE;
    for (DWORD i = 0; i < value_count; i++) {
        WCHAR vname[64];
        DWORD vlen = RTL_NUMBER_OF(vname), type = 0, dlen = max_data;
        if (RegEnumValueW(key, i, vname, &vlen, nullptr, &type, buf, &dlen) != ERROR_SUCCESS || type != REG_BINARY ||
            dlen < 32)
            continue;
        buf[dlen] = 0;
        const char *sku_s = nullptr;
        SIZE_T sku_l = 0;
        GUID g;
        if (!xrml_find_info((const char *)buf, dlen, "productSkuId", &sku_s, &sku_l) ||
            !str_to_guid_a(sku_s, sku_l, &g) || memcmp(&g, sku, sizeof(GUID)) != 0)
            continue;
        const char *app_s = nullptr;
        SIZE_T app_l = 0;
        if (xrml_find_info((const char *)buf, dlen, "applicationId", &app_s, &app_l))
            str_to_guid_a(app_s, app_l, app_out);
        const char *vl_s = nullptr;
        SIZE_T vl_l = 0;
        if (xrml_find_info((const char *)buf, dlen, "vl:policy", &vl_s, &vl_l)) {
            uint8_t dec[64];
            size_t n = spp_b64_decode(vl_s, vl_l, dec, sizeof(dec));
            if (n >= 28) {
                DWORD rc = kms_get_u32(dec + 0);
                DWORD vm = kms_get_u32(dec + 4);
                if (rc > 0 && rc <= 100)
                    *req_count_out = rc;
                if (vm >= 1440)
                    *validity_min_out = vm;
                memcpy(kms_out, dec + 12, 16);
                found = TRUE;
                break;
            }
        }
        found = TRUE;
    }
    HeapFree(GetProcessHeap(), 0, buf);
    RegCloseKey(key);
    return found;
}

static void spp_get_or_create_cmid(GUID *cmid)
{
    WCHAR buf[64];
    if (spp_reg_read_str(SPP_REG_ROOT, L"ClientMachineID", buf, RTL_NUMBER_OF(buf)) && str_to_guid_w(buf, cmid))
        return;
    kms_random_bytes((uint8_t *)cmid, 16);
    cmid->Data3 = (WORD)((cmid->Data3 & 0x0FFF) | 0x4000);
    cmid->Data4[0] = (BYTE)((cmid->Data4[0] & 0x3F) | 0x80);
    WCHAR str[40];
    guid_to_str_lower(cmid, str);
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, SPP_REG_ROOT, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) ==
        ERROR_SUCCESS) {
        RegSetValueExW(key, L"ClientMachineID", 0, REG_SZ, (const BYTE *)str,
                       (DWORD)((wcslen(str) + 1) * sizeof(WCHAR)));
        RegCloseKey(key);
    }
}

DECLSPEC_EXPORT HRESULT WINAPI SLActivateProduct(HSLC hSLC, const SLID *pProductSkuId, UINT cbAppSpecificData,
                                                 const PVOID pvAppSpecificData, PVOID pActivationInfo,
                                                 PCWSTR pwszProxyServer, WORD wProxyPort)
{
    if (!hSLC || !pProductSkuId)
        return E_INVALIDARG;
    if (!spp_sku_has_pkey(pProductSkuId, nullptr, nullptr))
        return SL_E_PRODUCT_KEY_NOT_INSTALLED;

    WCHAR sku_str[40], sku_cfg[256];
    guid_to_str_lower(pProductSkuId, sku_str);
    _snwprintf(sku_cfg, RTL_NUMBER_OF(sku_cfg), L"%s\\%s", SPP_SKUCONFIG_KEY, sku_str);

    WCHAR kms_host[128];
    if (!spp_reg_read_str(sku_cfg, L"KeyManagementServiceName", kms_host, RTL_NUMBER_OF(kms_host)) &&
        !spp_reg_read_str(SPP_REG_ROOT, L"KeyManagementServiceName", kms_host, RTL_NUMBER_OF(kms_host)))
        return SL_E_KMS_SERVER_UNREACHABLE;
    if (!kms_host[0])
        return SL_E_KMS_SERVER_UNREACHABLE;

    DWORD kms_port = 1688;
    if (!spp_reg_read_dword(sku_cfg, L"KeyManagementServicePort", &kms_port))
        spp_reg_read_dword(SPP_REG_ROOT, L"KeyManagementServicePort", &kms_port);
    if (kms_port == 0 || kms_port > 65535)
        kms_port = 1688;

    GUID app_id, kms_id, cmid;
    DWORD req_count = 5, validity_min = 259200;
    spp_get_sku_vl_policy(pProductSkuId, &app_id, &kms_id, &req_count, &validity_min);
    spp_get_or_create_cmid(&cmid);

    SPP_KMS_RESULT res;
    HRESULT hr = SppKmsActivate(kms_host, (WORD)kms_port, &app_id, pProductSkuId, &kms_id, req_count, &cmid, &res);
    if (FAILED(hr))
        return hr;

    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    UINT64 now = ((UINT64)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    UINT64 exp = now + (UINT64)validity_min * 60ULL * 10000000ULL;

    WCHAR act_sub[256];
    _snwprintf(act_sub, RTL_NUMBER_OF(act_sub), L"%s\\%s", SPP_ACTIVATIONS_KEY, sku_str);
    HKEY ak = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, act_sub, 0, nullptr, 0, KEY_WRITE, nullptr, &ak, nullptr) ==
        ERROR_SUCCESS) {
        DWORD one = 1;
        RegSetValueExW(ak, L"Licensed", 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
        RegSetValueExW(ak, L"ActivatedAt", 0, REG_QWORD, (const BYTE *)&now, sizeof(now));
        RegSetValueExW(ak, L"ExpiresAt", 0, REG_QWORD, (const BYTE *)&exp, sizeof(exp));
        RegSetValueExW(ak, L"VLActivationInterval", 0, REG_DWORD, (const BYTE *)&res.VLActivationInterval,
                       sizeof(DWORD));
        RegSetValueExW(ak, L"VLRenewalInterval", 0, REG_DWORD, (const BYTE *)&res.VLRenewalInterval, sizeof(DWORD));
        RegSetValueExW(ak, L"KmsHost", 0, REG_SZ, (const BYTE *)kms_host,
                       (DWORD)((wcslen(kms_host) + 1) * sizeof(WCHAR)));
        RegSetValueExW(ak, L"KmsPort", 0, REG_DWORD, (const BYTE *)&kms_port, sizeof(kms_port));
        if (res.KmsPid[0])
            RegSetValueExW(ak, L"KmsPid", 0, REG_SZ, (const BYTE *)res.KmsPid,
                           (DWORD)((wcslen(res.KmsPid) + 1) * sizeof(WCHAR)));
        RegCloseKey(ak);
    }
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLReArm(HSLC hSLC, const SLID *pApplicationId, const SLID *pProductSkuId, DWORD dwFlags)
{
    if (!hSLC)
        return E_INVALIDARG;
    return SL_E_RIGHT_NOT_GRANTED;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGenerateOfflineInstallationId(HSLC hSLC, const SLID *pProductSkuId,
                                                               PWSTR *ppwszInstallationId)
{
    if (ppwszInstallationId)
        *ppwszInstallationId = nullptr;
    return SL_E_PRODUCT_KEY_NOT_INSTALLED;
}

DECLSPEC_EXPORT HRESULT WINAPI SLDepositOfflineConfirmationId(HSLC hSLC, const SLID *pProductSkuId,
                                                              PCWSTR pwszInstallationId, PCWSTR pwszConfirmationId)
{
    if (!hSLC || !pProductSkuId)
        return E_INVALIDARG;
    return SL_E_PRODUCT_KEY_NOT_INSTALLED;
}

DECLSPEC_EXPORT HRESULT WINAPI SLIsGenuineLocal(const SLID *pAppId, DWORD *pGenuineState, PVOID pUIOptions)
{
    if (!pAppId || !pGenuineState)
        return E_INVALIDARG;
    *pGenuineState = 1; /* SL_GEN_STATE_INVALID_LICENSE */
    UINT count = 0;
    SLID *skus = nullptr;
    if (SUCCEEDED(enum_xrml_guids(TRUE, pAppId, nullptr, &count, &skus)) && skus) {
        for (UINT i = 0; i < count; i++) {
            if (spp_get_activation(&skus[i], nullptr, nullptr, nullptr, nullptr, nullptr, nullptr)) {
                *pGenuineState = 0; /* SL_GEN_STATE_IS_GENUINE */
                break;
            }
        }
        LocalFree(skus);
    }
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetWindowsInformation(PCWSTR pwszValueName, SLDATATYPE *peDataType, UINT *pcbValue,
                                                       PBYTE *ppbValue)
{
    if (pcbValue)
        *pcbValue = 0;
    if (ppbValue)
        *ppbValue = nullptr;
    return SL_E_VALUE_NOT_FOUND;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetWindowsInformationDWORD(PCWSTR pwszValueName, DWORD *pdwValue)
{
    if (!pdwValue)
        return E_INVALIDARG;
    *pdwValue = 0;
    return SL_E_VALUE_NOT_FOUND;
}

DECLSPEC_EXPORT HRESULT WINAPI SLRegisterPlugin(HSLC hSLC, PCWSTR pwszPluginName, PCWSTR pwszPluginPath,
                                                BOOL fLoadOnDemand)
{
    if (!hSLC || !pwszPluginName)
        return E_INVALIDARG;
    return S_OK;
}
