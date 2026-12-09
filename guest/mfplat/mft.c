/*
 * Media Foundation transform enumeration (MFTEnum / MFTEnumEx / MFTEnum2) and MFT IMFActivate.
 *
 * Reads registered transforms from HKCR\MediaFoundation\Transforms\Categories\<category> and
 * HKCR\MediaFoundation\Transforms\<clsid>, filters by enum flags and input/output media types,
 * and gates Mime's host-backed software decoders on real MIME_HC_CODEC capabilities so:
 * - hosts without FFmpeg never advertise unavailable decoders;
 * - MFT_ENUM_FLAG_HARDWARE-only queries never receive software decoders, preserving hardware-first
 *   decoder selection (D3D11/DXVA2/Vulkan Video);
 * - non-media paths pay zero resident startup cost (device probe runs lazily on first MFTEnum*).
 */
#include "mfplat_private.h"
#include <mime/codec.h>
#include <mime/ntapi.h>

#ifndef KEY_BASIC_INFORMATION_CLASS
#define KEY_BASIC_INFORMATION_CLASS 0u
#define KEY_VALUE_PARTIAL_INFORMATION_CLASS 2u
#endif

typedef struct MftKeyBasicInfo {
    LARGE_INTEGER LastWriteTime;
    ULONG TitleIndex;
    ULONG NameLength;
    WCHAR Name[1];
} MftKeyBasicInfo;

typedef struct MftKeyValuePartialInfo {
    ULONG TitleIndex;
    ULONG Type;
    ULONG DataLength;
    UCHAR Data[1];
} MftKeyValuePartialInfo;

typedef struct MftShutdown MftShutdown;
typedef struct MftShutdownVtbl {
    MIME_IUNKNOWN_METHODS(MftShutdown)
    HRESULT(STDMETHODCALLTYPE *Shutdown)(MftShutdown *This);
    HRESULT(STDMETHODCALLTYPE *GetShutdownStatus)(MftShutdown *This, DWORD *status);
} MftShutdownVtbl;
struct MftShutdown {
    const MftShutdownVtbl *lpVtbl;
};
static const GUID IID_IMFShutdown_LOCAL = {
    0x97EC2EA4, 0x0E42, 0x4937, {0x97, 0xAC, 0x9D, 0x6D, 0x32, 0x88, 0x24, 0xE1}};

static const CLSID CLSID_CMSH264DecoderMFT_LOCAL = {
    0x62CE7E72, 0x4C71, 0x4D20, {0xB1, 0x5D, 0x45, 0x28, 0x31, 0xA8, 0x7D, 0x9D}};
static const CLSID CLSID_CMSAACDecMFT_LOCAL = {
    0x32D186A7, 0x218F, 0x4C75, {0x88, 0x76, 0xDD, 0x77, 0x27, 0x3A, 0x89, 0x99}};
static const GUID GUID_ZERO = {};

/* ------------------------------------------------------------------ host capability probe */

static volatile LONG g_caps_probed;
static ULONG g_host_caps;

static ULONG query_host_codec_caps(void)
{
    if (InterlockedCompareExchange(&g_caps_probed, 0, 0) == 2)
        return g_host_caps;

    ULONG caps = 0;
    HANDLE dev = CreateFileW(MIME_CODEC_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             nullptr, OPEN_EXISTING, 0, nullptr);
    if (dev != INVALID_HANDLE_VALUE) {
        DWORD got = 0;
        ULONG val = 0;
        if (DeviceIoControl(dev, IOCTL_MIME_CODEC_CAPS, nullptr, 0, &val, sizeof(val), &got, nullptr) &&
            got >= sizeof(ULONG))
            caps = val;
        CloseHandle(dev);
    }
    g_host_caps = caps;
    InterlockedExchange(&g_caps_probed, 2);
    return caps;
}

