/*
 * Hand-written proxy/stub factory (AutTypeInfoFactory) for ITypeInfo, ITypeInfo2,
 * ITypeLib, ITypeLib2, and ITypeComp (CLSIDs {00020422, 00020423, 00020425}).
 * These interfaces use unions and deeply nested pointers (TYPEATTR, FUNCDESC,
 * VARDESC, TYPEDESC, CUSTDATA) that cannot be represented directly by MIDL.
 */
#include "oleaut32_private.h"
#include <mime/win32/rpcproxy.h>

#ifndef CO_E_OBJNOTCONNECTED
#define CO_E_OBJNOTCONNECTED ((HRESULT)0x800401FDL)
#endif
#ifndef RPC_E_INVALID_DATA
#define RPC_E_INVALID_DATA ((HRESULT)0x8001000FL)
#endif
#ifndef RPC_E_INVALIDMETHOD
#define RPC_E_INVALIDMETHOD ((HRESULT)0x80010107L)
#endif

#define TI_MAX_DEPTH 32
#define TI_MAX_STREAM (16u * 1024u * 1024u)

/* ------------------------------------------------------------------ wire buffer & reader */

typedef struct {
    BYTE *Data;
    ULONG Size;
    ULONG Cap;
} WBUF;

typedef struct {
    const BYTE *Cur;
    const BYTE *End;
} RBUF;

static void wb_free(WBUF *w)
{
    AutFree(w->Data);
    w->Data = nullptr;
    w->Size = 0;
    w->Cap = 0;
}

static BOOL wb_put(WBUF *w, const void *src, ULONG len)
{
    if (!len)
        return TRUE;
    if (w->Size > 0xFFFFFFFFu - len)
        return FALSE;
    ULONG need = w->Size + len;
    if (need > w->Cap) {
        ULONG cap = w->Cap ? w->Cap : 256;
        while (cap < need) {
            if (cap > 0x7FFFFFFFu) {
                cap = need;
                break;
            }
            cap *= 2;
        }
        BYTE *grown = AutAlloc(cap);
        if (!grown)
            return FALSE;
        if (w->Size)
            memcpy(grown, w->Data, w->Size);
        AutFree(w->Data);
        w->Data = grown;
        w->Cap = cap;
    }
    memcpy(w->Data + w->Size, src, len);
    w->Size = need;
    return TRUE;
}

static BOOL wb_u8(WBUF *w, BYTE v) { return wb_put(w, &v, 1); }
static BOOL wb_u16(WBUF *w, USHORT v) { return wb_put(w, &v, 2); }
static BOOL wb_i16(WBUF *w, SHORT v) { return wb_put(w, &v, 2); }
static BOOL wb_u32(WBUF *w, ULONG v) { return wb_put(w, &v, 4); }
static BOOL wb_i32(WBUF *w, LONG v) { return wb_put(w, &v, 4); }
static BOOL wb_guid(WBUF *w, const GUID *g) { return wb_put(w, g, sizeof(*g)); }

static BOOL wb_bstr(WBUF *w, BSTR s)
{
    if (!s)
        return wb_u8(w, 0);
    ULONG bytes = SysStringByteLen(s);
    return wb_u8(w, 1) && wb_u32(w, bytes) && wb_put(w, s, bytes);
}

static BOOL wb_wstr(WBUF *w, const WCHAR *s)
{
    if (!s)
        return wb_u8(w, 0);
    SIZE_T chars = wcslen(s);
    if (chars > 0x0FFFFFFFu)
        return FALSE;
    return wb_u8(w, 1) && wb_u32(w, (ULONG)chars) && wb_put(w, s, (ULONG)(chars * sizeof(WCHAR)));
}

static BOOL rb_take(RBUF *r, ULONG len, const void **out)
{
    if ((SIZE_T)(r->End - r->Cur) < len)
        return FALSE;
    if (out)
        *out = r->Cur;
    r->Cur += len;
    return TRUE;
}

static BOOL rb_copy(RBUF *r, void *dst, ULONG len)
{
    const void *p;
    if (!rb_take(r, len, &p))
        return FALSE;
    if (len)
        memcpy(dst, p, len);
    return TRUE;
}

static BOOL rb_u8(RBUF *r, BYTE *v) { return rb_copy(r, v, 1); }
static BOOL rb_u16(RBUF *r, USHORT *v) { return rb_copy(r, v, 2); }
static BOOL rb_i16(RBUF *r, SHORT *v) { return rb_copy(r, v, 2); }
static BOOL rb_u32(RBUF *r, ULONG *v) { return rb_copy(r, v, 4); }
static BOOL rb_i32(RBUF *r, LONG *v) { return rb_copy(r, v, 4); }
static BOOL rb_guid(RBUF *r, GUID *g) { return rb_copy(r, g, sizeof(*g)); }

static HRESULT rb_bstr(RBUF *r, BSTR *out)
{
    BYTE present = 0;
    *out = nullptr;
    if (!rb_u8(r, &present))
        return RPC_E_INVALID_DATA;
    if (!present)
        return S_OK;
    ULONG bytes = 0;
    const void *p = nullptr;
    if (!rb_u32(r, &bytes) || !rb_take(r, bytes, &p))
        return RPC_E_INVALID_DATA;
    BSTR b = SysAllocStringByteLen((const char *)p, bytes);
    if (!b)
        return E_OUTOFMEMORY;
    *out = b;
    return S_OK;
}

static HRESULT rb_wstr(RBUF *r, WCHAR **out)
{
    BYTE present = 0;
    *out = nullptr;
    if (!rb_u8(r, &present))
        return RPC_E_INVALID_DATA;
    if (!present)
        return S_OK;
    ULONG chars = 0;
    if (!rb_u32(r, &chars) || chars > 0x0FFFFFFFu)
        return RPC_E_INVALID_DATA;
    const void *p = nullptr;
    if (!rb_take(r, chars * (ULONG)sizeof(WCHAR), &p))
        return RPC_E_INVALID_DATA;
    WCHAR *s = AutAlloc(((SIZE_T)chars + 1) * sizeof(WCHAR));
    if (!s)
        return E_OUTOFMEMORY;
    if (chars)
        memcpy(s, p, (SIZE_T)chars * sizeof(WCHAR));
    s[chars] = 0;
    *out = s;
    return S_OK;
}

/* ------------------------------------------------------------------ COM interface & VARIANT serialization */

static HRESULT wb_iface(WBUF *w, IRpcChannelBuffer *ch, REFIID iid, IUnknown *punk)
{
    if (!punk)
        return wb_u32(w, 0) ? S_OK : E_OUTOFMEMORY;
    DWORD ctx = MSHCTX_LOCAL;
    void *ctx_data = nullptr;
    if (ch)
        ch->lpVtbl->GetDestCtx(ch, &ctx, &ctx_data);
    IStream *stream = nullptr;
    HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
    if (FAILED(hr))
        return hr;
    hr = CoMarshalInterface(stream, iid, punk, ctx, ctx_data, MSHLFLAGS_NORMAL);
    if (FAILED(hr)) {
        stream->lpVtbl->Release(stream);
        return hr;
    }
    LARGE_INTEGER zero = {};
    ULARGE_INTEGER end = {};
    hr = stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_END, &end);
    if (SUCCEEDED(hr) && (end.QuadPart == 0 || end.QuadPart > TI_MAX_STREAM))
        hr = RPC_E_INVALID_DATA;
    ULONG len = SUCCEEDED(hr) ? (ULONG)end.QuadPart : 0;
    BYTE *buf = len ? AutAlloc(len) : nullptr;
    if (SUCCEEDED(hr) && !buf)
        hr = E_OUTOFMEMORY;
    if (SUCCEEDED(hr)) {
        hr = stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr);
        if (SUCCEEDED(hr)) {
            ULONG got = 0;
            hr = stream->lpVtbl->Read(stream, buf, len, &got);
            if (SUCCEEDED(hr) && got != len)
                hr = RPC_E_INVALID_DATA;
        }
    }
    if (SUCCEEDED(hr) && (!wb_u32(w, len) || !wb_put(w, buf, len)))
        hr = E_OUTOFMEMORY;
    if (FAILED(hr)) {
        stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr);
        CoReleaseMarshalData(stream);
    }
    AutFree(buf);
    stream->lpVtbl->Release(stream);
    return hr;
}

static HRESULT rb_iface(RBUF *r, REFIID iid, void **out)
{
    *out = nullptr;
    ULONG len = 0;
    if (!rb_u32(r, &len))
        return RPC_E_INVALID_DATA;
    if (!len)
        return S_OK;
    const void *p = nullptr;
    if (len > TI_MAX_STREAM || !rb_take(r, len, &p))
        return RPC_E_INVALID_DATA;
    IStream *stream = nullptr;
    HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
    if (FAILED(hr))
        return hr;
    ULONG done = 0;
    hr = stream->lpVtbl->Write(stream, p, len, &done);
    if (SUCCEEDED(hr) && done != len)
        hr = E_OUTOFMEMORY;
    if (SUCCEEDED(hr)) {
        LARGE_INTEGER zero = {};
        hr = stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr);
    }
    if (SUCCEEDED(hr))
        hr = CoUnmarshalInterface(stream, iid, out);
    stream->lpVtbl->Release(stream);
    return hr;
}

static HRESULT wb_variant(WBUF *w, IRpcChannelBuffer *ch, const VARIANT *v, int depth);
static HRESULT rb_variant(RBUF *r, VARIANT *v, int depth);

static HRESULT wb_safearray(WBUF *w, IRpcChannelBuffer *ch, SAFEARRAY *sa, int depth)
{
    if (!sa)
        return wb_u8(w, 0) ? S_OK : E_OUTOFMEMORY;
    if (depth >= TI_MAX_DEPTH)
        return RPC_E_INVALID_DATA;
    VARTYPE vt = VT_EMPTY;
    HRESULT hr = SafeArrayGetVartype(sa, &vt);
    if (FAILED(hr)) {
        if (sa->fFeatures & FADF_BSTR)
            vt = VT_BSTR;
        else if (sa->fFeatures & FADF_UNKNOWN)
            vt = VT_UNKNOWN;
        else if (sa->fFeatures & FADF_DISPATCH)
            vt = VT_DISPATCH;
        else if (sa->fFeatures & FADF_VARIANT)
            vt = VT_VARIANT;
        else
            return hr;
    }
    GUID iid = {};
    BOOL has_iid = (sa->fFeatures & FADF_HAVEIID) != 0;
    if (has_iid && FAILED(SafeArrayGetIID(sa, &iid)))
        has_iid = FALSE;
    UINT dims = SafeArrayGetDim(sa);
    if (!dims || dims > 64)
        return E_INVALIDARG;
    if (!wb_u8(w, 1) || !wb_u16(w, vt) || !wb_u8(w, has_iid ? 1 : 0) || (has_iid && !wb_guid(w, &iid)) ||
        !wb_u16(w, (USHORT)dims))
        return E_OUTOFMEMORY;
    ULONGLONG total = 1;
    for (UINT d = 1; d <= dims; d++) {
        LONG lb = 0, ub = -1;
        hr = SafeArrayGetLBound(sa, d, &lb);
        if (FAILED(hr))
            return hr;
        hr = SafeArrayGetUBound(sa, d, &ub);
        if (FAILED(hr))
            return hr;
        ULONG count = ub >= lb ? (ULONG)(ub - lb + 1) : 0;
        if (!wb_u32(w, count) || !wb_i32(w, lb))
            return E_OUTOFMEMORY;
        total *= count;
        if (total > 0x0FFFFFFFull)
            return E_INVALIDARG;
    }
    void *data = nullptr;
    hr = SafeArrayAccessData(sa, &data);
    if (FAILED(hr))
        return hr;
    ULONG n = (ULONG)total;
    if (vt == VT_BSTR) {
        BSTR *items = (BSTR *)data;
        for (ULONG i = 0; i < n && SUCCEEDED(hr); i++)
            if (!wb_bstr(w, items[i]))
                hr = E_OUTOFMEMORY;
    } else if (vt == VT_VARIANT) {
        VARIANT *items = (VARIANT *)data;
        for (ULONG i = 0; i < n && SUCCEEDED(hr); i++)
            hr = wb_variant(w, ch, &items[i], depth + 1);
    } else if (vt == VT_UNKNOWN || vt == VT_DISPATCH) {
        IUnknown **items = (IUnknown **)data;
        REFIID riid = has_iid ? &iid : (vt == VT_DISPATCH ? &IID_IDispatch : &IID_IUnknown);
        for (ULONG i = 0; i < n && SUCCEEDED(hr); i++)
            hr = wb_iface(w, ch, riid, items[i]);
    } else {
        ULONG esize = sa->cbElements;
        if (esize > 64 || (ULONGLONG)n * esize > TI_MAX_STREAM)
            hr = E_INVALIDARG;
        else if (!wb_u32(w, esize) || !wb_put(w, data, n * esize))
            hr = E_OUTOFMEMORY;
    }
    SafeArrayUnaccessData(sa);
    return hr;
}

static HRESULT rb_safearray(RBUF *r, SAFEARRAY **out, int depth)
{
    *out = nullptr;
    BYTE present = 0;
    if (!rb_u8(r, &present))
        return RPC_E_INVALID_DATA;
    if (!present)
        return S_OK;
    if (depth >= TI_MAX_DEPTH)
        return RPC_E_INVALID_DATA;
    VARTYPE vt = 0;
    BYTE has_iid = 0;
    GUID iid = {};
    USHORT dims = 0;
    if (!rb_u16(r, &vt) || !rb_u8(r, &has_iid) || (has_iid && !rb_guid(r, &iid)) || !rb_u16(r, &dims))
        return RPC_E_INVALID_DATA;
    if (!dims || dims > 64)
        return RPC_E_INVALID_DATA;
    SAFEARRAYBOUND bounds[64];
    ULONGLONG total = 1;
    for (USHORT i = 0; i < dims; i++) {
        if (!rb_u32(r, &bounds[i].cElements) || !rb_i32(r, &bounds[i].lLbound))
            return RPC_E_INVALID_DATA;
        total *= bounds[i].cElements;
        if (total > 0x0FFFFFFFull)
            return RPC_E_INVALID_DATA;
    }
    SAFEARRAY *sa = SafeArrayCreate(vt, dims, bounds);
    if (!sa)
        return E_OUTOFMEMORY;
    if (has_iid)
        SafeArraySetIID(sa, &iid);
    void *data = nullptr;
    HRESULT hr = SafeArrayAccessData(sa, &data);
    if (FAILED(hr)) {
        SafeArrayDestroy(sa);
        return hr;
    }
    ULONG n = (ULONG)total;
    if (vt == VT_BSTR) {
        BSTR *items = (BSTR *)data;
        for (ULONG i = 0; i < n && SUCCEEDED(hr); i++)
            hr = rb_bstr(r, &items[i]);
    } else if (vt == VT_VARIANT) {
        VARIANT *items = (VARIANT *)data;
        for (ULONG i = 0; i < n && SUCCEEDED(hr); i++)
            hr = rb_variant(r, &items[i], depth + 1);
    } else if (vt == VT_UNKNOWN || vt == VT_DISPATCH) {
        IUnknown **items = (IUnknown **)data;
        REFIID riid = has_iid ? &iid : (vt == VT_DISPATCH ? &IID_IDispatch : &IID_IUnknown);
        for (ULONG i = 0; i < n && SUCCEEDED(hr); i++)
            hr = rb_iface(r, riid, (void **)&items[i]);
    } else {
        ULONG esize = 0;
        const void *p = nullptr;
        if (!rb_u32(r, &esize) || esize != sa->cbElements || (ULONGLONG)n * esize > TI_MAX_STREAM ||
            !rb_take(r, n * esize, &p)) {
            hr = RPC_E_INVALID_DATA;
        } else if (n && esize) {
            memcpy(data, p, (SIZE_T)n * esize);
        }
    }
    SafeArrayUnaccessData(sa);
    if (FAILED(hr)) {
        SafeArrayDestroy(sa);
        return hr;
    }
    *out = sa;
    return S_OK;
}

