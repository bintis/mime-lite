/*
 * WMI provider for SoftwareLicensingService and SoftwareLicensingProduct, backed by sppc.dll and the
 * SoftwareProtectionPlatform registry configuration.
 */
#include "wbemcore.h"
#include <mime/win32/wincrypt.h>
#include <mime/win32/winnls.h>
#include <mime/win32/wintrust.h>

__declspec(dllimport) BOOL WINAPI CheckTokenMembership(HANDLE token, PSID sid, PBOOL member);
__declspec(dllimport) BOOL WINAPI CreateWellKnownSid(int type, PSID domain, PSID sid, DWORD *size);
#define WIN_BUILTIN_ADMINISTRATORS_SID 26

#define SPP_REG_ROOT L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\SoftwareProtectionPlatform"
#define SPP_SKU_CFG_FMT L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\SoftwareProtectionPlatform\\MimeStore\\SkuConfig\\%s"

typedef PVOID HSLC;
typedef GUID SLID;

typedef struct SL_LICENSING_STATUS_WMI {
    SLID SkuId;
    DWORD eStatus;
    DWORD dwGraceTime;
    DWORD dwTotalGraceDays;
    HRESULT hrReason;
    UINT64 qwValidityExpiration;
} SL_LICENSING_STATUS_WMI;

typedef HRESULT(WINAPI *PFN_SLOpen)(HSLC *);
typedef HRESULT(WINAPI *PFN_SLClose)(HSLC);
typedef HRESULT(WINAPI *PFN_SLGetSLIDList)(HSLC, DWORD, const SLID *, DWORD, UINT *, SLID **);
typedef HRESULT(WINAPI *PFN_SLGetProductSkuInformation)(HSLC, const SLID *, PCWSTR, DWORD *, UINT *, PBYTE *);
typedef HRESULT(WINAPI *PFN_SLGetLicensingStatusInformation)(HSLC, const SLID *, const SLID *, PCWSTR, UINT *,
                                                             SL_LICENSING_STATUS_WMI **);
typedef HRESULT(WINAPI *PFN_SLInstallProofOfPurchase)(HSLC, PCWSTR, PCWSTR, UINT, PBYTE, SLID *);
typedef HRESULT(WINAPI *PFN_SLUninstallProofOfPurchase)(HSLC, const SLID *);
typedef HRESULT(WINAPI *PFN_SLActivateProduct)(HSLC, const SLID *, UINT, const PVOID, PVOID, PCWSTR, WORD);

static void put_val(WObj *o, const WCHAR *name, VARIANT *raw)
{
    WProp *p = wo_prop(o, name);
    if (!p)
        return;
    VARIANT v;
    wv_init(&v);
    if (SUCCEEDED(wv_coerce(&v, raw, p->type))) {
        VariantClear(&p->value);
        p->value = v;
    } else {
        VariantClear(&v);
    }
}

static void put_s(WObj *o, const WCHAR *name, const WCHAR *text)
{
    VARIANT v;
    VariantInit(&v);
    if (!text) {
        v.vt = VT_NULL;
    } else {
        v.vt = VT_BSTR;
        v.bstrVal = SysAllocString(text);
    }
    put_val(o, name, &v);
    VariantClear(&v);
}

static void put_u(WObj *o, const WCHAR *name, ULONGLONG n)
{
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_UI8;
    v.ullVal = n;
    put_val(o, name, &v);
    VariantClear(&v);
}

static void put_b(WObj *o, const WCHAR *name, BOOL b)
{
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BOOL;
    v.boolVal = b ? VARIANT_TRUE : VARIANT_FALSE;
    put_val(o, name, &v);
    VariantClear(&v);
}