static BOOL transform_host_supported(const CLSID *clsid)
{
    if (IsEqualGUID(clsid, &CLSID_CMSH264DecoderMFT_LOCAL))
        return (query_host_codec_caps() & MIME_CODEC_CAP_H264) != 0;
    if (IsEqualGUID(clsid, &CLSID_CMSAACDecMFT_LOCAL))
        return (query_host_codec_caps() & MIME_CODEC_CAP_AAC) != 0;
    return TRUE;
}

/* ------------------------------------------------------------------ GUID helpers */

static int hex_val(WCHAR c)
{
    if (c >= L'0' && c <= L'9')
        return c - L'0';
    if (c >= L'a' && c <= L'f')
        return 10 + (c - L'a');
    if (c >= L'A' && c <= L'F')
        return 10 + (c - L'A');
    return -1;
}

static BOOL parse_hex_u32(const WCHAR *s, int digits, UINT32 *out)
{
    UINT32 v = 0;
    for (int i = 0; i < digits; i++) {
        int d = hex_val(s[i]);
        if (d < 0)
            return FALSE;
        v = (v << 4) | (UINT32)d;
    }
    *out = v;
    return TRUE;
}

/* Parses xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx with or without enclosing braces. */
static BOOL parse_guid_w(const WCHAR *s, GUID *out)
{
    if (!s)
        return FALSE;
    if (*s == L'{')
        s++;
    UINT32 d1 = 0, d2 = 0, d3 = 0, b = 0;
    if (!parse_hex_u32(s, 8, &d1) || s[8] != L'-')
        return FALSE;
    if (!parse_hex_u32(s + 9, 4, &d2) || s[13] != L'-')
        return FALSE;
    if (!parse_hex_u32(s + 14, 4, &d3) || s[18] != L'-')
        return FALSE;
    out->Data1 = d1;
    out->Data2 = (USHORT)d2;
    out->Data3 = (USHORT)d3;
    if (!parse_hex_u32(s + 19, 2, &b))
        return FALSE;
    out->Data4[0] = (BYTE)b;
    if (!parse_hex_u32(s + 21, 2, &b) || s[23] != L'-')
        return FALSE;
    out->Data4[1] = (BYTE)b;
    for (int i = 0; i < 6; i++) {
        if (!parse_hex_u32(s + 24 + i * 2, 2, &b))
            return FALSE;
        out->Data4[2 + i] = (BYTE)b;
    }
    return TRUE;
}

static void format_guid_bare_lower(const GUID *g, WCHAR out[37])
{
    static const WCHAR hex[] = L"0123456789abcdef";
    UINT32 parts[3] = {g->Data1, g->Data2, g->Data3};
    int lens[3] = {8, 4, 4};
    int p = 0;
    for (int k = 0; k < 3; k++) {
        for (int i = lens[k] - 1; i >= 0; i--)
            out[p++] = hex[(parts[k] >> (i * 4)) & 0xF];
        out[p++] = L'-';
    }
    for (int i = 0; i < 2; i++) {
        out[p++] = hex[(g->Data4[i] >> 4) & 0xF];
        out[p++] = hex[g->Data4[i] & 0xF];
    }
    out[p++] = L'-';
    for (int i = 2; i < 8; i++) {
        out[p++] = hex[(g->Data4[i] >> 4) & 0xF];
        out[p++] = hex[g->Data4[i] & 0xF];
    }
    out[p] = 0;
}

/* ------------------------------------------------------------------ MFT IMFActivate */

typedef struct MftActivate {
    MfObject base;
    CRITICAL_SECTION lock;
    CLSID clsid;
    IUnknown *instance;
} MftActivate;

static MftActivate *from_activate(IMFActivate *iface)
{
    return (MftActivate *)iface;
}

static void mft_activate_destroy(MfObject *object)
{
    MftActivate *a = (MftActivate *)object;
    if (a->instance) {
        a->instance->lpVtbl->Release(a->instance);
        a->instance = nullptr;
    }
    DeleteCriticalSection(&a->lock);
}