static HRESULT wb_variant_scalar(WBUF *w, IRpcChannelBuffer *ch, VARTYPE base, const void *ptr, int depth)
{
    switch (base) {
    case VT_EMPTY:
    case VT_NULL:
        return S_OK;
    case VT_I1:
    case VT_UI1:
        return wb_put(w, ptr, 1) ? S_OK : E_OUTOFMEMORY;
    case VT_I2:
    case VT_UI2:
    case VT_BOOL:
        return wb_put(w, ptr, 2) ? S_OK : E_OUTOFMEMORY;
    case VT_I4:
    case VT_UI4:
    case VT_R4:
    case VT_ERROR:
    case VT_INT:
    case VT_UINT:
        return wb_put(w, ptr, 4) ? S_OK : E_OUTOFMEMORY;
    case VT_I8:
    case VT_UI8:
    case VT_R8:
    case VT_CY:
    case VT_DATE:
        return wb_put(w, ptr, 8) ? S_OK : E_OUTOFMEMORY;
    case VT_DECIMAL:
        return wb_put(w, ptr, sizeof(DECIMAL)) ? S_OK : E_OUTOFMEMORY;
    case VT_BSTR:
        return wb_bstr(w, *(const BSTR *)ptr) ? S_OK : E_OUTOFMEMORY;
    case VT_UNKNOWN:
        return wb_iface(w, ch, &IID_IUnknown, *(IUnknown *const *)ptr);
    case VT_DISPATCH:
        return wb_iface(w, ch, &IID_IDispatch, *(IUnknown *const *)ptr);
    default:
        return DISP_E_BADVARTYPE;
    }
}

static HRESULT wb_variant(WBUF *w, IRpcChannelBuffer *ch, const VARIANT *v, int depth)
{
    if (depth >= TI_MAX_DEPTH)
        return RPC_E_INVALID_DATA;
    if (!wb_u16(w, v->vt))
        return E_OUTOFMEMORY;
    if (v->vt & VT_ARRAY) {
        SAFEARRAY *sa = (v->vt & VT_BYREF) ? (v->pparray ? *v->pparray : nullptr) : v->parray;
        return wb_safearray(w, ch, sa, depth + 1);
    }
    if (v->vt & VT_BYREF) {
        if (!v->byref)
            return wb_u8(w, 0) ? S_OK : E_OUTOFMEMORY;
        if (!wb_u8(w, 1))
            return E_OUTOFMEMORY;
        VARTYPE base = v->vt & ~VT_BYREF;
        if (base == VT_VARIANT)
            return wb_variant(w, ch, (const VARIANT *)v->pvarVal, depth + 1);
        return wb_variant_scalar(w, ch, base, v->byref, depth + 1);
    }
    return wb_variant_scalar(w, ch, v->vt, v->vt == VT_DECIMAL ? (const void *)v : (const void *)&v->llVal, depth + 1);
}

static HRESULT rb_variant_scalar(RBUF *r, VARTYPE base, void *ptr, int depth)
{
    switch (base) {
    case VT_EMPTY:
    case VT_NULL:
        return S_OK;
    case VT_I1:
    case VT_UI1:
        return rb_copy(r, ptr, 1) ? S_OK : RPC_E_INVALID_DATA;
    case VT_I2:
    case VT_UI2:
    case VT_BOOL:
        return rb_copy(r, ptr, 2) ? S_OK : RPC_E_INVALID_DATA;
    case VT_I4:
    case VT_UI4:
    case VT_R4:
    case VT_ERROR:
    case VT_INT:
    case VT_UINT:
        return rb_copy(r, ptr, 4) ? S_OK : RPC_E_INVALID_DATA;
    case VT_I8:
    case VT_UI8:
    case VT_R8:
    case VT_CY:
    case VT_DATE:
        return rb_copy(r, ptr, 8) ? S_OK : RPC_E_INVALID_DATA;
    case VT_DECIMAL:
        return rb_copy(r, ptr, sizeof(DECIMAL)) ? S_OK : RPC_E_INVALID_DATA;
    case VT_BSTR:
        return rb_bstr(r, (BSTR *)ptr);
    case VT_UNKNOWN:
        return rb_iface(r, &IID_IUnknown, (void **)ptr);
    case VT_DISPATCH:
        return rb_iface(r, &IID_IDispatch, (void **)ptr);
    default:
        return DISP_E_BADVARTYPE;
    }
}

static HRESULT rb_variant(RBUF *r, VARIANT *v, int depth)
{
    VariantInit(v);
    if (depth >= TI_MAX_DEPTH)
        return RPC_E_INVALID_DATA;
    VARTYPE vt = 0;
    if (!rb_u16(r, &vt))
        return RPC_E_INVALID_DATA;
    if (vt & VT_ARRAY) {
        SAFEARRAY *sa = nullptr;
        HRESULT hr = rb_safearray(r, &sa, depth + 1);
        if (FAILED(hr))
            return hr;
        v->vt = vt & ~VT_BYREF;
        v->parray = sa;
        return S_OK;
    }
    if (vt & VT_BYREF) {
        BYTE present = 0;
        if (!rb_u8(r, &present))
            return RPC_E_INVALID_DATA;
        if (!present) {
            v->vt = vt;
            v->byref = nullptr;
            return S_OK;
        }
        VARTYPE base = vt & ~VT_BYREF;
        if (base == VT_VARIANT) {
            VARIANT inner;
            HRESULT hr = rb_variant(r, &inner, depth + 1);
            if (FAILED(hr))
                return hr;
            *v = inner;
            return S_OK;
        }
        VARIANT tmp;
        VariantInit(&tmp);
        HRESULT hr = rb_variant_scalar(r, base, base == VT_DECIMAL ? (void *)&tmp : (void *)&tmp.llVal, depth + 1);
        if (FAILED(hr))
            return hr;
        tmp.vt = base;
        *v = tmp;
        return S_OK;
    }
    HRESULT hr = rb_variant_scalar(r, vt, vt == VT_DECIMAL ? (void *)v : (void *)&v->llVal, depth + 1);
    if (SUCCEEDED(hr))
        v->vt = vt;
    return hr;
}

/* ------------------------------------------------------------------ TYPEDESC / ELEMDESC / TYPEATTR / FUNCDESC / VARDESC */

static void free_typedesc_children(TYPEDESC *td, int depth)
{
    if (!td || depth >= TI_MAX_DEPTH)
        return;
    if ((td->vt == VT_PTR || td->vt == VT_SAFEARRAY) && td->lptdesc) {
        free_typedesc_children(td->lptdesc, depth + 1);
        AutFree(td->lptdesc);
        td->lptdesc = nullptr;
    } else if (td->vt == VT_CARRAY && td->lpadesc) {
        free_typedesc_children(&td->lpadesc->tdescElem, depth + 1);
        AutFree(td->lpadesc);
        td->lpadesc = nullptr;
    }
}

static HRESULT wb_typedesc(WBUF *w, const TYPEDESC *td, int depth)
{
    if (depth >= TI_MAX_DEPTH)
        return RPC_E_INVALID_DATA;
    if (!wb_u16(w, td->vt))
        return E_OUTOFMEMORY;
    if (td->vt == VT_PTR || td->vt == VT_SAFEARRAY) {
        if (!td->lptdesc)
            return wb_u8(w, 0) ? S_OK : E_OUTOFMEMORY;
        if (!wb_u8(w, 1))
            return E_OUTOFMEMORY;
        return wb_typedesc(w, td->lptdesc, depth + 1);
    }
    if (td->vt == VT_CARRAY) {
        if (!td->lpadesc)
            return wb_u8(w, 0) ? S_OK : E_OUTOFMEMORY;
        const ARRAYDESC *ad = td->lpadesc;
        USHORT dims = ad->cDims;
        if (dims > 64)
            return RPC_E_INVALID_DATA;
        if (!wb_u8(w, 1) || !wb_u16(w, dims))
            return E_OUTOFMEMORY;
        for (USHORT i = 0; i < dims; i++)
            if (!wb_u32(w, ad->rgbounds[i].cElements) || !wb_i32(w, ad->rgbounds[i].lLbound))
                return E_OUTOFMEMORY;
        return wb_typedesc(w, &ad->tdescElem, depth + 1);
    }
    if (td->vt == VT_USERDEFINED)
        return wb_u32(w, td->hreftype) ? S_OK : E_OUTOFMEMORY;
    return S_OK;
}

static HRESULT rb_typedesc(RBUF *r, TYPEDESC *td, int depth)
{
    memset(td, 0, sizeof(*td));
    if (depth >= TI_MAX_DEPTH)
        return RPC_E_INVALID_DATA;
    if (!rb_u16(r, &td->vt))
        return RPC_E_INVALID_DATA;
    if (td->vt == VT_PTR || td->vt == VT_SAFEARRAY) {
        BYTE present = 0;
        if (!rb_u8(r, &present))
            return RPC_E_INVALID_DATA;
        if (!present)
            return S_OK;
        TYPEDESC *sub = AutAllocZero(sizeof(*sub));
        if (!sub)
            return E_OUTOFMEMORY;
        HRESULT hr = rb_typedesc(r, sub, depth + 1);
        if (FAILED(hr)) {
            free_typedesc_children(sub, depth + 1);
            AutFree(sub);
            return hr;
        }
        td->lptdesc = sub;
        return S_OK;
    }
    if (td->vt == VT_CARRAY) {
        BYTE present = 0;
        if (!rb_u8(r, &present))
            return RPC_E_INVALID_DATA;
        if (!present)
            return S_OK;
        USHORT dims = 0;
        if (!rb_u16(r, &dims) || dims > 64)
            return RPC_E_INVALID_DATA;
        SIZE_T alloc_dims = dims ? dims : 1;
        ARRAYDESC *ad = AutAllocZero(sizeof(ARRAYDESC) + (alloc_dims - 1) * sizeof(SAFEARRAYBOUND));
        if (!ad)
            return E_OUTOFMEMORY;
        ad->cDims = dims;
        for (USHORT i = 0; i < dims; i++) {
            if (!rb_u32(r, &ad->rgbounds[i].cElements) || !rb_i32(r, &ad->rgbounds[i].lLbound)) {
                AutFree(ad);
                return RPC_E_INVALID_DATA;
            }
        }
        HRESULT hr = rb_typedesc(r, &ad->tdescElem, depth + 1);
        if (FAILED(hr)) {
            free_typedesc_children(&ad->tdescElem, depth + 1);
            AutFree(ad);
            return hr;
        }
        td->lpadesc = ad;
        return S_OK;
    }
    if (td->vt == VT_USERDEFINED)
        return rb_u32(r, &td->hreftype) ? S_OK : RPC_E_INVALID_DATA;
    return S_OK;
}

static void free_elemdesc(ELEMDESC *ed, BOOL is_param)
{
    free_typedesc_children(&ed->tdesc, 0);
    if (is_param && (ed->paramdesc.wParamFlags & PARAMFLAG_FHASDEFAULT) && ed->paramdesc.pparamdescex) {
        VariantClear(&ed->paramdesc.pparamdescex->varDefaultValue);
        AutFree(ed->paramdesc.pparamdescex);
        ed->paramdesc.pparamdescex = nullptr;
    }
}

static HRESULT wb_elemdesc(WBUF *w, IRpcChannelBuffer *ch, const ELEMDESC *ed, BOOL is_param)
{
    HRESULT hr = wb_typedesc(w, &ed->tdesc, 0);
    if (FAILED(hr))
        return hr;
    if (!is_param)
        return wb_u16(w, ed->idldesc.wIDLFlags) ? S_OK : E_OUTOFMEMORY;
    USHORT flags = ed->paramdesc.wParamFlags;
    BOOL has_def = (flags & PARAMFLAG_FHASDEFAULT) && ed->paramdesc.pparamdescex;
    if (!wb_u16(w, flags) || !wb_u8(w, has_def ? 1 : 0))
        return E_OUTOFMEMORY;
    if (has_def)
        return wb_variant(w, ch, &ed->paramdesc.pparamdescex->varDefaultValue, 0);
    return S_OK;
}

static HRESULT rb_elemdesc(RBUF *r, ELEMDESC *ed, BOOL is_param)
{
    memset(ed, 0, sizeof(*ed));
    HRESULT hr = rb_typedesc(r, &ed->tdesc, 0);
    if (FAILED(hr))
        return hr;
    if (!is_param) {
        if (!rb_u16(r, &ed->idldesc.wIDLFlags)) {
            free_typedesc_children(&ed->tdesc, 0);
            return RPC_E_INVALID_DATA;
        }
        return S_OK;
    }
    BYTE has_def = 0;
    if (!rb_u16(r, &ed->paramdesc.wParamFlags) || !rb_u8(r, &has_def)) {
        free_typedesc_children(&ed->tdesc, 0);
        return RPC_E_INVALID_DATA;
    }
    if (has_def) {
        PARAMDESCEX *ex = AutAllocZero(sizeof(*ex));
        if (!ex) {
            free_typedesc_children(&ed->tdesc, 0);
            return E_OUTOFMEMORY;
        }
        ex->cBytes = sizeof(*ex);
        hr = rb_variant(r, &ex->varDefaultValue, 0);
        if (FAILED(hr)) {
            AutFree(ex);
            free_typedesc_children(&ed->tdesc, 0);
            return hr;
        }
        ed->paramdesc.pparamdescex = ex;
    }
    return S_OK;
}