static void guid_fmt_lower(const GUID *g, WCHAR out[40])
{
    _snwprintf(out, 40, L"%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", g->Data1, g->Data2, g->Data3,
               g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
}

static BOOL parse_guid(const WCHAR *s, GUID *g)
{
    if (!s)
        return FALSE;
    if (*s == L'{')
        s++;
    WCHAR braced[44];
    SIZE_T len = wcslen(s);
    if (len < 36)
        return FALSE;
    braced[0] = L'{';
    memcpy(braced + 1, s, 36 * sizeof(WCHAR));
    braced[37] = L'}';
    braced[38] = 0;
    return SUCCEEDED(CLSIDFromString(braced, g));
}

static WCHAR *reg_get_str(const WCHAR *subkey, const WCHAR *valname)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return nullptr;
    DWORD type = 0, cb = 0;
    WCHAR *out = nullptr;
    if (RegQueryValueExW(key, valname, nullptr, &type, nullptr, &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && cb >= sizeof(WCHAR)) {
        out = wb_alloc(cb + sizeof(WCHAR));
        if (out) {
            if (RegQueryValueExW(key, valname, nullptr, &type, (BYTE *)out, &cb) == ERROR_SUCCESS) {
                out[cb / sizeof(WCHAR)] = 0;
            } else {
                wb_free(out);
                out = nullptr;
            }
        }
    }
    RegCloseKey(key);
    return out;
}

static BOOL reg_get_dword(const WCHAR *subkey, const WCHAR *valname, DWORD *out)
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return FALSE;
    DWORD type = 0, cb = sizeof(DWORD), val = 0;
    BOOL ok = RegQueryValueExW(key, valname, nullptr, &type, (BYTE *)&val, &cb) == ERROR_SUCCESS && type == REG_DWORD;
    RegCloseKey(key);
    if (ok)
        *out = val;
    return ok;
}