static const GUID *const MFT_ACTIVATE_IIDS[] = {&IID_IMFActivate, nullptr};
static const MfClass MFT_ACTIVATE_CLASS = {MFT_ACTIVATE_IIDS, mft_activate_destroy};

static HRESULT STDMETHODCALLTYPE mft_activate_object(IMFActivate *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    MftActivate *a = from_activate(iface);
    EnterCriticalSection(&a->lock);
    HRESULT hr = S_OK;
    if (!a->instance) {
        hr = CoCreateInstance(&a->clsid, nullptr, CLSCTX_INPROC_SERVER, &IID_IUnknown, (void **)&a->instance);
    }
    if (SUCCEEDED(hr) && a->instance)
        hr = a->instance->lpVtbl->QueryInterface(a->instance, riid, out);
    LeaveCriticalSection(&a->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE mft_shutdown_object(IMFActivate *iface)
{
    MftActivate *a = from_activate(iface);
    EnterCriticalSection(&a->lock);
    IUnknown *inst = a->instance;
    a->instance = nullptr;
    LeaveCriticalSection(&a->lock);
    if (!inst)
        return S_OK;
    MftShutdown *sd = nullptr;
    HRESULT hr = S_OK;
    if (SUCCEEDED(inst->lpVtbl->QueryInterface(inst, &IID_IMFShutdown_LOCAL, (void **)&sd)) && sd) {
        hr = sd->lpVtbl->Shutdown(sd);
        sd->lpVtbl->Release(sd);
    }
    inst->lpVtbl->Release(inst);
    return hr;
}

static HRESULT STDMETHODCALLTYPE mft_detach_object(IMFActivate *iface)
{
    MftActivate *a = from_activate(iface);
    EnterCriticalSection(&a->lock);
    IUnknown *inst = a->instance;
    a->instance = nullptr;
    LeaveCriticalSection(&a->lock);
    if (inst)
        inst->lpVtbl->Release(inst);
    return S_OK;
}

typedef struct MftActivateVtbl {
    IMFAttributesVtbl attrs;
    HRESULT(STDMETHODCALLTYPE *ActivateObject)(IMFActivate *This, REFIID riid, void **ppv);
    HRESULT(STDMETHODCALLTYPE *ShutdownObject)(IMFActivate *This);
    HRESULT(STDMETHODCALLTYPE *DetachObject)(IMFActivate *This);
} MftActivateVtbl;

static const MftActivateVtbl MFT_ACTIVATE_VTBL = {
    MF_ATTRIBUTES_VTBL,
    mft_activate_object,
    mft_shutdown_object,
    mft_detach_object,
};

static HRESULT create_mft_activate(const CLSID *clsid, const GUID *category, UINT32 mft_flags, const WCHAR *friendly,
                                   const BYTE *in_blob, UINT32 in_size, const BYTE *out_blob, UINT32 out_size,
                                   IMFActivate **out)
{
    MftActivate *a = MfAllocZero(sizeof(*a));
    if (!a)
        return E_OUTOFMEMORY;
    InitializeCriticalSection(&a->lock);
    a->clsid = *clsid;
    HRESULT hr = MfObjectInit(&a->base, &MFT_ACTIVATE_VTBL, &MFT_ACTIVATE_CLASS, 8);
    if (FAILED(hr)) {
        DeleteCriticalSection(&a->lock);
        MfFree(a);
        return hr;
    }
    IMFAttributes *attrs = (IMFAttributes *)&a->base;
    attrs->lpVtbl->SetGUID(attrs, &MFT_TRANSFORM_CLSID_Attribute, clsid);
    attrs->lpVtbl->SetGUID(attrs, &MF_TRANSFORM_CATEGORY_Attribute, category);
    attrs->lpVtbl->SetUINT32(attrs, &MF_TRANSFORM_FLAGS_Attribute, mft_flags);
    if (friendly && friendly[0])
        attrs->lpVtbl->SetString(attrs, &MFT_FRIENDLY_NAME_Attribute, friendly);
    if (in_blob && in_size >= sizeof(MFT_REGISTER_TYPE_INFO))
        attrs->lpVtbl->SetBlob(attrs, &MFT_INPUT_TYPES_Attributes, in_blob, in_size);
    if (out_blob && out_size >= sizeof(MFT_REGISTER_TYPE_INFO))
        attrs->lpVtbl->SetBlob(attrs, &MFT_OUTPUT_TYPES_Attributes, out_blob, out_size);
    *out = (IMFActivate *)&a->base;
    return S_OK;
}

/* ------------------------------------------------------------------ registry enumeration */

static HANDLE open_reg_key(HANDLE root, const WCHAR *subpath)
{
    UNICODE_STRING u;
    RtlInitUnicodeString(&u, subpath);
    OBJECT_ATTRIBUTES oa = {};
    oa.Length = sizeof(oa);
    oa.RootDirectory = root;
    oa.ObjectName = &u;
    oa.Attributes = OBJ_CASE_INSENSITIVE;
    HANDLE key = nullptr;
    if (!NT_SUCCESS(NtOpenKey(&key, KEY_READ, &oa)))
        return nullptr;
    return key;
}

static BYTE *read_reg_value(HANDLE key, const WCHAR *name, ULONG *type_out, ULONG *size_out)
{
    UNICODE_STRING u;
    RtlInitUnicodeString(&u, name ? name : L"");
    ULONG need = 0;
    NTSTATUS st = NtQueryValueKey(key, &u, KEY_VALUE_PARTIAL_INFORMATION_CLASS, nullptr, 0, &need);
    if (st != STATUS_BUFFER_TOO_SMALL && st != STATUS_BUFFER_OVERFLOW)
        return nullptr;
    if (need < offsetof(MftKeyValuePartialInfo, Data) || need > 262144u)
        return nullptr;
    MftKeyValuePartialInfo *info = MfAlloc(need);
    if (!info)
        return nullptr;
    st = NtQueryValueKey(key, &u, KEY_VALUE_PARTIAL_INFORMATION_CLASS, info, need, &need);
    if (!NT_SUCCESS(st)) {
        MfFree(info);
        return nullptr;
    }
    ULONG dlen = info->DataLength;
    BYTE *copy = MfAlloc(dlen + sizeof(WCHAR));
    if (!copy) {
        MfFree(info);
        return nullptr;
    }
    if (dlen)
        memcpy(copy, info->Data, dlen);
    copy[dlen] = 0;
    copy[dlen + 1] = 0;
    if (type_out)
        *type_out = info->Type;
    if (size_out)
        *size_out = dlen;
    MfFree(info);
    return copy;
}

static BOOL match_type_list(const BYTE *blob, ULONG blob_size, const MFT_REGISTER_TYPE_INFO *filter)
{
    if (!filter)
        return TRUE;
    if (!blob || blob_size < sizeof(MFT_REGISTER_TYPE_INFO))
        return FALSE;
    ULONG count = blob_size / (ULONG)sizeof(MFT_REGISTER_TYPE_INFO);
    const MFT_REGISTER_TYPE_INFO *entries = (const MFT_REGISTER_TYPE_INFO *)blob;
    BOOL any_major = IsEqualGUID(&filter->guidMajorType, &GUID_ZERO);
    BOOL any_sub = IsEqualGUID(&filter->guidSubtype, &GUID_ZERO);
    for (ULONG i = 0; i < count; i++) {
        if ((any_major || IsEqualGUID(&entries[i].guidMajorType, &filter->guidMajorType)) &&
            (any_sub || IsEqualGUID(&entries[i].guidSubtype, &filter->guidSubtype)))
            return TRUE;
    }
    return FALSE;
}

typedef struct MftMatch {
    CLSID clsid;
    UINT32 mft_flags;
    WCHAR *friendly;
    BYTE *in_blob;
    ULONG in_size;
    BYTE *out_blob;
    ULONG out_size;
} MftMatch;

static void free_matches(MftMatch *list, UINT32 count)
{
    for (UINT32 i = 0; i < count; i++) {
        MfFree(list[i].friendly);
        MfFree(list[i].in_blob);
        MfFree(list[i].out_blob);
    }
    MfFree(list);
}

static HRESULT collect_mft_matches(GUID category, UINT32 flags, const MFT_REGISTER_TYPE_INFO *input,
                                   const MFT_REGISTER_TYPE_INFO *output, MftMatch **out_list, UINT32 *out_count)
{
    *out_list = nullptr;
    *out_count = 0;

    if (flags & 0xEFFFF800u)
        return HRESULT_FROM_WIN32(ERROR_INVALID_FLAGS);

    /* Per Windows 11 MFTEnumEx: 0 type bits defaults to SYNCMFT | LOCALMFT | SORTANDFILTER. */
    UINT32 type_mask = flags & MFT_ENUM_FLAG_ALL;
    if (type_mask == 0)
        type_mask = MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT;

    /* All registered transforms here are synchronous software MFTs (MFT_ENUM_FLAG_SYNCMFT).
     * Hardware-only or async-only callers must NOT receive software decoders. */
    if (!(type_mask & MFT_ENUM_FLAG_SYNCMFT))
        return S_OK;

    WCHAR cat_str[37];
    format_guid_bare_lower(&category, cat_str);

    WCHAR cat_path[160];
    static const WCHAR prefix[] = L"\\Registry\\Machine\\Software\\Classes\\MediaFoundation\\Transforms\\Categories\\";
    memcpy(cat_path, prefix, sizeof(prefix) - sizeof(WCHAR));
    memcpy(cat_path + (RTL_NUMBER_OF(prefix) - 1), cat_str, sizeof(cat_str));

    HANDLE cat_key = open_reg_key(nullptr, cat_path);
    if (!cat_key)
        return S_OK;

    HANDLE xforms_key =
        open_reg_key(nullptr, L"\\Registry\\Machine\\Software\\Classes\\MediaFoundation\\Transforms");
    if (!xforms_key) {
        NtClose(cat_key);
        return S_OK;
    }

    MftMatch *matches = nullptr;
    UINT32 count = 0, cap = 0;
    BYTE key_buf[512];

    for (ULONG idx = 0;; idx++) {
        ULONG got = 0;
        NTSTATUS st = NtEnumerateKey(cat_key, idx, KEY_BASIC_INFORMATION_CLASS, key_buf, sizeof(key_buf), &got);
        if (st == STATUS_NO_MORE_ENTRIES)
            break;
        if (!NT_SUCCESS(st))
            continue;
        MftKeyBasicInfo *kbi = (MftKeyBasicInfo *)key_buf;
        ULONG chars = kbi->NameLength / sizeof(WCHAR);
        if (chars < 36 || chars > 64)
            continue;
        WCHAR name[68];
        memcpy(name, kbi->Name, chars * sizeof(WCHAR));
        name[chars] = 0;

        CLSID clsid = {};
        if (!parse_guid_w(name, &clsid))
            continue;
        if (!transform_host_supported(&clsid))
            continue;

        HANDLE tkey = open_reg_key(xforms_key, name);
        if (!tkey) {
            WCHAR bare[37];
            format_guid_bare_lower(&clsid, bare);
            tkey = open_reg_key(xforms_key, bare);
        }
        if (!tkey)
            continue;

        ULONG in_type = 0, in_size = 0, out_type = 0, out_size = 0, name_type = 0, name_size = 0;
        BYTE *in_blob = read_reg_value(tkey, L"InputTypes", &in_type, &in_size);
        BYTE *out_blob = read_reg_value(tkey, L"OutputTypes", &out_type, &out_size);
        BYTE *fname_raw = read_reg_value(tkey, L"", &name_type, &name_size);
        NtClose(tkey);

        if ((in_blob && in_type != REG_BINARY) || (out_blob && out_type != REG_BINARY)) {
            MfFree(in_blob);
            MfFree(out_blob);
            MfFree(fname_raw);
            continue;
        }
        if (!match_type_list(in_blob, in_size, input) || !match_type_list(out_blob, out_size, output)) {
            MfFree(in_blob);
            MfFree(out_blob);
            MfFree(fname_raw);
            continue;
        }

        if (count == cap) {
            UINT32 ncap = cap ? cap * 2u : 4u;
            MftMatch *nlist = MfAllocZero((SIZE_T)ncap * sizeof(MftMatch));
            if (!nlist) {
                MfFree(in_blob);
                MfFree(out_blob);
                MfFree(fname_raw);
                free_matches(matches, count);
                NtClose(xforms_key);
                NtClose(cat_key);
                return E_OUTOFMEMORY;
            }
            if (matches) {
                memcpy(nlist, matches, (SIZE_T)count * sizeof(MftMatch));
                MfFree(matches);
            }
            matches = nlist;
            cap = ncap;
        }
        matches[count].clsid = clsid;
        matches[count].mft_flags = MFT_ENUM_FLAG_SYNCMFT;
        matches[count].friendly = (fname_raw && name_type == REG_SZ) ? (WCHAR *)fname_raw : nullptr;
        if (!matches[count].friendly)
            MfFree(fname_raw);
        matches[count].in_blob = in_blob;
        matches[count].in_size = in_size;
        matches[count].out_blob = out_blob;
        matches[count].out_size = out_size;
        count++;
    }

    NtClose(xforms_key);
    NtClose(cat_key);
    *out_list = matches;
    *out_count = count;
    return S_OK;
}

HRESULT MfEnumTransformsEx(GUID category, UINT32 flags, const MFT_REGISTER_TYPE_INFO *input,
                           const MFT_REGISTER_TYPE_INFO *output, IMFActivate ***activates, UINT32 *count)
{
    if (!activates || !count)
        return E_POINTER;
    *activates = nullptr;
    *count = 0;

    MftMatch *matches = nullptr;
    UINT32 n = 0;
    HRESULT hr = collect_mft_matches(category, flags, input, output, &matches, &n);
    if (FAILED(hr) || n == 0)
        return hr;

    IMFActivate **arr = CoTaskMemAlloc((SIZE_T)n * sizeof(IMFActivate *));
    if (!arr) {
        free_matches(matches, n);
        return E_OUTOFMEMORY;
    }
    memset(arr, 0, (SIZE_T)n * sizeof(IMFActivate *));
    for (UINT32 i = 0; i < n; i++) {
        hr = create_mft_activate(&matches[i].clsid, &category, matches[i].mft_flags, matches[i].friendly,
                                 matches[i].in_blob, matches[i].in_size, matches[i].out_blob, matches[i].out_size,
                                 &arr[i]);
        if (FAILED(hr)) {
            for (UINT32 j = 0; j < i; j++)
                arr[j]->lpVtbl->Release(arr[j]);
            CoTaskMemFree(arr);
            free_matches(matches, n);
            return hr;
        }
    }
    free_matches(matches, n);
    *activates = arr;
    *count = n;
    return S_OK;
}

HRESULT MfEnumTransforms(GUID category, UINT32 flags, const MFT_REGISTER_TYPE_INFO *input,
                         const MFT_REGISTER_TYPE_INFO *output, CLSID **clsids, UINT32 *count)
{
    if (!clsids || !count)
        return E_POINTER;
    *clsids = nullptr;
    *count = 0;

    MftMatch *matches = nullptr;
    UINT32 n = 0;
    HRESULT hr = collect_mft_matches(category, flags, input, output, &matches, &n);
    if (FAILED(hr) || n == 0)
        return hr;

    CLSID *arr = CoTaskMemAlloc((SIZE_T)n * sizeof(CLSID));
    if (!arr) {
        free_matches(matches, n);
        return E_OUTOFMEMORY;
    }
    for (UINT32 i = 0; i < n; i++)
        arr[i] = matches[i].clsid;
    free_matches(matches, n);
    *clsids = arr;
    *count = n;
    return S_OK;
}