static void free_typeattr_local(TYPEATTR *attr)
{
    if (!attr)
        return;
    AutFree(attr->lpstrSchema);
    if (attr->typekind == TKIND_ALIAS)
        free_typedesc_children(&attr->tdescAlias, 0);
    AutFree(attr);
}

static HRESULT wb_typeattr(WBUF *w, const TYPEATTR *attr)
{
    if (!wb_guid(w, &attr->guid) || !wb_u32(w, attr->lcid) || !wb_u32(w, attr->dwReserved) ||
        !wb_i32(w, attr->memidConstructor) || !wb_i32(w, attr->memidDestructor) || !wb_wstr(w, attr->lpstrSchema) ||
        !wb_u32(w, attr->cbSizeInstance) || !wb_i32(w, attr->typekind) || !wb_u16(w, attr->cFuncs) ||
        !wb_u16(w, attr->cVars) || !wb_u16(w, attr->cImplTypes) || !wb_u16(w, attr->cbSizeVft) ||
        !wb_u16(w, attr->cbAlignment) || !wb_u16(w, attr->wTypeFlags) || !wb_u16(w, attr->wMajorVerNum) ||
        !wb_u16(w, attr->wMinorVerNum) || !wb_u16(w, attr->idldescType.wIDLFlags))
        return E_OUTOFMEMORY;
    if (attr->typekind == TKIND_ALIAS)
        return wb_typedesc(w, &attr->tdescAlias, 0);
    return S_OK;
}

static HRESULT rb_typeattr(RBUF *r, TYPEATTR **out)
{
    *out = nullptr;
    TYPEATTR *attr = AutAllocZero(sizeof(*attr));
    if (!attr)
        return E_OUTOFMEMORY;
    LONG tkind = 0;
    HRESULT hr = S_OK;
    if (!rb_guid(r, &attr->guid) || !rb_u32(r, &attr->lcid) || !rb_u32(r, &attr->dwReserved) ||
        !rb_i32(r, &attr->memidConstructor) || !rb_i32(r, &attr->memidDestructor))
        hr = RPC_E_INVALID_DATA;
    if (SUCCEEDED(hr))
        hr = rb_wstr(r, &attr->lpstrSchema);
    if (SUCCEEDED(hr) && (!rb_u32(r, &attr->cbSizeInstance) || !rb_i32(r, &tkind) || !rb_u16(r, &attr->cFuncs) ||
                          !rb_u16(r, &attr->cVars) || !rb_u16(r, &attr->cImplTypes) || !rb_u16(r, &attr->cbSizeVft) ||
                          !rb_u16(r, &attr->cbAlignment) || !rb_u16(r, &attr->wTypeFlags) ||
                          !rb_u16(r, &attr->wMajorVerNum) || !rb_u16(r, &attr->wMinorVerNum) ||
                          !rb_u16(r, &attr->idldescType.wIDLFlags)))
        hr = RPC_E_INVALID_DATA;
    attr->typekind = (TYPEKIND)tkind;
    if (SUCCEEDED(hr) && attr->typekind == TKIND_ALIAS)
        hr = rb_typedesc(r, &attr->tdescAlias, 0);
    if (FAILED(hr)) {
        free_typeattr_local(attr);
        return hr;
    }
    *out = attr;
    return S_OK;
}

static void free_funcdesc_local(FUNCDESC *fd)
{
    if (!fd)
        return;
    AutFree(fd->lprgscode);
    if (fd->lprgelemdescParam) {
        for (SHORT i = 0; i < fd->cParams; i++)
            free_elemdesc(&fd->lprgelemdescParam[i], TRUE);
        AutFree(fd->lprgelemdescParam);
    }
    free_elemdesc(&fd->elemdescFunc, FALSE);
    AutFree(fd);
}

static HRESULT wb_funcdesc(WBUF *w, IRpcChannelBuffer *ch, const FUNCDESC *fd)
{
    SHORT nscodes = (fd->cScodes > 0 && fd->lprgscode) ? fd->cScodes : 0;
    SHORT nparams = (fd->cParams > 0 && fd->lprgelemdescParam) ? fd->cParams : 0;
    if (!wb_i32(w, fd->memid) || !wb_i32(w, fd->funckind) || !wb_i32(w, fd->invkind) || !wb_i32(w, fd->callconv) ||
        !wb_i16(w, nparams) || !wb_i16(w, fd->cParamsOpt) || !wb_i16(w, fd->oVft) || !wb_i16(w, nscodes) ||
        !wb_u16(w, fd->wFuncFlags))
        return E_OUTOFMEMORY;
    for (SHORT i = 0; i < nscodes; i++)
        if (!wb_i32(w, fd->lprgscode[i]))
            return E_OUTOFMEMORY;
    HRESULT hr = wb_elemdesc(w, ch, &fd->elemdescFunc, FALSE);
    for (SHORT i = 0; i < nparams && SUCCEEDED(hr); i++)
        hr = wb_elemdesc(w, ch, &fd->lprgelemdescParam[i], TRUE);
    return hr;
}

static HRESULT rb_funcdesc(RBUF *r, FUNCDESC **out)
{
    *out = nullptr;
    FUNCDESC *fd = AutAllocZero(sizeof(*fd));
    if (!fd)
        return E_OUTOFMEMORY;
    LONG fkind = 0, ikind = 0, cconv = 0;
    if (!rb_i32(r, &fd->memid) || !rb_i32(r, &fkind) || !rb_i32(r, &ikind) || !rb_i32(r, &cconv) ||
        !rb_i16(r, &fd->cParams) || !rb_i16(r, &fd->cParamsOpt) || !rb_i16(r, &fd->oVft) ||
        !rb_i16(r, &fd->cScodes) || !rb_u16(r, &fd->wFuncFlags)) {
        AutFree(fd);
        return RPC_E_INVALID_DATA;
    }
    fd->funckind = (FUNCKIND)fkind;
    fd->invkind = (INVOKEKIND)ikind;
    fd->callconv = (CALLCONV)cconv;
    if (fd->cParams < 0 || fd->cScodes < 0) {
        AutFree(fd);
        return RPC_E_INVALID_DATA;
    }
    if (fd->cScodes) {
        fd->lprgscode = AutAllocZero((SIZE_T)fd->cScodes * sizeof(SCODE));
        if (!fd->lprgscode) {
            AutFree(fd);
            return E_OUTOFMEMORY;
        }
        for (SHORT i = 0; i < fd->cScodes; i++)
            if (!rb_i32(r, &fd->lprgscode[i])) {
                free_funcdesc_local(fd);
                return RPC_E_INVALID_DATA;
            }
    }
    HRESULT hr = rb_elemdesc(r, &fd->elemdescFunc, FALSE);
    if (SUCCEEDED(hr) && fd->cParams) {
        fd->lprgelemdescParam = AutAllocZero((SIZE_T)fd->cParams * sizeof(ELEMDESC));
        if (!fd->lprgelemdescParam)
            hr = E_OUTOFMEMORY;
        for (SHORT i = 0; i < fd->cParams && SUCCEEDED(hr); i++)
            hr = rb_elemdesc(r, &fd->lprgelemdescParam[i], TRUE);
    }
    if (FAILED(hr)) {
        free_funcdesc_local(fd);
        return hr;
    }
    *out = fd;
    return S_OK;
}

static void free_vardesc_local(VARDESC *vd)
{
    if (!vd)
        return;
    AutFree(vd->lpstrSchema);
    if (vd->varkind == VAR_CONST && vd->lpvarValue) {
        VariantClear(vd->lpvarValue);
        AutFree(vd->lpvarValue);
        vd->lpvarValue = nullptr;
    }
    free_elemdesc(&vd->elemdescVar, FALSE);
    AutFree(vd);
}

static HRESULT wb_vardesc(WBUF *w, IRpcChannelBuffer *ch, const VARDESC *vd)
{
    if (!wb_i32(w, vd->memid) || !wb_wstr(w, vd->lpstrSchema) || !wb_i32(w, vd->varkind) || !wb_u16(w, vd->wVarFlags))
        return E_OUTOFMEMORY;
    if (vd->varkind == VAR_CONST) {
        BOOL has_val = vd->lpvarValue != nullptr;
        if (!wb_u8(w, has_val ? 1 : 0))
            return E_OUTOFMEMORY;
        if (has_val) {
            HRESULT hr = wb_variant(w, ch, vd->lpvarValue, 0);
            if (FAILED(hr))
                return hr;
        }
    } else if (!wb_u32(w, vd->oInst)) {
        return E_OUTOFMEMORY;
    }
    return wb_elemdesc(w, ch, &vd->elemdescVar, FALSE);
}

static HRESULT rb_vardesc(RBUF *r, VARDESC **out)
{
    *out = nullptr;
    VARDESC *vd = AutAllocZero(sizeof(*vd));
    if (!vd)
        return E_OUTOFMEMORY;
    LONG vkind = 0;
    if (!rb_i32(r, &vd->memid)) {
        AutFree(vd);
        return RPC_E_INVALID_DATA;
    }
    HRESULT hr = rb_wstr(r, &vd->lpstrSchema);
    if (SUCCEEDED(hr) && (!rb_i32(r, &vkind) || !rb_u16(r, &vd->wVarFlags)))
        hr = RPC_E_INVALID_DATA;
    vd->varkind = (VARKIND)vkind;
    if (SUCCEEDED(hr)) {
        if (vd->varkind == VAR_CONST) {
            BYTE has_val = 0;
            if (!rb_u8(r, &has_val))
                hr = RPC_E_INVALID_DATA;
            else if (has_val) {
                vd->lpvarValue = AutAllocZero(sizeof(VARIANT));
                if (!vd->lpvarValue)
                    hr = E_OUTOFMEMORY;
                else
                    hr = rb_variant(r, vd->lpvarValue, 0);
            }
        } else if (!rb_u32(r, &vd->oInst)) {
            hr = RPC_E_INVALID_DATA;
        }
    }
    if (SUCCEEDED(hr))
        hr = rb_elemdesc(r, &vd->elemdescVar, FALSE);
    if (FAILED(hr)) {
        free_vardesc_local(vd);
        return hr;
    }
    *out = vd;
    return S_OK;
}

static HRESULT wb_custdata(WBUF *w, IRpcChannelBuffer *ch, const CUSTDATA *cd)
{
    DWORD count = cd->prgCustData ? cd->cCustData : 0;
    if (!wb_u32(w, count))
        return E_OUTOFMEMORY;
    for (DWORD i = 0; i < count; i++) {
        if (!wb_guid(w, &cd->prgCustData[i].guid))
            return E_OUTOFMEMORY;
        HRESULT hr = wb_variant(w, ch, &cd->prgCustData[i].varValue, 0);
        if (FAILED(hr))
            return hr;
    }
    return S_OK;
}

static HRESULT rb_custdata(RBUF *r, CUSTDATA *cd)
{
    cd->cCustData = 0;
    cd->prgCustData = nullptr;
    DWORD count = 0;
    if (!rb_u32(r, &count))
        return RPC_E_INVALID_DATA;
    if (!count)
        return S_OK;
    if (count > 0x10000u)
        return RPC_E_INVALID_DATA;
    cd->prgCustData = AutAllocZero((SIZE_T)count * sizeof(CUSTDATAITEM));
    if (!cd->prgCustData)
        return E_OUTOFMEMORY;
    cd->cCustData = count;
    for (DWORD i = 0; i < count; i++) {
        if (!rb_guid(r, &cd->prgCustData[i].guid)) {
            ClearCustData(cd);
            return RPC_E_INVALID_DATA;
        }
        HRESULT hr = rb_variant(r, &cd->prgCustData[i].varValue, 0);
        if (FAILED(hr)) {
            ClearCustData(cd);
            return hr;
        }
    }
    return S_OK;
}

/* ------------------------------------------------------------------ proxy & stub structures */

typedef struct {
    const IRpcProxyBufferVtbl *lpVtbl;
    const void *IfaceVtbl;
    LONG Refs;
    IUnknown *Outer;
    IRpcChannelBuffer *Channel;
    IID Iid;
} TI_PROXY;

typedef struct {
    const IRpcStubBufferVtbl *lpVtbl;
    LONG Refs;
    IUnknown *Server;
    IID Iid;
} TI_STUB;

static TI_PROXY *proxy_from_buf(IRpcProxyBuffer *b)
{
    return CONTAINING_RECORD(b, TI_PROXY, lpVtbl);
}

static TI_PROXY *proxy_from_iface(void *i)
{
    return CONTAINING_RECORD(i, TI_PROXY, IfaceVtbl);
}

static IRpcChannelBuffer *proxy_channel(TI_PROXY *p)
{
    IRpcChannelBuffer *ch = (IRpcChannelBuffer *)InterlockedCompareExchangePointer((void *volatile *)&p->Channel,
                                                                                  nullptr, nullptr);
    if (ch)
        ch->lpVtbl->AddRef(ch);
    return ch;
}

static HRESULT proxy_call(void *iface, ULONG method, WBUF *req, RBUF *rep, RPCOLEMESSAGE *msg_out,
                          IRpcChannelBuffer **ch_out)
{
    *ch_out = nullptr;
    TI_PROXY *p = proxy_from_iface(iface);
    IRpcChannelBuffer *ch = proxy_channel(p);
    if (!ch)
        return CO_E_OBJNOTCONNECTED;
    RPCOLEMESSAGE msg = {};
    msg.dataRepresentation = 0x10;
    msg.iMethod = method;
    msg.cbBuffer = req->Size;
    HRESULT hr = ch->lpVtbl->GetBuffer(ch, &msg, &p->Iid);
    if (FAILED(hr)) {
        ch->lpVtbl->Release(ch);
        return hr;
    }
    if (req->Size)
        memcpy(msg.pvBuffer, req->Data, req->Size);
    ULONG status = 0;
    hr = ch->lpVtbl->SendReceive(ch, &msg, &status);
    if (FAILED(hr)) {
        ch->lpVtbl->FreeBuffer(ch, &msg);
        ch->lpVtbl->Release(ch);
        return hr;
    }
    rep->Cur = (const BYTE *)msg.pvBuffer;
    rep->End = (const BYTE *)msg.pvBuffer + msg.cbBuffer;
    *msg_out = msg;
    *ch_out = ch;
    return S_OK;
}

static void proxy_call_end(IRpcChannelBuffer *ch, RPCOLEMESSAGE *msg)
{
    ch->lpVtbl->FreeBuffer(ch, msg);
    ch->lpVtbl->Release(ch);
}