static HRESULT reg_set_str(const WCHAR *subkey, const WCHAR *valname, const WCHAR *val)
{
    HKEY key = nullptr;
    LONG rc = RegCreateKeyExW(HKEY_LOCAL_MACHINE, subkey, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
    if (rc != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32((DWORD)rc);
    if (val && *val)
        rc = RegSetValueExW(key, valname, 0, REG_SZ, (const BYTE *)val, (DWORD)((wcslen(val) + 1) * sizeof(WCHAR)));
    else
        rc = RegDeleteValueW(key, valname);
    RegCloseKey(key);
    return (rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND) ? S_OK : HRESULT_FROM_WIN32((DWORD)rc);
}

static HRESULT reg_set_dword(const WCHAR *subkey, const WCHAR *valname, DWORD val, BOOL del)
{
    HKEY key = nullptr;
    LONG rc = RegCreateKeyExW(HKEY_LOCAL_MACHINE, subkey, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr);
    if (rc != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32((DWORD)rc);
    if (del)
        rc = RegDeleteValueW(key, valname);
    else
        rc = RegSetValueExW(key, valname, 0, REG_DWORD, (const BYTE *)&val, sizeof(val));
    RegCloseKey(key);
    return (rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND) ? S_OK : HRESULT_FROM_WIN32((DWORD)rc);
}

static WCHAR *get_in_str(WObj *in, const WCHAR *name)
{
    if (!in)
        return nullptr;
    WProp *p = wo_prop(in, name);
    if (!p || p->value.vt == VT_NULL || p->value.vt == VT_EMPTY)
        return nullptr;
    if (p->value.vt == VT_BSTR && p->value.bstrVal)
        return wb_wcsdup(p->value.bstrVal);
    VARIANT tmp;
    VariantInit(&tmp);
    WCHAR *res = nullptr;
    if (SUCCEEDED(VariantChangeType(&tmp, &p->value, 0, VT_BSTR)) && tmp.bstrVal)
        res = wb_wcsdup(tmp.bstrVal);
    VariantClear(&tmp);
    return res;
}

static BOOL get_in_u32(WObj *in, const WCHAR *name, DWORD *out)
{
    if (!in)
        return FALSE;
    WProp *p = wo_prop(in, name);
    if (!p || p->value.vt == VT_NULL || p->value.vt == VT_EMPTY)
        return FALSE;
    VARIANT tmp;
    VariantInit(&tmp);
    BOOL ok = SUCCEEDED(VariantChangeType(&tmp, &p->value, 0, VT_UI4));
    if (ok)
        *out = tmp.ulVal;
    VariantClear(&tmp);
    return ok;
}

/* Strip surrounding braces from a GUID string for WMI ApplicationId comparisons (OSPP.VBS compares lowercase without braces). */
static void normalize_guid_str(WCHAR *s)
{
    if (!s)
        return;
    SIZE_T len = wcslen(s);
    if (len >= 2 && s[0] == L'{' && s[len - 1] == L'}') {
        memmove(s, s + 1, (len - 2) * sizeof(WCHAR));
        s[len - 2] = 0;
    }
    for (WCHAR *p = s; *p; p++) {
        if (*p >= L'A' && *p <= L'Z')
            *p = (WCHAR)(*p - L'A' + L'a');
    }
}

/* ------------------------------------------------------------------ SoftwareLicensingService */

/* XrML uses an SPP-specific XML signature transform. Until we have a generic
 * verifier, accept only SHA-256-pinned payloads from the official LTSC 2024
 * ProPlus volume media (16.0.17932.21140, stream.x64.x-none.dat SHA-256
 * 01a69c4367def3490f9869dbf14f88b89283feed520a7c97e7b5a2b6983ae989).
 * These hashes exclude the UTF-8 BOM; no other content may change. Do not
 * trust a caller-supplied file or a writable copy in the installed Office tree. */
static const char office_volume_license_hashes[][65] = {
    "bfb84c184b8fa3b03475bed226141127b3eb4805fa12fb08707760fa0b58034f", /* KMS_Client_AE-ppd */
    "5c6ed543300356f45a16f50a4d835482aaa150a5c6df8d69bb67fcbbeb3aa462", /* KMS_Client_AE-ul-oob */
    "cde74373b3c981131b1d282866738c6ea29499e42ea909e12f735b42563232f7", /* KMS_Client_AE-ul */
    "e3c1ca124d6ed04c56bdf2ba533e7de6c13e99661c99ac5773da726d2e6a4e28", /* MAK_AE1-pl */
    "b5a7e16113f387c801b8c8b1cbc802dacf79f89c1cb2143d53571f7a3c6d75bd", /* MAK_AE1-ppd */
    "07dfa8948a5f750faaeeca44a097b43db63583f47ac86ca8e711c875fe0440af", /* MAK_AE1-ul-oob */
    "86f504a865b3673d5f51ce741c1b8c55c74ab67f252395547c007f2c6f5c9539", /* MAK_AE1-ul-phn */
    "5c1cd7595d8fc238c51bf64115c450fe7b1636187b61eac985ba0f549e2191ef", /* MAK_AE2-pl */
    "e96f9fd48601f561faeb94ba7b0b83beae155e31c9b5254a579c54c18ca81173", /* MAK_AE2-ppd */
    "d8afc7bb291bb750346d948e39e71b203faf4fc7c51726ef8e1fd634dab2fc6c", /* MAK_AE2-ul-oob */
    "433c56c8f7a490597b1cf02079b47d2f598a791a064a6fe52dfe6af844f2cf5c", /* MAK_AE2-ul-phn */
    "afcadd193b4e9593bf59017b6a90468b3d74ff04349495fabcee9724fc20e6a2", /* MAK_AE3-pl */
    "47146e6465ab2c88da402293e64447578c28e0a654855fc48b124c2aeb3a74c7", /* MAK_AE3-ppd */
    "387c82e002c64931670f7e034ae4e82d91de8344db319b2c445655baca3e533d", /* MAK_AE3-ul-oob */
    "d3b52b6f469299fc133b62a3bee1bf1f246d81ecf8493dfff1f5a294b209251b", /* MAK_AE3-ul-phn */
};

static HRESULT verify_license(const BYTE *xml, UINT size)
{
    BYTE hash[32];
    DWORD length = sizeof(hash);
    if (!CryptHashCertificate2(L"SHA256", 0, nullptr, xml, size, hash, &length))
        return HRESULT_FROM_WIN32(GetLastError());
    if (length != sizeof(hash))
        return E_FAIL;
    static const char hex[] = "0123456789abcdef";
    char digest[64];
    for (UINT i = 0; i < sizeof(hash); i++) {
        digest[2 * i] = hex[hash[i] >> 4];
        digest[2 * i + 1] = hex[hash[i] & 15];
    }
    for (UINT i = 0; i < RTL_NUMBER_OF(office_volume_license_hashes); i++) {
        if (memcmp(digest, office_volume_license_hashes[i], sizeof(digest)) == 0)
            return S_OK;
    }
    return TRUST_E_BAD_DIGEST;
}

static HRESULT install_license(WNs *ns, WObj *in, WObj **out)
{
    WProp *p = in ? wo_prop(in, L"License") : nullptr;
    if (!p || p->value.vt != VT_BSTR || !p->value.bstrVal)
        return WBEM_E_INVALID_METHOD_PARAMETERS;
    const WCHAR *license = p->value.bstrVal;
    UINT len = SysStringLen(p->value.bstrVal);
    if (len > 1024 * 1024)
        return WBEM_E_INVALID_METHOD_PARAMETERS;
    if (len && *license == 0xfeff) {
        license++;
        len--;
    }
    if (!len)
        return WBEM_E_INVALID_METHOD_PARAMETERS;
    for (UINT i = 0; i < len; i++) {
        if (!license[i])
            return WBEM_E_INVALID_METHOD_PARAMETERS;
    }

    BYTE sid[68];
    DWORD sid_size = sizeof(sid);
    BOOL admin = FALSE;
    if (!CreateWellKnownSid(WIN_BUILTIN_ADMINISTRATORS_SID, nullptr, sid, &sid_size) ||
        !CheckTokenMembership(nullptr, sid, &admin) || !admin)
        return WBEM_E_ACCESS_DENIED;

    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, license, len, nullptr, 0, nullptr, nullptr);
    if (!size)
        return HRESULT_FROM_WIN32(GetLastError());
    static const BYTE bom[] = {0xef, 0xbb, 0xbf};
    BYTE *xml = wb_alloc(sizeof(bom) + size);
    if (!xml)
        return E_OUTOFMEMORY;
    memcpy(xml, bom, sizeof(bom));
    HRESULT hr;
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, license, len, (char *)xml + sizeof(bom), size, nullptr,
                             nullptr))
        hr = HRESULT_FROM_WIN32(GetLastError());
    else
        hr = verify_license(xml + sizeof(bom), size);

    WObj *result = nullptr;
    if (SUCCEEDED(hr) && out) {
        WObj *cls = wr_find_class(ns, L"SoftwareLicensingService");
        WMeth *method = cls ? wo_meth(cls, L"InstallLicense") : nullptr;
        if (!method || !method->out)
            hr = WBEM_E_FAILED;
        else {
            result = wo_spawn(method->out);
            put_u(result, L"ReturnValue", 0);
        }
    }
    if (SUCCEEDED(hr)) {
        typedef HRESULT(WINAPI *Install)(HSLC, UINT, const BYTE *, SLID *);
        HMODULE sppc = LoadLibraryExW(L"sppc.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        PFN_SLOpen open = sppc ? (PFN_SLOpen)GetProcAddress(sppc, "SLOpen") : nullptr;
        PFN_SLClose close = sppc ? (PFN_SLClose)GetProcAddress(sppc, "SLClose") : nullptr;
        Install install = sppc ? (Install)GetProcAddress(sppc, "SLInstallLicense") : nullptr;
        if (!open || !close || !install)
            hr = WBEM_E_FAILED;
        else {
            HSLC context = nullptr;
            hr = open(&context);
            if (SUCCEEDED(hr)) {
                SLID id;
                hr = install(context, sizeof(bom) + size, xml, &id);
                close(context);
            }
        }
        if (sppc)
            FreeLibrary(sppc);
    }
    wb_free(xml);
    if (SUCCEEDED(hr) && out)
        *out = result;
    else if (result)
        wo_free(result);
    return hr;
}

BOOL wprov_spp_service_enum(WNs *ns, WObj *class_object, WEmit emit, void *context)
{
    WObj *o = wo_spawn(class_object);
    if (!o)
        return TRUE;
    put_s(o, L"Version", L"10.0.26300.9457");

    WCHAR *cmid = reg_get_str(SPP_REG_ROOT, L"ClientMachineID");
    if (cmid) {
        put_s(o, L"ClientMachineID", cmid);
        wb_free(cmid);
    }
    put_u(o, L"IsKeyManagementServiceMachine", 0);

    WCHAR *kms = reg_get_str(SPP_REG_ROOT, L"KeyManagementServiceName");
    if (kms) {
        put_s(o, L"KeyManagementServiceMachine", kms);
        wb_free(kms);
    }
    DWORD port = 0;
    if (reg_get_dword(SPP_REG_ROOT, L"KeyManagementServicePort", &port))
        put_u(o, L"KeyManagementServicePort", port);
    WCHAR *dom = reg_get_str(SPP_REG_ROOT, L"KeyManagementServiceLookupDomain");
    if (dom) {
        put_s(o, L"KeyManagementServiceLookupDomain", dom);
        wb_free(dom);
    }
    put_u(o, L"VLActivationInterval", 120);
    put_u(o, L"VLRenewalInterval", 10080);
    put_u(o, L"RemainingWindowsReArmCount", 1000);
    put_u(o, L"RequiredClientCount", 5);
    put_b(o, L"KeyManagementServiceHostCaching", TRUE);

    BOOL more = emit(context, o);
    wo_free(o);
    return more;
}

HRESULT wprov_spp_service_method(WNs *ns, const WCHAR *key, const WCHAR *method, WObj *in, WObj **out)
{
    if (wb_eq(method, L"InstallLicense"))
        return install_license(ns, in, out);
    HRESULT hr = S_OK;
    if (wb_eq(method, L"InstallProductKey")) {
        WCHAR *pkey = get_in_str(in, L"ProductKey");
        if (!pkey || !*pkey) {
            wb_free(pkey);
            return (HRESULT)0xC004F014L;
        }
        HMODULE sppc = LoadLibraryW(L"sppc.dll");
        PFN_SLOpen pOpen = sppc ? (PFN_SLOpen)(void *)GetProcAddress(sppc, "SLOpen") : nullptr;
        PFN_SLClose pClose = sppc ? (PFN_SLClose)(void *)GetProcAddress(sppc, "SLClose") : nullptr;
        PFN_SLInstallProofOfPurchase pInst =
            sppc ? (PFN_SLInstallProofOfPurchase)(void *)GetProcAddress(sppc, "SLInstallProofOfPurchase") : nullptr;
        HSLC hslc = nullptr;
        if (!pOpen || !pClose || !pInst) {
            hr = WBEM_E_FAILED;
        } else if (SUCCEEDED(hr = pOpen(&hslc))) {
            SLID pid;
            hr = pInst(hslc, L"msft:rm/algorithm/pkey/2009", pkey, 0, nullptr, &pid);
            pClose(hslc);
        }
        wb_free(pkey);
    } else if (wb_eq(method, L"RefreshLicenseStatus")) {
        hr = S_OK;
    } else if (wb_eq(method, L"SetKeyManagementServiceMachine")) {
        WCHAR *host = get_in_str(in, L"MachineName");
        hr = reg_set_str(SPP_REG_ROOT, L"KeyManagementServiceName", host ? host : L"");
        wb_free(host);
    } else if (wb_eq(method, L"SetKeyManagementServicePort")) {
        DWORD port = 0;
        if (!get_in_u32(in, L"PortNumber", &port) || port == 0 || port > 65535)
            hr = E_INVALIDARG;
        else
            hr = reg_set_dword(SPP_REG_ROOT, L"KeyManagementServicePort", port, FALSE);
    } else if (wb_eq(method, L"ClearKeyManagementServiceMachine")) {
        hr = reg_set_str(SPP_REG_ROOT, L"KeyManagementServiceName", nullptr);
    } else if (wb_eq(method, L"ClearKeyManagementServicePort")) {
        hr = reg_set_dword(SPP_REG_ROOT, L"KeyManagementServicePort", 0, TRUE);
    } else if (wb_eq(method, L"SetKeyManagementServiceLookupDomain")) {
        WCHAR *dom = get_in_str(in, L"DomainName");
        hr = reg_set_str(SPP_REG_ROOT, L"KeyManagementServiceLookupDomain", dom ? dom : L"");
        wb_free(dom);
    } else if (wb_eq(method, L"ClearKeyManagementServiceLookupDomain")) {
        hr = reg_set_str(SPP_REG_ROOT, L"KeyManagementServiceLookupDomain", nullptr);
    } else if (wb_eq(method, L"SetVLActivationTypeEnabled")) {
        DWORD v = 0;
        if (get_in_u32(in, L"ActivationType", &v))
            hr = reg_set_dword(SPP_REG_ROOT, L"VLActivationTypeEnabled", v, FALSE);
    } else if (wb_eq(method, L"ClearVLActivationTypeEnabled")) {
        hr = reg_set_dword(SPP_REG_ROOT, L"VLActivationTypeEnabled", 0, TRUE);
    } else if (wb_eq(method, L"DisableKeyManagementServiceHostCaching")) {
        hr = S_OK;
    } else {
        return WBEM_E_INVALID_METHOD;
    }
    if (SUCCEEDED(hr) && out)
        *out = wo_new(FALSE, L"__PARAMETERS", nullptr);
    return hr;
}

/* ------------------------------------------------------------------ SoftwareLicensingProduct */

static WCHAR *sl_sku_str(PFN_SLGetProductSkuInformation pGet, HSLC hslc, const SLID *sku, const WCHAR *valname)
{
    DWORD dtype = 0;
    UINT cb = 0;
    PBYTE pb = nullptr;
    if (FAILED(pGet(hslc, sku, valname, &dtype, &cb, &pb)) || !pb)
        return nullptr;
    WCHAR *res = nullptr;
    if (dtype == REG_SZ && cb >= sizeof(WCHAR)) {
        res = wb_wcsdup((const WCHAR *)pb);
    }
    LocalFree(pb);
    return res;
}

static BOOL sl_sku_dword(PFN_SLGetProductSkuInformation pGet, HSLC hslc, const SLID *sku, const WCHAR *valname,
                         DWORD *out)
{
    DWORD dtype = 0;
    UINT cb = 0;
    PBYTE pb = nullptr;
    if (FAILED(pGet(hslc, sku, valname, &dtype, &cb, &pb)) || !pb)
        return FALSE;
    BOOL ok = (dtype == REG_DWORD && cb >= sizeof(DWORD));
    if (ok)
        *out = *(const DWORD *)pb;
    LocalFree(pb);
    return ok;
}

BOOL wprov_spp_product_enum(WNs *ns, WObj *class_object, WEmit emit, void *context)
{
    HMODULE sppc = LoadLibraryW(L"sppc.dll");
    if (!sppc)
        return TRUE;
    PFN_SLOpen pOpen = (PFN_SLOpen)(void *)GetProcAddress(sppc, "SLOpen");
    PFN_SLClose pClose = (PFN_SLClose)(void *)GetProcAddress(sppc, "SLClose");
    PFN_SLGetSLIDList pList = (PFN_SLGetSLIDList)(void *)GetProcAddress(sppc, "SLGetSLIDList");
    PFN_SLGetProductSkuInformation pSkuInfo =
        (PFN_SLGetProductSkuInformation)(void *)GetProcAddress(sppc, "SLGetProductSkuInformation");
    PFN_SLGetLicensingStatusInformation pStatus =
        (PFN_SLGetLicensingStatusInformation)(void *)GetProcAddress(sppc, "SLGetLicensingStatusInformation");
    if (!pOpen || !pClose || !pList || !pSkuInfo || !pStatus)
        return TRUE;

    HSLC hslc = nullptr;
    if (FAILED(pOpen(&hslc)))
        return TRUE;

    UINT count = 0;
    SLID *skus = nullptr;
    BOOL more = TRUE;
    if (SUCCEEDED(pList(hslc, 1 /* SL_ID_PRODUCT_SKU */, nullptr, 1 /* SL_ID_PRODUCT_SKU */, &count, &skus)) && skus) {
        for (UINT i = 0; i < count && more; i++) {
            WObj *o = wo_spawn(class_object);
            if (!o)
                break;
            WCHAR id_str[40];
            guid_fmt_lower(&skus[i], id_str);
            put_s(o, L"ID", id_str);

            WCHAR *name = sl_sku_str(pSkuInfo, hslc, &skus[i], L"Name");
            WCHAR *desc = sl_sku_str(pSkuInfo, hslc, &skus[i], L"Description");
            WCHAR *appid = sl_sku_str(pSkuInfo, hslc, &skus[i], L"ApplicationId");
            if (appid)
                normalize_guid_str(appid);
            put_s(o, L"Name", name);
            put_s(o, L"Description", desc);
            put_s(o, L"ApplicationId", appid);
            wb_free(name);
            wb_free(desc);
            wb_free(appid);

            WCHAR *ppk = sl_sku_str(pSkuInfo, hslc, &skus[i], L"PartialProductKey");
            WCHAR *pkid = sl_sku_str(pSkuInfo, hslc, &skus[i], L"ProductKeyID");
            if (ppk && *ppk)
                put_s(o, L"PartialProductKey", ppk);
            if (pkid && *pkid) {
                put_s(o, L"ProductKeyID", pkid);
                put_s(o, L"ProductKeyID2", pkid);
            }
            wb_free(ppk);
            wb_free(pkid);

            put_b(o, L"LicenseIsAddon", FALSE);

            /* Licensing status from sppc.dll */
            UINT st_count = 0;
            SL_LICENSING_STATUS_WMI *st = nullptr;
            if (SUCCEEDED(pStatus(hslc, nullptr, &skus[i], nullptr, &st_count, &st)) && st && st_count > 0) {
                put_u(o, L"LicenseStatus", st[0].eStatus);
                put_u(o, L"LicenseStatusReason", (DWORD)st[0].hrReason);
                put_u(o, L"GracePeriodRemaining", st[0].dwGraceTime);
                LocalFree(st);
            } else {
                put_u(o, L"LicenseStatus", 0);
                put_u(o, L"LicenseStatusReason", 0xC004F014u);
                put_u(o, L"GracePeriodRemaining", 0);
            }

            /* KMS host/port (per-SKU override falls back to service-level) */
            WCHAR sku_cfg[256];
            _snwprintf(sku_cfg, RTL_NUMBER_OF(sku_cfg), SPP_SKU_CFG_FMT, id_str);
            WCHAR *kms = reg_get_str(sku_cfg, L"KeyManagementServiceName");
            if (!kms)
                kms = reg_get_str(SPP_REG_ROOT, L"KeyManagementServiceName");
            if (kms) {
                put_s(o, L"KeyManagementServiceMachine", kms);
                wb_free(kms);
            }
            DWORD port = 0;
            if (!reg_get_dword(sku_cfg, L"KeyManagementServicePort", &port))
                reg_get_dword(SPP_REG_ROOT, L"KeyManagementServicePort", &port);
            if (port)
                put_u(o, L"KeyManagementServicePort", port);
            else
                put_u(o, L"KeyManagementServicePort", 1688);

            WCHAR *dkms = sl_sku_str(pSkuInfo, hslc, &skus[i], L"DiscoveredKeyManagementServiceMachineName");
            if (dkms) {
                put_s(o, L"DiscoveredKeyManagementServiceMachineName", dkms);
                wb_free(dkms);
            }
            DWORD dport = 0;
            if (sl_sku_dword(pSkuInfo, hslc, &skus[i], L"DiscoveredKeyManagementServiceMachinePort", &dport))
                put_u(o, L"DiscoveredKeyManagementServiceMachinePort", dport);

            DWORD act_iv = 120, ren_iv = 10080;
            sl_sku_dword(pSkuInfo, hslc, &skus[i], L"VLActivationInterval", &act_iv);
            sl_sku_dword(pSkuInfo, hslc, &skus[i], L"VLRenewalInterval", &ren_iv);
            put_u(o, L"VLActivationInterval", act_iv);
            put_u(o, L"VLRenewalInterval", ren_iv);
            put_u(o, L"VLActivationType", 2 /* KMS */);
            put_u(o, L"VLActivationTypeEnabled", 0 /* All */);

            more = emit(context, o);
            wo_free(o);
        }
        LocalFree(skus);
    }
    pClose(hslc);
    return more;
}

HRESULT wprov_spp_product_method(WNs *ns, const WCHAR *key, const WCHAR *method, WObj *in, WObj **out)
{
    if (!key || !*key)
        return WBEM_E_INVALID_OBJECT_PATH;
    WCHAR sku_lower[64];
    _snwprintf(sku_lower, RTL_NUMBER_OF(sku_lower), L"%s", key);
    sku_lower[RTL_NUMBER_OF(sku_lower) - 1] = 0;
    normalize_guid_str(sku_lower);

    WCHAR sku_cfg[256];
    _snwprintf(sku_cfg, RTL_NUMBER_OF(sku_cfg), SPP_SKU_CFG_FMT, sku_lower);

    HRESULT hr = S_OK;
    if (wb_eq(method, L"SetKeyManagementServiceMachine")) {
        WCHAR *host = get_in_str(in, L"MachineName");
        hr = reg_set_str(sku_cfg, L"KeyManagementServiceName", host ? host : L"");
        if (SUCCEEDED(hr))
            reg_set_str(SPP_REG_ROOT, L"KeyManagementServiceName", host ? host : L"");
        wb_free(host);
    } else if (wb_eq(method, L"SetKeyManagementServicePort")) {
        DWORD port = 0;
        if (!get_in_u32(in, L"PortNumber", &port) || port == 0 || port > 65535)
            hr = E_INVALIDARG;
        else {
            hr = reg_set_dword(sku_cfg, L"KeyManagementServicePort", port, FALSE);
            if (SUCCEEDED(hr))
                reg_set_dword(SPP_REG_ROOT, L"KeyManagementServicePort", port, FALSE);
        }
    } else if (wb_eq(method, L"ClearKeyManagementServiceMachine")) {
        hr = reg_set_str(sku_cfg, L"KeyManagementServiceName", nullptr);
        reg_set_str(SPP_REG_ROOT, L"KeyManagementServiceName", nullptr);
    } else if (wb_eq(method, L"ClearKeyManagementServicePort")) {
        hr = reg_set_dword(sku_cfg, L"KeyManagementServicePort", 0, TRUE);
        reg_set_dword(SPP_REG_ROOT, L"KeyManagementServicePort", 0, TRUE);
    } else if (wb_eq(method, L"SetKeyManagementServiceLookupDomain")) {
        WCHAR *dom = get_in_str(in, L"DomainName");
        hr = reg_set_str(sku_cfg, L"KeyManagementServiceLookupDomain", dom ? dom : L"");
        wb_free(dom);
    } else if (wb_eq(method, L"ClearKeyManagementServiceLookupDomain")) {
        hr = reg_set_str(sku_cfg, L"KeyManagementServiceLookupDomain", nullptr);
    } else if (wb_eq(method, L"SetVLActivationTypeEnabled")) {
        DWORD v = 0;
        if (get_in_u32(in, L"ActivationType", &v))
            hr = reg_set_dword(sku_cfg, L"VLActivationTypeEnabled", v, FALSE);
    } else if (wb_eq(method, L"ClearVLActivationTypeEnabled")) {
        hr = reg_set_dword(sku_cfg, L"VLActivationTypeEnabled", 0, TRUE);
    } else if (wb_eq(method, L"Activate")) {
        SLID skuid;
        if (!parse_guid(sku_lower, &skuid))
            return E_INVALIDARG;
        HMODULE sppc = LoadLibraryW(L"sppc.dll");
        PFN_SLOpen pOpen = sppc ? (PFN_SLOpen)(void *)GetProcAddress(sppc, "SLOpen") : nullptr;
        PFN_SLClose pClose = sppc ? (PFN_SLClose)(void *)GetProcAddress(sppc, "SLClose") : nullptr;
        PFN_SLActivateProduct pAct =
            sppc ? (PFN_SLActivateProduct)(void *)GetProcAddress(sppc, "SLActivateProduct") : nullptr;
        HSLC hslc = nullptr;
        if (!pOpen || !pClose || !pAct) {
            hr = WBEM_E_FAILED;
        } else if (SUCCEEDED(hr = pOpen(&hslc))) {
            hr = pAct(hslc, &skuid, 0, nullptr, nullptr, nullptr, 0);
            pClose(hslc);
        }
    } else if (wb_eq(method, L"UninstallProductKey")) {
        WCHAR *pkid_str = get_in_str(in, L"ProductKeyID");
        SLID pid, skuid;
        BOOL has_pid = pkid_str && parse_guid(pkid_str, &pid);
        HMODULE sppc = LoadLibraryW(L"sppc.dll");
        PFN_SLOpen pOpen = sppc ? (PFN_SLOpen)(void *)GetProcAddress(sppc, "SLOpen") : nullptr;
        PFN_SLClose pClose = sppc ? (PFN_SLClose)(void *)GetProcAddress(sppc, "SLClose") : nullptr;
        PFN_SLGetProductSkuInformation pSkuInfo =
            sppc ? (PFN_SLGetProductSkuInformation)(void *)GetProcAddress(sppc, "SLGetProductSkuInformation") : nullptr;
        PFN_SLUninstallProofOfPurchase pUninst =
            sppc ? (PFN_SLUninstallProofOfPurchase)(void *)GetProcAddress(sppc, "SLUninstallProofOfPurchase") : nullptr;
        HSLC hslc = nullptr;
        if (!pOpen || !pClose || !pUninst) {
            hr = WBEM_E_FAILED;
        } else if (!has_pid && (!parse_guid(sku_lower, &skuid) || !pSkuInfo)) {
            hr = E_INVALIDARG;
        } else if (SUCCEEDED(hr = pOpen(&hslc))) {
            if (!has_pid) {
                WCHAR *sku_pkid = sl_sku_str(pSkuInfo, hslc, &skuid, L"ProductKeyID");
                has_pid = sku_pkid && parse_guid(sku_pkid, &pid);
                wb_free(sku_pkid);
            }
            hr = has_pid ? pUninst(hslc, &pid) : (HRESULT)0xC004F014L;
            pClose(hslc);
        }
        wb_free(pkid_str);
    } else if (wb_eq(method, L"DepositOfflineConfirmationId")) {
        hr = (HRESULT)0xC004F014L;
    } else {
        return WBEM_E_INVALID_METHOD;
    }
    if (SUCCEEDED(hr) && out)
        *out = wo_new(FALSE, L"__PARAMETERS", nullptr);
    return hr;
}