static HRESULT proxy_call_hr(void *iface, ULONG method, WBUF *req, RBUF *rep, RPCOLEMESSAGE *msg, IRpcChannelBuffer **ch)
{
    HRESULT hr = proxy_call(iface, method, req, rep, msg, ch);
    if (FAILED(hr))
        return hr;
    HRESULT remote_hr = S_OK;
    if (!rb_i32(rep, &remote_hr)) {
        proxy_call_end(*ch, msg);
        *ch = nullptr;
        return RPC_E_INVALID_DATA;
    }
    return remote_hr;
}

/* ------------------------------------------------------------------ shared proxy helpers */

static HRESULT proxy_get_iface_arg0(void *self, ULONG method, REFIID out_iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    WBUF req = {};
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, method, &req, &rep, &msg, &ch);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    hr = rb_iface(&rep, out_iid, out);
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT proxy_get_iface_u32(void *self, ULONG method, ULONG arg, REFIID out_iid, void **out, HRESULT null_hr)
{
    if (!out)
        return null_hr;
    *out = nullptr;
    WBUF req = {};
    if (!wb_u32(&req, arg))
        return E_OUTOFMEMORY;
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, method, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    hr = rb_iface(&rep, out_iid, out);
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT proxy_get_variant_req(void *self, ULONG method, WBUF *req, VARIANT *value)
{
    if (!value) {
        wb_free(req);
        return E_INVALIDARG;
    }
    VariantInit(value);
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, method, req, &rep, &msg, &ch);
    wb_free(req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    hr = rb_variant(&rep, value, 0);
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT proxy_get_custdata_req(void *self, ULONG method, WBUF *req, CUSTDATA *data)
{
    if (!data) {
        wb_free(req);
        return E_INVALIDARG;
    }
    data->cCustData = 0;
    data->prgCustData = nullptr;
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, method, req, &rep, &msg, &ch);
    wb_free(req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    hr = rb_custdata(&rep, data);
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT proxy_get_doc(void *self, ULONG method, LONG id, BSTR *name, BSTR *doc, DWORD *ctx, BSTR *file)
{
    if (name)
        *name = nullptr;
    if (doc)
        *doc = nullptr;
    if (ctx)
        *ctx = 0;
    if (file)
        *file = nullptr;
    BYTE want = (name ? 1 : 0) | (doc ? 2 : 0) | (ctx ? 4 : 0) | (file ? 8 : 0);
    WBUF req = {};
    if (!wb_i32(&req, id) || !wb_u8(&req, want)) {
        wb_free(&req);
        return E_OUTOFMEMORY;
    }
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, method, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    if ((want & 1) && FAILED(hr = rb_bstr(&rep, name)))
        goto done;
    if ((want & 2) && FAILED(hr = rb_bstr(&rep, doc)))
        goto done;
    if ((want & 4) && !rb_u32(&rep, ctx)) {
        hr = RPC_E_INVALID_DATA;
        goto done;
    }
    if ((want & 8) && FAILED(hr = rb_bstr(&rep, file)))
        goto done;
done:
    if (FAILED(hr)) {
        if (name) {
            SysFreeString(*name);
            *name = nullptr;
        }
        if (doc) {
            SysFreeString(*doc);
            *doc = nullptr;
        }
        if (file) {
            SysFreeString(*file);
            *file = nullptr;
        }
    }
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT proxy_get_doc2(void *self, ULONG method, LONG id, LCID lcid, BSTR *help, DWORD *ctx, BSTR *dll)
{
    if (help)
        *help = nullptr;
    if (ctx)
        *ctx = 0;
    if (dll)
        *dll = nullptr;
    BYTE want = (help ? 1 : 0) | (ctx ? 2 : 0) | (dll ? 4 : 0);
    WBUF req = {};
    if (!wb_i32(&req, id) || !wb_u32(&req, lcid) || !wb_u8(&req, want)) {
        wb_free(&req);
        return E_OUTOFMEMORY;
    }
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, method, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    if ((want & 1) && FAILED(hr = rb_bstr(&rep, help)))
        goto done;
    if ((want & 2) && !rb_u32(&rep, ctx)) {
        hr = RPC_E_INVALID_DATA;
        goto done;
    }
    if ((want & 4) && FAILED(hr = rb_bstr(&rep, dll)))
        goto done;
done:
    if (FAILED(hr)) {
        if (help) {
            SysFreeString(*help);
            *help = nullptr;
        }
        if (dll) {
            SysFreeString(*dll);
            *dll = nullptr;
        }
    }
    proxy_call_end(ch, &msg);
    return hr;
}

/* ------------------------------------------------------------------ delegating IUnknown for interface proxies */

static HRESULT STDMETHODCALLTYPE iface_qi(void *self, REFIID iid, void **out)
{
    IUnknown *outer = proxy_from_iface(self)->Outer;
    return outer->lpVtbl->QueryInterface(outer, iid, out);
}

static ULONG STDMETHODCALLTYPE iface_addref(void *self)
{
    IUnknown *outer = proxy_from_iface(self)->Outer;
    return outer->lpVtbl->AddRef(outer);
}

static ULONG STDMETHODCALLTYPE iface_release(void *self)
{
    IUnknown *outer = proxy_from_iface(self)->Outer;
    return outer->lpVtbl->Release(outer);
}

/* ------------------------------------------------------------------ ITypeInfo2 proxy */

static HRESULT STDMETHODCALLTYPE ti_p_get_type_attr(ITypeInfo2 *self, TYPEATTR **attr)
{
    if (!attr)
        return E_INVALIDARG;
    *attr = nullptr;
    WBUF req = {};
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 3, &req, &rep, &msg, &ch);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    hr = rb_typeattr(&rep, attr);
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ti_p_get_type_comp(ITypeInfo2 *self, ITypeComp **comp)
{
    return proxy_get_iface_arg0(self, 4, &IID_ITypeComp, (void **)comp);
}

static HRESULT STDMETHODCALLTYPE ti_p_get_func_desc(ITypeInfo2 *self, UINT index, FUNCDESC **desc)
{
    if (!desc)
        return E_POINTER;
    *desc = nullptr;
    WBUF req = {};
    if (!wb_u32(&req, index))
        return E_OUTOFMEMORY;
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 5, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    hr = rb_funcdesc(&rep, desc);
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ti_p_get_var_desc(ITypeInfo2 *self, UINT index, VARDESC **desc)
{
    if (!desc)
        return E_POINTER;
    *desc = nullptr;
    WBUF req = {};
    if (!wb_u32(&req, index))
        return E_OUTOFMEMORY;
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 6, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    hr = rb_vardesc(&rep, desc);
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ti_p_get_names(ITypeInfo2 *self, MEMBERID id, BSTR *names, UINT max, UINT *count)
{
    if (!names || !count)
        return E_POINTER;
    *count = 0;
    WBUF req = {};
    if (!wb_i32(&req, id) || !wb_u32(&req, max)) {
        wb_free(&req);
        return E_OUTOFMEMORY;
    }
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 7, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    ULONG got = 0;
    if (!rb_u32(&rep, &got) || got > max) {
        proxy_call_end(ch, &msg);
        return RPC_E_INVALID_DATA;
    }
    for (ULONG i = 0; i < got; i++) {
        hr = rb_bstr(&rep, &names[i]);
        if (FAILED(hr)) {
            for (ULONG j = 0; j < i; j++) {
                SysFreeString(names[j]);
                names[j] = nullptr;
            }
            proxy_call_end(ch, &msg);
            return hr;
        }
    }
    *count = got;
    proxy_call_end(ch, &msg);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ti_p_get_ref_type_of_impl(ITypeInfo2 *self, UINT index, HREFTYPE *ref)
{
    if (!ref)
        return E_INVALIDARG;
    *ref = 0;
    WBUF req = {};
    if (!wb_u32(&req, index))
        return E_OUTOFMEMORY;
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 8, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    if (!rb_u32(&rep, ref))
        hr = RPC_E_INVALID_DATA;
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ti_p_get_impl_type_flags(ITypeInfo2 *self, UINT index, INT *flags)
{
    if (!flags)
        return E_POINTER;
    *flags = 0;
    WBUF req = {};
    if (!wb_u32(&req, index))
        return E_OUTOFMEMORY;
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 9, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    LONG val = 0;
    if (!rb_i32(&rep, &val))
        hr = RPC_E_INVALID_DATA;
    else
        *flags = val;
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ti_p_get_ids_of_names(ITypeInfo2 *self, LPOLESTR *names, UINT count, MEMBERID *ids)
{
    if (!names || !ids || !count || count > 0x10000u)
        return E_INVALIDARG;
    for (UINT i = 0; i < count; i++) {
        ids[i] = DISPID_UNKNOWN;
        if (!names[i])
            return E_INVALIDARG;
    }
    WBUF req = {};
    if (!wb_u32(&req, count))
        return E_OUTOFMEMORY;
    for (UINT i = 0; i < count; i++) {
        if (!wb_wstr(&req, names[i])) {
            wb_free(&req);
            return E_OUTOFMEMORY;
        }
    }
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT remote_hr = proxy_call_hr(self, 10, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (!ch)
        return remote_hr;
    if (remote_hr == S_OK || remote_hr == DISP_E_UNKNOWNNAME) {
        for (UINT i = 0; i < count; i++) {
            if (!rb_i32(&rep, &ids[i])) {
                remote_hr = RPC_E_INVALID_DATA;
                break;
            }
        }
    }
    proxy_call_end(ch, &msg);
    return remote_hr;
}

static HRESULT STDMETHODCALLTYPE ti_p_invoke(ITypeInfo2 *self, PVOID instance, MEMBERID id, WORD flags,
                                             DISPPARAMS *params, VARIANT *result, EXCEPINFO *excep, UINT *arg_err)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE ti_p_get_doc(ITypeInfo2 *self, MEMBERID id, BSTR *name, BSTR *doc, DWORD *ctx,
                                              BSTR *file)
{
    return proxy_get_doc(self, 12, id, name, doc, ctx, file);
}

static HRESULT STDMETHODCALLTYPE ti_p_get_dll_entry(ITypeInfo2 *self, MEMBERID id, INVOKEKIND kind, BSTR *dll,
                                                    BSTR *name, WORD *ordinal)
{
    if (dll)
        *dll = nullptr;
    if (name)
        *name = nullptr;
    if (ordinal)
        *ordinal = 0;
    BYTE want = (dll ? 1 : 0) | (name ? 2 : 0) | (ordinal ? 4 : 0);
    WBUF req = {};
    if (!wb_i32(&req, id) || !wb_i32(&req, kind) || !wb_u8(&req, want)) {
        wb_free(&req);
        return E_OUTOFMEMORY;
    }
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 13, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    if ((want & 1) && FAILED(hr = rb_bstr(&rep, dll)))
        goto done;
    if ((want & 2) && FAILED(hr = rb_bstr(&rep, name)))
        goto done;
    if ((want & 4) && !rb_u16(&rep, ordinal)) {
        hr = RPC_E_INVALID_DATA;
        goto done;
    }
done:
    if (FAILED(hr)) {
        if (dll) {
            SysFreeString(*dll);
            *dll = nullptr;
        }
        if (name) {
            SysFreeString(*name);
            *name = nullptr;
        }
    }
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ti_p_get_ref_type_info(ITypeInfo2 *self, HREFTYPE ref, ITypeInfo **info)
{
    return proxy_get_iface_u32(self, 14, ref, &IID_ITypeInfo, (void **)info, E_INVALIDARG);
}

static HRESULT STDMETHODCALLTYPE ti_p_address_of_member(ITypeInfo2 *self, MEMBERID id, INVOKEKIND kind, PVOID *addr)
{
    if (addr)
        *addr = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE ti_p_create_instance(ITypeInfo2 *self, IUnknown *outer, REFIID riid, PVOID *object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!riid)
        return E_INVALIDARG;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    WBUF req = {};
    if (!wb_guid(&req, riid))
        return E_OUTOFMEMORY;
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 16, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    hr = rb_iface(&rep, riid, object);
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ti_p_get_mops(ITypeInfo2 *self, MEMBERID id, BSTR *mops)
{
    if (!mops)
        return E_POINTER;
    *mops = nullptr;
    WBUF req = {};
    if (!wb_i32(&req, id))
        return E_OUTOFMEMORY;
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 17, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    hr = rb_bstr(&rep, mops);
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ti_p_get_containing_lib(ITypeInfo2 *self, ITypeLib **lib, UINT *index)
{
    if (lib)
        *lib = nullptr;
    if (index)
        *index = 0;
    BYTE want = (lib ? 1 : 0) | (index ? 2 : 0);
    WBUF req = {};
    if (!wb_u8(&req, want))
        return E_OUTOFMEMORY;
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 18, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    if ((want & 1) && FAILED(hr = rb_iface(&rep, &IID_ITypeLib, (void **)lib)))
        goto done;
    if (want & 2) {
        ULONG val = 0;
        if (!rb_u32(&rep, &val))
            hr = RPC_E_INVALID_DATA;
        else
            *index = val;
    }
done:
    if (FAILED(hr) && lib && *lib) {
        (*lib)->lpVtbl->Release(*lib);
        *lib = nullptr;
    }
    proxy_call_end(ch, &msg);
    return hr;
}

static void STDMETHODCALLTYPE ti_p_release_type_attr(ITypeInfo2 *self, TYPEATTR *attr) { free_typeattr_local(attr); }
static void STDMETHODCALLTYPE ti_p_release_func_desc(ITypeInfo2 *self, FUNCDESC *desc) { free_funcdesc_local(desc); }
static void STDMETHODCALLTYPE ti_p_release_var_desc(ITypeInfo2 *self, VARDESC *desc) { free_vardesc_local(desc); }

static HRESULT STDMETHODCALLTYPE ti_p_get_type_kind(ITypeInfo2 *self, TYPEKIND *kind)
{
    if (!kind)
        return E_POINTER;
    WBUF req = {};
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 22, &req, &rep, &msg, &ch);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    LONG val = 0;
    if (!rb_i32(&rep, &val))
        hr = RPC_E_INVALID_DATA;
    else
        *kind = (TYPEKIND)val;
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ti_p_get_type_flags(ITypeInfo2 *self, ULONG *flags)
{
    if (!flags)
        return E_INVALIDARG;
    *flags = 0;
    WBUF req = {};
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 23, &req, &rep, &msg, &ch);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    if (!rb_u32(&rep, flags))
        hr = RPC_E_INVALID_DATA;
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ti_p_get_func_idx(ITypeInfo2 *self, MEMBERID id, INVOKEKIND kind, UINT *index)
{
    if (!index)
        return E_POINTER;
    *index = 0;
    WBUF req = {};
    if (!wb_i32(&req, id) || !wb_i32(&req, kind)) {
        wb_free(&req);
        return E_OUTOFMEMORY;
    }
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 24, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    ULONG val = 0;
    if (!rb_u32(&rep, &val))
        hr = RPC_E_INVALID_DATA;
    else
        *index = val;
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ti_p_get_var_idx(ITypeInfo2 *self, MEMBERID id, UINT *index)
{
    if (!index)
        return E_POINTER;
    *index = 0;
    WBUF req = {};
    if (!wb_i32(&req, id))
        return E_OUTOFMEMORY;
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 25, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    ULONG val = 0;
    if (!rb_u32(&rep, &val))
        hr = RPC_E_INVALID_DATA;
    else
        *index = val;
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE ti_p_get_cust(ITypeInfo2 *self, REFGUID guid, VARIANT *value)
{
    if (!guid)
        return E_INVALIDARG;
    WBUF req = {};
    if (!wb_guid(&req, guid))
        return E_OUTOFMEMORY;
    return proxy_get_variant_req(self, 26, &req, value);
}

static HRESULT STDMETHODCALLTYPE ti_p_get_func_cust(ITypeInfo2 *self, UINT index, REFGUID guid, VARIANT *value)
{
    if (!guid)
        return E_INVALIDARG;
    WBUF req = {};
    if (!wb_u32(&req, index) || !wb_guid(&req, guid)) {
        wb_free(&req);
        return E_OUTOFMEMORY;
    }
    return proxy_get_variant_req(self, 27, &req, value);
}

static HRESULT STDMETHODCALLTYPE ti_p_get_param_cust(ITypeInfo2 *self, UINT func, UINT param, REFGUID guid,
                                                     VARIANT *value)
{
    if (!guid)
        return E_INVALIDARG;
    WBUF req = {};
    if (!wb_u32(&req, func) || !wb_u32(&req, param) || !wb_guid(&req, guid)) {
        wb_free(&req);
        return E_OUTOFMEMORY;
    }
    return proxy_get_variant_req(self, 28, &req, value);
}

static HRESULT STDMETHODCALLTYPE ti_p_get_var_cust(ITypeInfo2 *self, UINT index, REFGUID guid, VARIANT *value)
{
    if (!guid)
        return E_INVALIDARG;
    WBUF req = {};
    if (!wb_u32(&req, index) || !wb_guid(&req, guid)) {
        wb_free(&req);
        return E_OUTOFMEMORY;
    }
    return proxy_get_variant_req(self, 29, &req, value);
}

static HRESULT STDMETHODCALLTYPE ti_p_get_impl_cust(ITypeInfo2 *self, UINT index, REFGUID guid, VARIANT *value)
{
    if (!guid)
        return E_INVALIDARG;
    WBUF req = {};
    if (!wb_u32(&req, index) || !wb_guid(&req, guid)) {
        wb_free(&req);
        return E_OUTOFMEMORY;
    }
    return proxy_get_variant_req(self, 30, &req, value);
}

static HRESULT STDMETHODCALLTYPE ti_p_get_doc2(ITypeInfo2 *self, MEMBERID id, LCID lcid, BSTR *help, DWORD *ctx,
                                               BSTR *dll)
{
    return proxy_get_doc2(self, 31, id, lcid, help, ctx, dll);
}

static HRESULT STDMETHODCALLTYPE ti_p_get_all_cust(ITypeInfo2 *self, CUSTDATA *data)
{
    WBUF req = {};
    return proxy_get_custdata_req(self, 32, &req, data);
}

static HRESULT STDMETHODCALLTYPE ti_p_get_all_func_cust(ITypeInfo2 *self, UINT index, CUSTDATA *data)
{
    WBUF req = {};
    if (!wb_u32(&req, index))
        return E_OUTOFMEMORY;
    return proxy_get_custdata_req(self, 33, &req, data);
}

static HRESULT STDMETHODCALLTYPE ti_p_get_all_param_cust(ITypeInfo2 *self, UINT func, UINT param, CUSTDATA *data)
{
    WBUF req = {};
    if (!wb_u32(&req, func) || !wb_u32(&req, param)) {
        wb_free(&req);
        return E_OUTOFMEMORY;
    }
    return proxy_get_custdata_req(self, 34, &req, data);
}

static HRESULT STDMETHODCALLTYPE ti_p_get_all_var_cust(ITypeInfo2 *self, UINT index, CUSTDATA *data)
{
    WBUF req = {};
    if (!wb_u32(&req, index))
        return E_OUTOFMEMORY;
    return proxy_get_custdata_req(self, 35, &req, data);
}

static HRESULT STDMETHODCALLTYPE ti_p_get_all_impl_cust(ITypeInfo2 *self, UINT index, CUSTDATA *data)
{
    WBUF req = {};
    if (!wb_u32(&req, index))
        return E_OUTOFMEMORY;
    return proxy_get_custdata_req(self, 36, &req, data);
}

static const ITypeInfo2Vtbl g_ti_proxy_vtbl = {
    (HRESULT(STDMETHODCALLTYPE *)(ITypeInfo2 *, REFIID, void **))iface_qi,
    (ULONG(STDMETHODCALLTYPE *)(ITypeInfo2 *))iface_addref,
    (ULONG(STDMETHODCALLTYPE *)(ITypeInfo2 *))iface_release,
    ti_p_get_type_attr,
    ti_p_get_type_comp,
    ti_p_get_func_desc,
    ti_p_get_var_desc,
    ti_p_get_names,
    ti_p_get_ref_type_of_impl,
    ti_p_get_impl_type_flags,
    ti_p_get_ids_of_names,
    ti_p_invoke,
    ti_p_get_doc,
    ti_p_get_dll_entry,
    ti_p_get_ref_type_info,
    ti_p_address_of_member,
    ti_p_create_instance,
    ti_p_get_mops,
    ti_p_get_containing_lib,
    ti_p_release_type_attr,
    ti_p_release_func_desc,
    ti_p_release_var_desc,
    ti_p_get_type_kind,
    ti_p_get_type_flags,
    ti_p_get_func_idx,
    ti_p_get_var_idx,
    ti_p_get_cust,
    ti_p_get_func_cust,
    ti_p_get_param_cust,
    ti_p_get_var_cust,
    ti_p_get_impl_cust,
    ti_p_get_doc2,
    ti_p_get_all_cust,
    ti_p_get_all_func_cust,
    ti_p_get_all_param_cust,
    ti_p_get_all_var_cust,
    ti_p_get_all_impl_cust,
};

/* ------------------------------------------------------------------ ITypeLib2 proxy */

static UINT STDMETHODCALLTYPE tl_p_get_type_info_count(ITypeLib2 *self)
{
    WBUF req = {};
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    if (FAILED(proxy_call(self, 3, &req, &rep, &msg, &ch))) {
        if (ch)
            proxy_call_end(ch, &msg);
        return 0;
    }
    ULONG count = 0;
    rb_u32(&rep, &count);
    proxy_call_end(ch, &msg);
    return count;
}

static HRESULT STDMETHODCALLTYPE tl_p_get_type_info(ITypeLib2 *self, UINT index, ITypeInfo **info)
{
    return proxy_get_iface_u32(self, 4, index, &IID_ITypeInfo, (void **)info, E_POINTER);
}

static HRESULT STDMETHODCALLTYPE tl_p_get_type_info_type(ITypeLib2 *self, UINT index, TYPEKIND *kind)
{
    if (!kind)
        return E_POINTER;
    WBUF req = {};
    if (!wb_u32(&req, index))
        return E_OUTOFMEMORY;
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 5, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    LONG val = 0;
    if (!rb_i32(&rep, &val))
        hr = RPC_E_INVALID_DATA;
    else
        *kind = (TYPEKIND)val;
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE tl_p_get_type_info_of_guid(ITypeLib2 *self, REFGUID guid, ITypeInfo **info)
{
    if (!info)
        return E_POINTER;
    *info = nullptr;
    if (!guid)
        return E_INVALIDARG;
    WBUF req = {};
    if (!wb_guid(&req, guid))
        return E_OUTOFMEMORY;
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 6, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    hr = rb_iface(&rep, &IID_ITypeInfo, (void **)info);
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE tl_p_get_lib_attr(ITypeLib2 *self, TLIBATTR **attr)
{
    if (!attr)
        return E_POINTER;
    *attr = nullptr;
    WBUF req = {};
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 7, &req, &rep, &msg, &ch);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    TLIBATTR *a = AutAllocZero(sizeof(*a));
    if (!a) {
        proxy_call_end(ch, &msg);
        return E_OUTOFMEMORY;
    }
    LONG sk = 0;
    if (!rb_guid(&rep, &a->guid) || !rb_u32(&rep, &a->lcid) || !rb_i32(&rep, &sk) ||
        !rb_u16(&rep, &a->wMajorVerNum) || !rb_u16(&rep, &a->wMinorVerNum) || !rb_u16(&rep, &a->wLibFlags)) {
        AutFree(a);
        proxy_call_end(ch, &msg);
        return RPC_E_INVALID_DATA;
    }
    a->syskind = (SYSKIND)sk;
    *attr = a;
    proxy_call_end(ch, &msg);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE tl_p_get_type_comp(ITypeLib2 *self, ITypeComp **comp)
{
    return proxy_get_iface_arg0(self, 8, &IID_ITypeComp, (void **)comp);
}

static HRESULT STDMETHODCALLTYPE tl_p_get_doc(ITypeLib2 *self, INT index, BSTR *name, BSTR *doc, DWORD *ctx, BSTR *file)
{
    return proxy_get_doc(self, 9, index, name, doc, ctx, file);
}

static HRESULT STDMETHODCALLTYPE tl_p_is_name(ITypeLib2 *self, LPOLESTR name, ULONG hash, BOOL *found)
{
    if (!name || !found)
        return E_INVALIDARG;
    *found = FALSE;
    SIZE_T orig_len = wcslen(name);
    WBUF req = {};
    if (!wb_wstr(&req, name) || !wb_u32(&req, hash)) {
        wb_free(&req);
        return E_OUTOFMEMORY;
    }
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 10, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    LONG f = 0;
    WCHAR *updated = nullptr;
    if (!rb_i32(&rep, &f)) {
        proxy_call_end(ch, &msg);
        return RPC_E_INVALID_DATA;
    }
    hr = rb_wstr(&rep, &updated);
    if (SUCCEEDED(hr) && f && updated && wcslen(updated) == orig_len)
        memcpy(name, updated, (orig_len + 1) * sizeof(WCHAR));
    AutFree(updated);
    *found = f != 0;
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE tl_p_find_name(ITypeLib2 *self, LPOLESTR name, ULONG hash, ITypeInfo **infos,
                                                MEMBERID *ids, USHORT *count)
{
    if (!name || !infos || !ids || !count)
        return E_INVALIDARG;
    USHORT limit = *count;
    *count = 0;
    WBUF req = {};
    if (!wb_wstr(&req, name) || !wb_u32(&req, hash) || !wb_u16(&req, limit)) {
        wb_free(&req);
        return E_OUTOFMEMORY;
    }
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 11, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    USHORT got = 0;
    if (!rb_u16(&rep, &got) || got > limit) {
        proxy_call_end(ch, &msg);
        return RPC_E_INVALID_DATA;
    }
    for (USHORT i = 0; i < got; i++)
        infos[i] = nullptr;
    for (USHORT i = 0; i < got; i++) {
        hr = rb_iface(&rep, &IID_ITypeInfo, (void **)&infos[i]);
        if (FAILED(hr) || !rb_i32(&rep, &ids[i])) {
            if (SUCCEEDED(hr))
                hr = RPC_E_INVALID_DATA;
            for (USHORT j = 0; j <= i; j++)
                AutRelease(infos[j]);
            for (USHORT j = 0; j < got; j++)
                infos[j] = nullptr;
            proxy_call_end(ch, &msg);
            return hr;
        }
    }
    *count = got;
    proxy_call_end(ch, &msg);
    return S_OK;
}

static void STDMETHODCALLTYPE tl_p_release_attr(ITypeLib2 *self, TLIBATTR *attr) { AutFree(attr); }

static HRESULT STDMETHODCALLTYPE tl_p_get_cust(ITypeLib2 *self, REFGUID guid, VARIANT *value)
{
    if (!guid)
        return E_INVALIDARG;
    WBUF req = {};
    if (!wb_guid(&req, guid))
        return E_OUTOFMEMORY;
    return proxy_get_variant_req(self, 13, &req, value);
}

static HRESULT STDMETHODCALLTYPE tl_p_get_stats(ITypeLib2 *self, ULONG *unique, ULONG *changed)
{
    if (unique)
        *unique = 0;
    if (changed)
        *changed = 0;
    BYTE want = (unique ? 1 : 0) | (changed ? 2 : 0);
    WBUF req = {};
    if (!wb_u8(&req, want))
        return E_OUTOFMEMORY;
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 14, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    if ((want & 1) && !rb_u32(&rep, unique))
        hr = RPC_E_INVALID_DATA;
    else if ((want & 2) && !rb_u32(&rep, changed))
        hr = RPC_E_INVALID_DATA;
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE tl_p_get_doc2(ITypeLib2 *self, INT index, LCID lcid, BSTR *help, DWORD *ctx, BSTR *dll)
{
    return proxy_get_doc2(self, 15, index, lcid, help, ctx, dll);
}

static HRESULT STDMETHODCALLTYPE tl_p_get_all_cust(ITypeLib2 *self, CUSTDATA *data)
{
    WBUF req = {};
    return proxy_get_custdata_req(self, 16, &req, data);
}

static const ITypeLib2Vtbl g_tl_proxy_vtbl = {
    (HRESULT(STDMETHODCALLTYPE *)(ITypeLib2 *, REFIID, void **))iface_qi,
    (ULONG(STDMETHODCALLTYPE *)(ITypeLib2 *))iface_addref,
    (ULONG(STDMETHODCALLTYPE *)(ITypeLib2 *))iface_release,
    tl_p_get_type_info_count,
    tl_p_get_type_info,
    tl_p_get_type_info_type,
    tl_p_get_type_info_of_guid,
    tl_p_get_lib_attr,
    tl_p_get_type_comp,
    tl_p_get_doc,
    tl_p_is_name,
    tl_p_find_name,
    tl_p_release_attr,
    tl_p_get_cust,
    tl_p_get_stats,
    tl_p_get_doc2,
    tl_p_get_all_cust,
};

/* ------------------------------------------------------------------ ITypeComp proxy */

static HRESULT STDMETHODCALLTYPE tc_p_bind(ITypeComp *self, LPOLESTR name, ULONG hash, WORD flags, ITypeInfo **info,
                                           DESCKIND *kind, BINDPTR *bind)
{
    if (!name || !info || !kind || !bind)
        return E_INVALIDARG;
    *info = nullptr;
    *kind = DESCKIND_NONE;
    memset(bind, 0, sizeof(*bind));
    WBUF req = {};
    if (!wb_wstr(&req, name) || !wb_u32(&req, hash) || !wb_u16(&req, flags)) {
        wb_free(&req);
        return E_OUTOFMEMORY;
    }
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 3, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    LONG dk = DESCKIND_NONE;
    if (!rb_i32(&rep, &dk)) {
        proxy_call_end(ch, &msg);
        return RPC_E_INVALID_DATA;
    }
    hr = rb_iface(&rep, &IID_ITypeInfo, (void **)info);
    if (SUCCEEDED(hr)) {
        switch ((DESCKIND)dk) {
        case DESCKIND_FUNCDESC:
            hr = rb_funcdesc(&rep, &bind->lpfuncdesc);
            break;
        case DESCKIND_VARDESC:
        case DESCKIND_IMPLICITAPPOBJ:
            hr = rb_vardesc(&rep, &bind->lpvardesc);
            break;
        case DESCKIND_TYPECOMP:
            hr = rb_iface(&rep, &IID_ITypeComp, (void **)&bind->lptcomp);
            break;
        case DESCKIND_NONE:
        default:
            break;
        }
    }
    if (FAILED(hr)) {
        AutRelease(*info);
        *info = nullptr;
        memset(bind, 0, sizeof(*bind));
        *kind = DESCKIND_NONE;
    } else {
        *kind = (DESCKIND)dk;
    }
    proxy_call_end(ch, &msg);
    return hr;
}

static HRESULT STDMETHODCALLTYPE tc_p_bind_type(ITypeComp *self, LPOLESTR name, ULONG hash, ITypeInfo **info,
                                                ITypeComp **comp)
{
    if (!name || !info || !comp)
        return E_INVALIDARG;
    *info = nullptr;
    *comp = nullptr;
    WBUF req = {};
    if (!wb_wstr(&req, name) || !wb_u32(&req, hash)) {
        wb_free(&req);
        return E_OUTOFMEMORY;
    }
    RBUF rep = {};
    RPCOLEMESSAGE msg = {};
    IRpcChannelBuffer *ch = nullptr;
    HRESULT hr = proxy_call_hr(self, 4, &req, &rep, &msg, &ch);
    wb_free(&req);
    if (FAILED(hr)) {
        if (ch)
            proxy_call_end(ch, &msg);
        return hr;
    }
    hr = rb_iface(&rep, &IID_ITypeInfo, (void **)info);
    if (SUCCEEDED(hr))
        hr = rb_iface(&rep, &IID_ITypeComp, (void **)comp);
    if (FAILED(hr)) {
        AutRelease(*info);
        AutRelease(*comp);
        *info = nullptr;
        *comp = nullptr;
    }
    proxy_call_end(ch, &msg);
    return hr;
}

static const ITypeCompVtbl g_tc_proxy_vtbl = {
    (HRESULT(STDMETHODCALLTYPE *)(ITypeComp *, REFIID, void **))iface_qi,
    (ULONG(STDMETHODCALLTYPE *)(ITypeComp *))iface_addref,
    (ULONG(STDMETHODCALLTYPE *)(ITypeComp *))iface_release,
    tc_p_bind,
    tc_p_bind_type,
};

/* ------------------------------------------------------------------ IRpcProxyBuffer */

static BOOL is_ti_iid(REFIID iid)
{
    return IsEqualGUID(iid, &IID_ITypeInfo) || IsEqualGUID(iid, &IID_ITypeInfo2);
}

static BOOL is_tl_iid(REFIID iid)
{
    return IsEqualGUID(iid, &IID_ITypeLib) || IsEqualGUID(iid, &IID_ITypeLib2);
}

static BOOL iid_matches(const IID *owned, REFIID asked)
{
    if (IsEqualGUID(owned, asked))
        return TRUE;
    if (IsEqualGUID(owned, &IID_ITypeInfo2) && IsEqualGUID(asked, &IID_ITypeInfo))
        return TRUE;
    if (IsEqualGUID(owned, &IID_ITypeLib2) && IsEqualGUID(asked, &IID_ITypeLib))
        return TRUE;
    return FALSE;
}

static HRESULT STDMETHODCALLTYPE pb_query(IRpcProxyBuffer *This, REFIID riid, void **object)
{
    TI_PROXY *p = proxy_from_buf(This);
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IRpcProxyBuffer)) {
        *object = &p->lpVtbl;
    } else if (iid_matches(&p->Iid, riid)) {
        *object = &p->IfaceVtbl;
    } else {
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&p->Refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE pb_addref(IRpcProxyBuffer *This)
{
    return (ULONG)InterlockedIncrement(&proxy_from_buf(This)->Refs);
}

static void STDMETHODCALLTYPE pb_disconnect(IRpcProxyBuffer *This)
{
    TI_PROXY *p = proxy_from_buf(This);
    IRpcChannelBuffer *old = (IRpcChannelBuffer *)InterlockedExchangePointer((void *volatile *)&p->Channel, nullptr);
    if (old)
        old->lpVtbl->Release(old);
}

static ULONG STDMETHODCALLTYPE pb_release(IRpcProxyBuffer *This)
{
    TI_PROXY *p = proxy_from_buf(This);
    LONG refs = InterlockedDecrement(&p->Refs);
    if (refs)
        return (ULONG)refs;
    pb_disconnect(This);
    AutFree(p);
    return 0;
}

static HRESULT STDMETHODCALLTYPE pb_connect(IRpcProxyBuffer *This, IRpcChannelBuffer *channel)
{
    TI_PROXY *p = proxy_from_buf(This);
    if (!channel)
        return E_INVALIDARG;
    channel->lpVtbl->AddRef(channel);
    IRpcChannelBuffer *old = (IRpcChannelBuffer *)InterlockedExchangePointer((void *volatile *)&p->Channel, channel);
    if (old)
        old->lpVtbl->Release(old);
    return S_OK;
}

static const IRpcProxyBufferVtbl g_pb_vtbl = {pb_query, pb_addref, pb_release, pb_connect, pb_disconnect};

/* ------------------------------------------------------------------ stub invocation helpers */

static HRESULT stub_doc(ITypeInfo2 *ti, ITypeLib2 *tl, BOOL is_ti, RBUF *in, WBUF *out)
{
    LONG id = 0;
    BYTE want = 0;
    if (!rb_i32(in, &id) || !rb_u8(in, &want))
        return RPC_E_INVALID_DATA;
    BSTR name = nullptr, doc = nullptr, file = nullptr;
    DWORD ctx = 0;
    HRESULT hr = is_ti ? ti->lpVtbl->GetDocumentation(ti, (MEMBERID)id, (want & 1) ? &name : nullptr,
                                                      (want & 2) ? &doc : nullptr, (want & 4) ? &ctx : nullptr,
                                                      (want & 8) ? &file : nullptr)
                       : tl->lpVtbl->GetDocumentation(tl, id, (want & 1) ? &name : nullptr,
                                                      (want & 2) ? &doc : nullptr, (want & 4) ? &ctx : nullptr,
                                                      (want & 8) ? &file : nullptr);
    if (!wb_i32(out, hr))
        hr = E_OUTOFMEMORY;
    else if (SUCCEEDED(hr)) {
        if ((want & 1) && !wb_bstr(out, name))
            hr = E_OUTOFMEMORY;
        else if ((want & 2) && !wb_bstr(out, doc))
            hr = E_OUTOFMEMORY;
        else if ((want & 4) && !wb_u32(out, ctx))
            hr = E_OUTOFMEMORY;
        else if ((want & 8) && !wb_bstr(out, file))
            hr = E_OUTOFMEMORY;
    }
    SysFreeString(name);
    SysFreeString(doc);
    SysFreeString(file);
    return SUCCEEDED(hr) || hr != E_OUTOFMEMORY ? S_OK : E_OUTOFMEMORY;
}

static HRESULT stub_doc2(ITypeInfo2 *ti, ITypeLib2 *tl, BOOL is_ti, RBUF *in, WBUF *out)
{
    LONG id = 0;
    LCID lcid = 0;
    BYTE want = 0;
    if (!rb_i32(in, &id) || !rb_u32(in, &lcid) || !rb_u8(in, &want))
        return RPC_E_INVALID_DATA;
    BSTR help = nullptr, dll = nullptr;
    DWORD ctx = 0;
    HRESULT hr = is_ti ? ti->lpVtbl->GetDocumentation2(ti, (MEMBERID)id, lcid, (want & 1) ? &help : nullptr,
                                                       (want & 2) ? &ctx : nullptr, (want & 4) ? &dll : nullptr)
                       : tl->lpVtbl->GetDocumentation2(tl, id, lcid, (want & 1) ? &help : nullptr,
                                                       (want & 2) ? &ctx : nullptr, (want & 4) ? &dll : nullptr);
    if (!wb_i32(out, hr))
        hr = E_OUTOFMEMORY;
    else if (SUCCEEDED(hr)) {
        if ((want & 1) && !wb_bstr(out, help))
            hr = E_OUTOFMEMORY;
        else if ((want & 2) && !wb_u32(out, ctx))
            hr = E_OUTOFMEMORY;
        else if ((want & 4) && !wb_bstr(out, dll))
            hr = E_OUTOFMEMORY;
    }
    SysFreeString(help);
    SysFreeString(dll);
    return hr == E_OUTOFMEMORY ? E_OUTOFMEMORY : S_OK;
}

static HRESULT stub_ti_invoke(ITypeInfo2 *ti, ULONG method, RBUF *in, WBUF *out, IRpcChannelBuffer *ch)
{
    switch (method) {
    case 3: { /* GetTypeAttr */
        TYPEATTR *attr = nullptr;
        HRESULT hr = ti->lpVtbl->GetTypeAttr(ti, &attr);
        if (!wb_i32(out, hr)) {
            if (attr)
                ti->lpVtbl->ReleaseTypeAttr(ti, attr);
            return E_OUTOFMEMORY;
        }
        HRESULT ser = S_OK;
        if (SUCCEEDED(hr))
            ser = attr ? wb_typeattr(out, attr) : RPC_E_INVALID_DATA;
        if (attr)
            ti->lpVtbl->ReleaseTypeAttr(ti, attr);
        return ser;
    }
    case 4: { /* GetTypeComp */
        ITypeComp *comp = nullptr;
        HRESULT hr = ti->lpVtbl->GetTypeComp(ti, &comp);
        if (!wb_i32(out, hr)) {
            AutRelease(comp);
            return E_OUTOFMEMORY;
        }
        HRESULT ser = SUCCEEDED(hr) ? wb_iface(out, ch, &IID_ITypeComp, (IUnknown *)comp) : S_OK;
        AutRelease(comp);
        return ser;
    }
    case 5: { /* GetFuncDesc */
        ULONG idx = 0;
        if (!rb_u32(in, &idx))
            return RPC_E_INVALID_DATA;
        FUNCDESC *fd = nullptr;
        HRESULT hr = ti->lpVtbl->GetFuncDesc(ti, idx, &fd);
        if (!wb_i32(out, hr)) {
            if (fd)
                ti->lpVtbl->ReleaseFuncDesc(ti, fd);
            return E_OUTOFMEMORY;
        }
        HRESULT ser = S_OK;
        if (SUCCEEDED(hr))
            ser = fd ? wb_funcdesc(out, ch, fd) : RPC_E_INVALID_DATA;
        if (fd)
            ti->lpVtbl->ReleaseFuncDesc(ti, fd);
        return ser;
    }
    case 6: { /* GetVarDesc */
        ULONG idx = 0;
        if (!rb_u32(in, &idx))
            return RPC_E_INVALID_DATA;
        VARDESC *vd = nullptr;
        HRESULT hr = ti->lpVtbl->GetVarDesc(ti, idx, &vd);
        if (!wb_i32(out, hr)) {
            if (vd)
                ti->lpVtbl->ReleaseVarDesc(ti, vd);
            return E_OUTOFMEMORY;
        }
        HRESULT ser = S_OK;
        if (SUCCEEDED(hr))
            ser = vd ? wb_vardesc(out, ch, vd) : RPC_E_INVALID_DATA;
        if (vd)
            ti->lpVtbl->ReleaseVarDesc(ti, vd);
        return ser;
    }
    case 7: { /* GetNames */
        MEMBERID id = 0;
        ULONG max = 0;
        if (!rb_i32(in, &id) || !rb_u32(in, &max) || max > 0x10000u)
            return RPC_E_INVALID_DATA;
        BSTR stack_names[16];
        BSTR *names = max <= 16 ? stack_names : AutAllocZero((SIZE_T)max * sizeof(BSTR));
        if (!names)
            return E_OUTOFMEMORY;
        if (max <= 16)
            memset(stack_names, 0, sizeof(stack_names));
        UINT got = 0;
        HRESULT hr = ti->lpVtbl->GetNames(ti, id, names, max, &got);
        HRESULT ser = S_OK;
        if (!wb_i32(out, hr))
            ser = E_OUTOFMEMORY;
        else if (SUCCEEDED(hr)) {
            if (!wb_u32(out, got))
                ser = E_OUTOFMEMORY;
            for (UINT i = 0; i < got && SUCCEEDED(ser); i++)
                if (!wb_bstr(out, names[i]))
                    ser = E_OUTOFMEMORY;
        }
        for (UINT i = 0; i < got; i++)
            SysFreeString(names[i]);
        if (names != stack_names)
            AutFree(names);
        return ser;
    }
    case 8: { /* GetRefTypeOfImplType */
        ULONG idx = 0;
        if (!rb_u32(in, &idx))
            return RPC_E_INVALID_DATA;
        HREFTYPE ref = 0;
        HRESULT hr = ti->lpVtbl->GetRefTypeOfImplType(ti, idx, &ref);
        if (!wb_i32(out, hr))
            return E_OUTOFMEMORY;
        if (SUCCEEDED(hr) && !wb_u32(out, ref))
            return E_OUTOFMEMORY;
        return S_OK;
    }
    case 9: { /* GetImplTypeFlags */
        ULONG idx = 0;
        if (!rb_u32(in, &idx))
            return RPC_E_INVALID_DATA;
        INT flags = 0;
        HRESULT hr = ti->lpVtbl->GetImplTypeFlags(ti, idx, &flags);
        if (!wb_i32(out, hr))
            return E_OUTOFMEMORY;
        if (SUCCEEDED(hr) && !wb_i32(out, flags))
            return E_OUTOFMEMORY;
        return S_OK;
    }
    case 10: { /* GetIDsOfNames */
        ULONG count = 0;
        if (!rb_u32(in, &count) || !count || count > 0x10000u)
            return RPC_E_INVALID_DATA;
        LPOLESTR *names = AutAllocZero((SIZE_T)count * sizeof(LPOLESTR));
        MEMBERID *ids = AutAllocZero((SIZE_T)count * sizeof(MEMBERID));
        if (!names || !ids) {
            AutFree(names);
            AutFree(ids);
            return E_OUTOFMEMORY;
        }
        HRESULT hr = S_OK;
        for (ULONG i = 0; i < count && SUCCEEDED(hr); i++)
            hr = rb_wstr(in, &names[i]);
        if (SUCCEEDED(hr)) {
            HRESULT call_hr = ti->lpVtbl->GetIDsOfNames(ti, names, count, ids);
            if (!wb_i32(out, call_hr))
                hr = E_OUTOFMEMORY;
            else if (call_hr == S_OK || call_hr == DISP_E_UNKNOWNNAME) {
                for (ULONG i = 0; i < count; i++)
                    if (!wb_i32(out, ids[i])) {
                        hr = E_OUTOFMEMORY;
                        break;
                    }
            }
        }
        for (ULONG i = 0; i < count; i++)
            AutFree(names[i]);
        AutFree(names);
        AutFree(ids);
        return hr;
    }
    case 12: /* GetDocumentation */
        return stub_doc(ti, nullptr, TRUE, in, out);
    case 13: { /* GetDllEntry */
        MEMBERID id = 0;
        LONG kind = 0;
        BYTE want = 0;
        if (!rb_i32(in, &id) || !rb_i32(in, &kind) || !rb_u8(in, &want))
            return RPC_E_INVALID_DATA;
        BSTR dll = nullptr, name = nullptr;
        WORD ord = 0;
        HRESULT hr = ti->lpVtbl->GetDllEntry(ti, id, (INVOKEKIND)kind, (want & 1) ? &dll : nullptr,
                                             (want & 2) ? &name : nullptr, (want & 4) ? &ord : nullptr);
        HRESULT ser = S_OK;
        if (!wb_i32(out, hr))
            ser = E_OUTOFMEMORY;
        else if (SUCCEEDED(hr)) {
            if ((want & 1) && !wb_bstr(out, dll))
                ser = E_OUTOFMEMORY;
            else if ((want & 2) && !wb_bstr(out, name))
                ser = E_OUTOFMEMORY;
            else if ((want & 4) && !wb_u16(out, ord))
                ser = E_OUTOFMEMORY;
        }
        SysFreeString(dll);
        SysFreeString(name);
        return ser;
    }
    case 14: { /* GetRefTypeInfo */
        HREFTYPE ref = 0;
        if (!rb_u32(in, &ref))
            return RPC_E_INVALID_DATA;
        ITypeInfo *info = nullptr;
        HRESULT hr = ti->lpVtbl->GetRefTypeInfo(ti, ref, &info);
        if (!wb_i32(out, hr)) {
            AutRelease(info);
            return E_OUTOFMEMORY;
        }
        HRESULT ser = SUCCEEDED(hr) ? wb_iface(out, ch, &IID_ITypeInfo, (IUnknown *)info) : S_OK;
        AutRelease(info);
        return ser;
    }
    case 16: { /* CreateInstance */
        IID riid = {};
        if (!rb_guid(in, &riid))
            return RPC_E_INVALID_DATA;
        void *obj = nullptr;
        HRESULT hr = ti->lpVtbl->CreateInstance(ti, nullptr, &riid, &obj);
        if (!wb_i32(out, hr)) {
            AutRelease(obj);
            return E_OUTOFMEMORY;
        }
        HRESULT ser = SUCCEEDED(hr) ? wb_iface(out, ch, &riid, (IUnknown *)obj) : S_OK;
        AutRelease(obj);
        return ser;
    }
    case 17: { /* GetMops */
        MEMBERID id = 0;
        if (!rb_i32(in, &id))
            return RPC_E_INVALID_DATA;
        BSTR mops = nullptr;
        HRESULT hr = ti->lpVtbl->GetMops(ti, id, &mops);
        HRESULT ser = S_OK;
        if (!wb_i32(out, hr) || (SUCCEEDED(hr) && !wb_bstr(out, mops)))
            ser = E_OUTOFMEMORY;
        SysFreeString(mops);
        return ser;
    }
    case 18: { /* GetContainingTypeLib */
        BYTE want = 0;
        if (!rb_u8(in, &want))
            return RPC_E_INVALID_DATA;
        ITypeLib *lib = nullptr;
        UINT idx = 0;
        HRESULT hr = ti->lpVtbl->GetContainingTypeLib(ti, (want & 1) ? &lib : nullptr, (want & 2) ? &idx : nullptr);
        HRESULT ser = S_OK;
        if (!wb_i32(out, hr))
            ser = E_OUTOFMEMORY;
        else if (SUCCEEDED(hr)) {
            if (want & 1)
                ser = wb_iface(out, ch, &IID_ITypeLib, (IUnknown *)lib);
            if (SUCCEEDED(ser) && (want & 2) && !wb_u32(out, idx))
                ser = E_OUTOFMEMORY;
        }
        AutRelease(lib);
        return ser;
    }
    case 22: { /* GetTypeKind */
        TYPEKIND kind = TKIND_ENUM;
        HRESULT hr = ti->lpVtbl->GetTypeKind(ti, &kind);
        if (!wb_i32(out, hr) || (SUCCEEDED(hr) && !wb_i32(out, kind)))
            return E_OUTOFMEMORY;
        return S_OK;
    }
    case 23: { /* GetTypeFlags */
        ULONG flags = 0;
        HRESULT hr = ti->lpVtbl->GetTypeFlags(ti, &flags);
        if (!wb_i32(out, hr) || (SUCCEEDED(hr) && !wb_u32(out, flags)))
            return E_OUTOFMEMORY;
        return S_OK;
    }
    case 24: { /* GetFuncIndexOfMemId */
        MEMBERID id = 0;
        LONG kind = 0;
        if (!rb_i32(in, &id) || !rb_i32(in, &kind))
            return RPC_E_INVALID_DATA;
        UINT idx = 0;
        HRESULT hr = ti->lpVtbl->GetFuncIndexOfMemId(ti, id, (INVOKEKIND)kind, &idx);
        if (!wb_i32(out, hr) || (SUCCEEDED(hr) && !wb_u32(out, idx)))
            return E_OUTOFMEMORY;
        return S_OK;
    }
    case 25: { /* GetVarIndexOfMemId */
        MEMBERID id = 0;
        if (!rb_i32(in, &id))
            return RPC_E_INVALID_DATA;
        UINT idx = 0;
        HRESULT hr = ti->lpVtbl->GetVarIndexOfMemId(ti, id, &idx);
        if (!wb_i32(out, hr) || (SUCCEEDED(hr) && !wb_u32(out, idx)))
            return E_OUTOFMEMORY;
        return S_OK;
    }
    case 26:
    case 27:
    case 28:
    case 29:
    case 30: { /* Get*CustData */
        ULONG a = 0, b = 0;
        GUID g = {};
        if ((method == 27 || method == 29 || method == 30) && !rb_u32(in, &a))
            return RPC_E_INVALID_DATA;
        if (method == 28 && (!rb_u32(in, &a) || !rb_u32(in, &b)))
            return RPC_E_INVALID_DATA;
        if (!rb_guid(in, &g))
            return RPC_E_INVALID_DATA;
        VARIANT val;
        VariantInit(&val);
        HRESULT hr = S_OK;
        if (method == 26)
            hr = ti->lpVtbl->GetCustData(ti, &g, &val);
        else if (method == 27)
            hr = ti->lpVtbl->GetFuncCustData(ti, a, &g, &val);
        else if (method == 28)
            hr = ti->lpVtbl->GetParamCustData(ti, a, b, &g, &val);
        else if (method == 29)
            hr = ti->lpVtbl->GetVarCustData(ti, a, &g, &val);
        else
            hr = ti->lpVtbl->GetImplTypeCustData(ti, a, &g, &val);
        HRESULT ser = S_OK;
        if (!wb_i32(out, hr))
            ser = E_OUTOFMEMORY;
        else if (SUCCEEDED(hr))
            ser = wb_variant(out, ch, &val, 0);
        VariantClear(&val);
        return ser;
    }
    case 31: /* GetDocumentation2 */
        return stub_doc2(ti, nullptr, TRUE, in, out);
    case 32:
    case 33:
    case 34:
    case 35:
    case 36: { /* GetAll*CustData */
        ULONG a = 0, b = 0;
        if ((method == 33 || method == 35 || method == 36) && !rb_u32(in, &a))
            return RPC_E_INVALID_DATA;
        if (method == 34 && (!rb_u32(in, &a) || !rb_u32(in, &b)))
            return RPC_E_INVALID_DATA;
        CUSTDATA cd = {};
        HRESULT hr = S_OK;
        if (method == 32)
            hr = ti->lpVtbl->GetAllCustData(ti, &cd);
        else if (method == 33)
            hr = ti->lpVtbl->GetAllFuncCustData(ti, a, &cd);
        else if (method == 34)
            hr = ti->lpVtbl->GetAllParamCustData(ti, a, b, &cd);
        else if (method == 35)
            hr = ti->lpVtbl->GetAllVarCustData(ti, a, &cd);
        else
            hr = ti->lpVtbl->GetAllImplTypeCustData(ti, a, &cd);
        HRESULT ser = S_OK;
        if (!wb_i32(out, hr))
            ser = E_OUTOFMEMORY;
        else if (SUCCEEDED(hr))
            ser = wb_custdata(out, ch, &cd);
        ClearCustData(&cd);
        return ser;
    }
    default:
        return RPC_E_INVALIDMETHOD;
    }
}

static HRESULT stub_tl_invoke(ITypeLib2 *tl, ULONG method, RBUF *in, WBUF *out, IRpcChannelBuffer *ch)
{
    switch (method) {
    case 3: { /* GetTypeInfoCount */
        UINT count = tl->lpVtbl->GetTypeInfoCount(tl);
        return wb_u32(out, count) ? S_OK : E_OUTOFMEMORY;
    }
    case 4: { /* GetTypeInfo */
        ULONG idx = 0;
        if (!rb_u32(in, &idx))
            return RPC_E_INVALID_DATA;
        ITypeInfo *info = nullptr;
        HRESULT hr = tl->lpVtbl->GetTypeInfo(tl, idx, &info);
        if (!wb_i32(out, hr)) {
            AutRelease(info);
            return E_OUTOFMEMORY;
        }
        HRESULT ser = SUCCEEDED(hr) ? wb_iface(out, ch, &IID_ITypeInfo, (IUnknown *)info) : S_OK;
        AutRelease(info);
        return ser;
    }
    case 5: { /* GetTypeInfoType */
        ULONG idx = 0;
        if (!rb_u32(in, &idx))
            return RPC_E_INVALID_DATA;
        TYPEKIND kind = TKIND_ENUM;
        HRESULT hr = tl->lpVtbl->GetTypeInfoType(tl, idx, &kind);
        if (!wb_i32(out, hr) || (SUCCEEDED(hr) && !wb_i32(out, kind)))
            return E_OUTOFMEMORY;
        return S_OK;
    }
    case 6: { /* GetTypeInfoOfGuid */
        GUID g = {};
        if (!rb_guid(in, &g))
            return RPC_E_INVALID_DATA;
        ITypeInfo *info = nullptr;
        HRESULT hr = tl->lpVtbl->GetTypeInfoOfGuid(tl, &g, &info);
        if (!wb_i32(out, hr)) {
            AutRelease(info);
            return E_OUTOFMEMORY;
        }
        HRESULT ser = SUCCEEDED(hr) ? wb_iface(out, ch, &IID_ITypeInfo, (IUnknown *)info) : S_OK;
        AutRelease(info);
        return ser;
    }
    case 7: { /* GetLibAttr */
        TLIBATTR *attr = nullptr;
        HRESULT hr = tl->lpVtbl->GetLibAttr(tl, &attr);
        if (!wb_i32(out, hr)) {
            if (attr)
                tl->lpVtbl->ReleaseTLibAttr(tl, attr);
            return E_OUTOFMEMORY;
        }
        HRESULT ser = S_OK;
        if (SUCCEEDED(hr)) {
            if (!attr)
                ser = RPC_E_INVALID_DATA;
            else if (!wb_guid(out, &attr->guid) || !wb_u32(out, attr->lcid) || !wb_i32(out, attr->syskind) ||
                     !wb_u16(out, attr->wMajorVerNum) || !wb_u16(out, attr->wMinorVerNum) ||
                     !wb_u16(out, attr->wLibFlags))
                ser = E_OUTOFMEMORY;
        }
        if (attr)
            tl->lpVtbl->ReleaseTLibAttr(tl, attr);
        return ser;
    }
    case 8: { /* GetTypeComp */
        ITypeComp *comp = nullptr;
        HRESULT hr = tl->lpVtbl->GetTypeComp(tl, &comp);
        if (!wb_i32(out, hr)) {
            AutRelease(comp);
            return E_OUTOFMEMORY;
        }
        HRESULT ser = SUCCEEDED(hr) ? wb_iface(out, ch, &IID_ITypeComp, (IUnknown *)comp) : S_OK;
        AutRelease(comp);
        return ser;
    }
    case 9: /* GetDocumentation */
        return stub_doc(nullptr, tl, FALSE, in, out);
    case 10: { /* IsName */
        WCHAR *name = nullptr;
        ULONG hash = 0;
        HRESULT hr = rb_wstr(in, &name);
        if (FAILED(hr) || !name || !rb_u32(in, &hash)) {
            AutFree(name);
            return FAILED(hr) ? hr : RPC_E_INVALID_DATA;
        }
        BOOL found = FALSE;
        HRESULT call_hr = tl->lpVtbl->IsName(tl, name, hash, &found);
        HRESULT ser = S_OK;
        if (!wb_i32(out, call_hr))
            ser = E_OUTOFMEMORY;
        else if (SUCCEEDED(call_hr) && (!wb_i32(out, found ? 1 : 0) || !wb_wstr(out, name)))
            ser = E_OUTOFMEMORY;
        AutFree(name);
        return ser;
    }
    case 11: { /* FindName */
        WCHAR *name = nullptr;
        ULONG hash = 0;
        USHORT limit = 0;
        HRESULT hr = rb_wstr(in, &name);
        if (FAILED(hr) || !name || !rb_u32(in, &hash) || !rb_u16(in, &limit)) {
            AutFree(name);
            return FAILED(hr) ? hr : RPC_E_INVALID_DATA;
        }
        ITypeInfo **infos = limit ? AutAllocZero((SIZE_T)limit * sizeof(ITypeInfo *)) : nullptr;
        MEMBERID *ids = limit ? AutAllocZero((SIZE_T)limit * sizeof(MEMBERID)) : nullptr;
        if (limit && (!infos || !ids)) {
            AutFree(name);
            AutFree(infos);
            AutFree(ids);
            return E_OUTOFMEMORY;
        }
        USHORT got = limit;
        ITypeInfo *dummy_info = nullptr;
        MEMBERID dummy_id = 0;
        HRESULT call_hr = tl->lpVtbl->FindName(tl, name, hash, limit ? infos : &dummy_info,
                                               limit ? ids : &dummy_id, &got);
        HRESULT ser = S_OK;
        if (!wb_i32(out, call_hr))
            ser = E_OUTOFMEMORY;
        else if (SUCCEEDED(call_hr)) {
            if (got > limit || !wb_u16(out, got))
                ser = E_OUTOFMEMORY;
            for (USHORT i = 0; i < got && SUCCEEDED(ser); i++) {
                ser = wb_iface(out, ch, &IID_ITypeInfo, (IUnknown *)infos[i]);
                if (SUCCEEDED(ser) && !wb_i32(out, ids[i]))
                    ser = E_OUTOFMEMORY;
            }
        }
        for (USHORT i = 0; i < got && infos; i++)
            AutRelease(infos[i]);
        AutFree(name);
        AutFree(infos);
        AutFree(ids);
        return ser;
    }
    case 13: { /* GetCustData */
        GUID g = {};
        if (!rb_guid(in, &g))
            return RPC_E_INVALID_DATA;
        VARIANT val;
        VariantInit(&val);
        HRESULT hr = tl->lpVtbl->GetCustData(tl, &g, &val);
        HRESULT ser = S_OK;
        if (!wb_i32(out, hr))
            ser = E_OUTOFMEMORY;
        else if (SUCCEEDED(hr))
            ser = wb_variant(out, ch, &val, 0);
        VariantClear(&val);
        return ser;
    }
    case 14: { /* GetLibStatistics */
        BYTE want = 0;
        if (!rb_u8(in, &want))
            return RPC_E_INVALID_DATA;
        ULONG u = 0, c = 0;
        HRESULT hr = tl->lpVtbl->GetLibStatistics(tl, (want & 1) ? &u : nullptr, (want & 2) ? &c : nullptr);
        if (!wb_i32(out, hr))
            return E_OUTOFMEMORY;
        if (SUCCEEDED(hr)) {
            if (((want & 1) && !wb_u32(out, u)) || ((want & 2) && !wb_u32(out, c)))
                return E_OUTOFMEMORY;
        }
        return S_OK;
    }
    case 15: /* GetDocumentation2 */
        return stub_doc2(nullptr, tl, FALSE, in, out);
    case 16: { /* GetAllCustData */
        CUSTDATA cd = {};
        HRESULT hr = tl->lpVtbl->GetAllCustData(tl, &cd);
        HRESULT ser = S_OK;
        if (!wb_i32(out, hr))
            ser = E_OUTOFMEMORY;
        else if (SUCCEEDED(hr))
            ser = wb_custdata(out, ch, &cd);
        ClearCustData(&cd);
        return ser;
    }
    default:
        return RPC_E_INVALIDMETHOD;
    }
}

static HRESULT stub_tc_invoke(ITypeComp *tc, ULONG method, RBUF *in, WBUF *out, IRpcChannelBuffer *ch)
{
    if (method == 3) { /* Bind */
        WCHAR *name = nullptr;
        ULONG hash = 0;
        USHORT flags = 0;
        HRESULT hr = rb_wstr(in, &name);
        if (FAILED(hr) || !name || !rb_u32(in, &hash) || !rb_u16(in, &flags)) {
            AutFree(name);
            return FAILED(hr) ? hr : RPC_E_INVALID_DATA;
        }
        ITypeInfo *info = nullptr;
        DESCKIND dk = DESCKIND_NONE;
        BINDPTR bind = {};
        HRESULT call_hr = tc->lpVtbl->Bind(tc, name, hash, flags, &info, &dk, &bind);
        AutFree(name);
        HRESULT ser = S_OK;
        if (!wb_i32(out, call_hr))
            ser = E_OUTOFMEMORY;
        else if (SUCCEEDED(call_hr)) {
            if (!wb_i32(out, dk))
                ser = E_OUTOFMEMORY;
            else
                ser = wb_iface(out, ch, &IID_ITypeInfo, (IUnknown *)info);
            if (SUCCEEDED(ser)) {
                if (dk == DESCKIND_FUNCDESC && bind.lpfuncdesc)
                    ser = wb_funcdesc(out, ch, bind.lpfuncdesc);
                else if ((dk == DESCKIND_VARDESC || dk == DESCKIND_IMPLICITAPPOBJ) && bind.lpvardesc)
                    ser = wb_vardesc(out, ch, bind.lpvardesc);
                else if (dk == DESCKIND_TYPECOMP)
                    ser = wb_iface(out, ch, &IID_ITypeComp, (IUnknown *)bind.lptcomp);
            }
        }
        if (dk == DESCKIND_FUNCDESC && bind.lpfuncdesc && info)
            info->lpVtbl->ReleaseFuncDesc(info, bind.lpfuncdesc);
        else if ((dk == DESCKIND_VARDESC || dk == DESCKIND_IMPLICITAPPOBJ) && bind.lpvardesc && info)
            info->lpVtbl->ReleaseVarDesc(info, bind.lpvardesc);
        else if (dk == DESCKIND_TYPECOMP)
            AutRelease(bind.lptcomp);
        AutRelease(info);
        return ser;
    }
    if (method == 4) { /* BindType */
        WCHAR *name = nullptr;
        ULONG hash = 0;
        HRESULT hr = rb_wstr(in, &name);
        if (FAILED(hr) || !name || !rb_u32(in, &hash)) {
            AutFree(name);
            return FAILED(hr) ? hr : RPC_E_INVALID_DATA;
        }
        ITypeInfo *info = nullptr;
        ITypeComp *comp = nullptr;
        HRESULT call_hr = tc->lpVtbl->BindType(tc, name, hash, &info, &comp);
        AutFree(name);
        HRESULT ser = S_OK;
        if (!wb_i32(out, call_hr))
            ser = E_OUTOFMEMORY;
        else if (SUCCEEDED(call_hr)) {
            ser = wb_iface(out, ch, &IID_ITypeInfo, (IUnknown *)info);
            if (SUCCEEDED(ser))
                ser = wb_iface(out, ch, &IID_ITypeComp, (IUnknown *)comp);
        }
        AutRelease(info);
        AutRelease(comp);
        return ser;
    }
    return RPC_E_INVALIDMETHOD;
}

/* ------------------------------------------------------------------ IRpcStubBuffer */

static HRESULT STDMETHODCALLTYPE sb_query(IRpcStubBuffer *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IRpcStubBuffer)) {
        *object = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE sb_addref(IRpcStubBuffer *This)
{
    return (ULONG)InterlockedIncrement(&((TI_STUB *)This)->Refs);
}

static void STDMETHODCALLTYPE sb_disconnect(IRpcStubBuffer *This)
{
    TI_STUB *s = (TI_STUB *)This;
    IUnknown *old = (IUnknown *)InterlockedExchangePointer((void *volatile *)&s->Server, nullptr);
    AutRelease(old);
}

static ULONG STDMETHODCALLTYPE sb_release(IRpcStubBuffer *This)
{
    TI_STUB *s = (TI_STUB *)This;
    LONG refs = InterlockedDecrement(&s->Refs);
    if (refs)
        return (ULONG)refs;
    sb_disconnect(This);
    AutFree(s);
    return 0;
}

static HRESULT STDMETHODCALLTYPE sb_connect(IRpcStubBuffer *This, IUnknown *server)
{
    TI_STUB *s = (TI_STUB *)This;
    if (!server)
        return E_POINTER;
    IUnknown *obj = nullptr;
    HRESULT hr = server->lpVtbl->QueryInterface(server, &s->Iid, (void **)&obj);
    if (FAILED(hr))
        return hr;
    IUnknown *old = (IUnknown *)InterlockedExchangePointer((void *volatile *)&s->Server, obj);
    AutRelease(old);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sb_invoke(IRpcStubBuffer *This, RPCOLEMESSAGE *message, IRpcChannelBuffer *channel)
{
    TI_STUB *s = (TI_STUB *)This;
    if (!message || !channel)
        return E_INVALIDARG;
    IUnknown *server = (IUnknown *)InterlockedCompareExchangePointer((void *volatile *)&s->Server, nullptr, nullptr);
    if (!server)
        return CO_E_OBJNOTCONNECTED;
    RBUF in = {(const BYTE *)message->pvBuffer, (const BYTE *)message->pvBuffer + message->cbBuffer};
    WBUF out = {};
    HRESULT hr = RPC_E_INVALIDMETHOD;
    ULONG m = message->iMethod;
    if (IsEqualGUID(&s->Iid, &IID_ITypeInfo)) {
        if (m >= 3 && m <= 18)
            hr = stub_ti_invoke((ITypeInfo2 *)server, m, &in, &out, channel);
    } else if (IsEqualGUID(&s->Iid, &IID_ITypeInfo2)) {
        if (m >= 3 && m <= 36 && !(m >= 19 && m <= 21))
            hr = stub_ti_invoke((ITypeInfo2 *)server, m, &in, &out, channel);
    } else if (IsEqualGUID(&s->Iid, &IID_ITypeLib)) {
        if (m >= 3 && m <= 11)
            hr = stub_tl_invoke((ITypeLib2 *)server, m, &in, &out, channel);
    } else if (IsEqualGUID(&s->Iid, &IID_ITypeLib2)) {
        if (m >= 3 && m <= 16 && m != 12)
            hr = stub_tl_invoke((ITypeLib2 *)server, m, &in, &out, channel);
    } else if (IsEqualGUID(&s->Iid, &IID_ITypeComp)) {
        hr = stub_tc_invoke((ITypeComp *)server, m, &in, &out, channel);
    }
    if (SUCCEEDED(hr)) {
        message->cbBuffer = out.Size;
        hr = channel->lpVtbl->GetBuffer(channel, message, &s->Iid);
        if (SUCCEEDED(hr) && out.Size)
            memcpy(message->pvBuffer, out.Data, out.Size);
    }
    wb_free(&out);
    return hr;
}

static IRpcStubBuffer *STDMETHODCALLTYPE sb_is_iid_supported(IRpcStubBuffer *This, REFIID riid)
{
    TI_STUB *s = (TI_STUB *)This;
    if (!iid_matches(&s->Iid, riid))
        return nullptr;
    return s->Server ? This : nullptr;
}

static ULONG STDMETHODCALLTYPE sb_count_refs(IRpcStubBuffer *This)
{
    return ((TI_STUB *)This)->Server ? 1 : 0;
}

static HRESULT STDMETHODCALLTYPE sb_debug_qi(IRpcStubBuffer *This, void **object)
{
    if (!object)
        return E_POINTER;
    *object = ((TI_STUB *)This)->Server;
    return S_OK;
}

static void STDMETHODCALLTYPE sb_debug_release(IRpcStubBuffer *This, void *object) {}

static const IRpcStubBufferVtbl g_sb_vtbl = {sb_query,           sb_addref,   sb_release,       sb_connect,
                                             sb_disconnect,      sb_invoke,   sb_is_iid_supported, sb_count_refs,
                                             sb_debug_qi,        sb_debug_release};

/* ------------------------------------------------------------------ IPSFactoryBuffer */

static HRESULT STDMETHODCALLTYPE tif_query(IPSFactoryBuffer *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (!IsEqualGUID(riid, &IID_IUnknown) && !IsEqualGUID(riid, &IID_IPSFactoryBuffer))
        return E_NOINTERFACE;
    *object = This;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE tif_addref(IPSFactoryBuffer *This) { return 2; }
static ULONG STDMETHODCALLTYPE tif_release(IPSFactoryBuffer *This) { return 1; }

static HRESULT STDMETHODCALLTYPE tif_create_proxy(IPSFactoryBuffer *This, IUnknown *outer, REFIID riid,
                                                  IRpcProxyBuffer **proxy, void **object)
{
    if (!proxy || !object)
        return E_POINTER;
    *proxy = nullptr;
    *object = nullptr;
    const void *vtbl = nullptr;
    if (is_ti_iid(riid))
        vtbl = &g_ti_proxy_vtbl;
    else if (is_tl_iid(riid))
        vtbl = &g_tl_proxy_vtbl;
    else if (IsEqualGUID(riid, &IID_ITypeComp))
        vtbl = &g_tc_proxy_vtbl;
    else
        return E_NOINTERFACE;
    TI_PROXY *p = AutAllocZero(sizeof(*p));
    if (!p)
        return E_OUTOFMEMORY;
    p->lpVtbl = &g_pb_vtbl;
    p->IfaceVtbl = vtbl;
    p->Refs = 1;
    p->Outer = outer ? outer : (IUnknown *)&p->lpVtbl;
    p->Iid = *riid;
    *proxy = (IRpcProxyBuffer *)&p->lpVtbl;
    *object = (void *)&p->IfaceVtbl;
    ((IUnknown *)*object)->lpVtbl->AddRef(*object);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE tif_create_stub(IPSFactoryBuffer *This, REFIID riid, IUnknown *server,
                                                 IRpcStubBuffer **stub)
{
    if (!stub)
        return E_POINTER;
    *stub = nullptr;
    if (!is_ti_iid(riid) && !is_tl_iid(riid) && !IsEqualGUID(riid, &IID_ITypeComp))
        return E_NOINTERFACE;
    TI_STUB *s = AutAllocZero(sizeof(*s));
    if (!s)
        return E_OUTOFMEMORY;
    s->lpVtbl = &g_sb_vtbl;
    s->Refs = 1;
    s->Iid = *riid;
    if (server) {
        HRESULT hr = sb_connect((IRpcStubBuffer *)s, server);
        if (FAILED(hr)) {
            sb_release((IRpcStubBuffer *)s);
            return hr;
        }
    }
    *stub = (IRpcStubBuffer *)s;
    return S_OK;
}

static const IPSFactoryBufferVtbl g_tif_vtbl = {tif_query, tif_addref, tif_release, tif_create_proxy, tif_create_stub};
static IPSFactoryBuffer g_tif = {&g_tif_vtbl};

HRESULT AutTypeInfoFactory(REFIID iid, void **object)
{
    return tif_query(&g_tif, iid, object);
}
