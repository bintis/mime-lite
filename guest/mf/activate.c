/* capture device activation objects: the attributes naming a device, and the media source ActivateObject makes. */
#include "camera.h"

typedef struct Activate {
    IMFActivate iface;
    LONG refs;
    IMFAttributes *attributes;
    CRITICAL_SECTION lock;
    IMFMediaSource *source;
    BOOL renderer;
} Activate;

#define A(i) (((MfAttrForward *)(i))->attributes)

static HRESULT STDMETHODCALLTYPE a_query_interface(IMFActivate *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMFAttributes) || IsEqualIID(riid, &IID_IMFActivate)) {
        *out = iface;
        iface->lpVtbl->AddRef(iface);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE a_add_ref(IMFActivate *iface)
{
    return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, Activate, iface)->refs);
}

static ULONG STDMETHODCALLTYPE a_release(IMFActivate *iface)
{
    Activate *a = CONTAINING_RECORD(iface, Activate, iface);
    LONG refs = InterlockedDecrement(&a->refs);
    if (!refs) {
        if (a->source)
            a->source->lpVtbl->Release(a->source);
        a->attributes->lpVtbl->Release(a->attributes);
        DeleteCriticalSection(&a->lock);
        CamFree(a);
    }
    return (ULONG)refs;
}

/* the IMFAttributes methods forward to the kept store. */
HRESULT STDMETHODCALLTYPE MfWrapGetItem(void *i, REFGUID k, PROPVARIANT *v)
{
    return A(i)->lpVtbl->GetItem(A(i), k, v);
}
HRESULT STDMETHODCALLTYPE MfWrapGetItemType(void *i, REFGUID k, MF_ATTRIBUTE_TYPE *t)
{
    return A(i)->lpVtbl->GetItemType(A(i), k, t);
}
HRESULT STDMETHODCALLTYPE MfWrapCompareItem(void *i, REFGUID k, const PROPVARIANT *v, BOOL *r)
{
    return A(i)->lpVtbl->CompareItem(A(i), k, v, r);
}
HRESULT STDMETHODCALLTYPE MfWrapCompare(void *i, IMFAttributes *o, MF_ATTRIBUTES_MATCH_TYPE t, BOOL *r)
{
    return A(i)->lpVtbl->Compare(A(i), o, t, r);
}
HRESULT STDMETHODCALLTYPE MfWrapGetUint32(void *i, REFGUID k, UINT32 *v)
{
    return A(i)->lpVtbl->GetUINT32(A(i), k, v);
}
HRESULT STDMETHODCALLTYPE MfWrapGetUint64(void *i, REFGUID k, UINT64 *v)
{
    return A(i)->lpVtbl->GetUINT64(A(i), k, v);
}
HRESULT STDMETHODCALLTYPE MfWrapGetDouble(void *i, REFGUID k, double *v)
{
    return A(i)->lpVtbl->GetDouble(A(i), k, v);
}
HRESULT STDMETHODCALLTYPE MfWrapGetGuid(void *i, REFGUID k, GUID *v)
{
    return A(i)->lpVtbl->GetGUID(A(i), k, v);
}
HRESULT STDMETHODCALLTYPE MfWrapGetStringLength(void *i, REFGUID k, UINT32 *l)
{
    return A(i)->lpVtbl->GetStringLength(A(i), k, l);
}
HRESULT STDMETHODCALLTYPE MfWrapGetString(void *i, REFGUID k, LPWSTR v, UINT32 size, UINT32 *l)
{
    return A(i)->lpVtbl->GetString(A(i), k, v, size, l);
}
HRESULT STDMETHODCALLTYPE MfWrapGetAllocatedString(void *i, REFGUID k, LPWSTR *v, UINT32 *l)
{
    return A(i)->lpVtbl->GetAllocatedString(A(i), k, v, l);
}
HRESULT STDMETHODCALLTYPE MfWrapGetBlobSize(void *i, REFGUID k, UINT32 *s)
{
    return A(i)->lpVtbl->GetBlobSize(A(i), k, s);
}
HRESULT STDMETHODCALLTYPE MfWrapGetBlob(void *i, REFGUID k, UINT8 *b, UINT32 size, UINT32 *w)
{
    return A(i)->lpVtbl->GetBlob(A(i), k, b, size, w);
}
HRESULT STDMETHODCALLTYPE MfWrapGetAllocatedBlob(void *i, REFGUID k, UINT8 **b, UINT32 *s)
{
    return A(i)->lpVtbl->GetAllocatedBlob(A(i), k, b, s);
}
HRESULT STDMETHODCALLTYPE MfWrapGetUnknown(void *i, REFGUID k, REFIID riid, void **o)
{
    return A(i)->lpVtbl->GetUnknown(A(i), k, riid, o);
}
HRESULT STDMETHODCALLTYPE MfWrapSetItem(void *i, REFGUID k, const PROPVARIANT *v)
{
    return A(i)->lpVtbl->SetItem(A(i), k, v);
}
HRESULT STDMETHODCALLTYPE MfWrapDeleteItem(void *i, REFGUID k)
{
    return A(i)->lpVtbl->DeleteItem(A(i), k);
}
HRESULT STDMETHODCALLTYPE MfWrapDeleteAllItems(void *i)
{
    return A(i)->lpVtbl->DeleteAllItems(A(i));
}
HRESULT STDMETHODCALLTYPE MfWrapSetUint32(void *i, REFGUID k, UINT32 v)
{
    return A(i)->lpVtbl->SetUINT32(A(i), k, v);
}
HRESULT STDMETHODCALLTYPE MfWrapSetUint64(void *i, REFGUID k, UINT64 v)
{
    return A(i)->lpVtbl->SetUINT64(A(i), k, v);
}
HRESULT STDMETHODCALLTYPE MfWrapSetDouble(void *i, REFGUID k, double v)
{
    return A(i)->lpVtbl->SetDouble(A(i), k, v);
}
HRESULT STDMETHODCALLTYPE MfWrapSetGuid(void *i, REFGUID k, REFGUID v)
{
    return A(i)->lpVtbl->SetGUID(A(i), k, v);
}
HRESULT STDMETHODCALLTYPE MfWrapSetString(void *i, REFGUID k, LPCWSTR v)
{
    return A(i)->lpVtbl->SetString(A(i), k, v);
}
HRESULT STDMETHODCALLTYPE MfWrapSetBlob(void *i, REFGUID k, const UINT8 *b, UINT32 s)
{
    return A(i)->lpVtbl->SetBlob(A(i), k, b, s);
}
HRESULT STDMETHODCALLTYPE MfWrapSetUnknown(void *i, REFGUID k, IUnknown *o)
{
    return A(i)->lpVtbl->SetUnknown(A(i), k, o);
}
HRESULT STDMETHODCALLTYPE MfWrapLockStore(void *i)
{
    return A(i)->lpVtbl->LockStore(A(i));
}
HRESULT STDMETHODCALLTYPE MfWrapUnlockStore(void *i)
{
    return A(i)->lpVtbl->UnlockStore(A(i));
}
HRESULT STDMETHODCALLTYPE MfWrapGetCount(void *i, UINT32 *c)
{
    return A(i)->lpVtbl->GetCount(A(i), c);
}
HRESULT STDMETHODCALLTYPE MfWrapGetItemByIndex(void *i, UINT32 index, GUID *k, PROPVARIANT *v)
{
    return A(i)->lpVtbl->GetItemByIndex(A(i), index, k, v);
}
HRESULT STDMETHODCALLTYPE MfWrapCopyAllItems(void *i, IMFAttributes *dest)
{
    return A(i)->lpVtbl->CopyAllItems(A(i), dest);
}

/* the source is made once: activating the same object again gives the same camera. */
static HRESULT STDMETHODCALLTYPE a_activate_object(IMFActivate *iface, REFIID riid, void **out)
{
    Activate *a = CONTAINING_RECORD(iface, Activate, iface);
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (a->renderer)
        return E_NOTIMPL;
    EnterCriticalSection(&a->lock);
    HRESULT hr = S_OK;
    if (!a->source)
        hr = CamCreateSource(a->attributes, &a->source);
    if (SUCCEEDED(hr))
        hr = a->source->lpVtbl->QueryInterface(a->source, riid, out);
    LeaveCriticalSection(&a->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE a_shutdown_object(IMFActivate *iface)
{
    Activate *a = CONTAINING_RECORD(iface, Activate, iface);
    EnterCriticalSection(&a->lock);
    IMFMediaSource *source = a->source;
    a->source = nullptr;
    LeaveCriticalSection(&a->lock);
    if (!source)
        return S_OK;
    HRESULT hr = source->lpVtbl->Shutdown(source);
    source->lpVtbl->Release(source);
    return hr;
}

static HRESULT STDMETHODCALLTYPE a_detach_object(IMFActivate *iface)
{
    Activate *a = CONTAINING_RECORD(iface, Activate, iface);
    EnterCriticalSection(&a->lock);
    IMFMediaSource *source = a->source;
    a->source = nullptr;
    LeaveCriticalSection(&a->lock);
    if (source)
        source->lpVtbl->Release(source);
    return S_OK;
}

static const IMFActivateVtbl ACTIVATE_VTBL = {
    a_query_interface, a_add_ref, a_release,
    MF_WRAP_ATTRIBUTES_METHODS,
    a_activate_object, a_shutdown_object, a_detach_object,
};

static HRESULT create_activate(IMFAttributes *attributes, BOOL renderer, IMFActivate **out)
{
    Activate *a = CamAlloc(sizeof(*a));
    if (!a)
        return E_OUTOFMEMORY;
    a->iface.lpVtbl = &ACTIVATE_VTBL;
    a->refs = 1;
    a->attributes = attributes;
    attributes->lpVtbl->AddRef(attributes);
    InitializeCriticalSection(&a->lock);
    a->source = nullptr;
    a->renderer = renderer;
    *out = &a->iface;
    return S_OK;
}

/* takes over the caller's reference to the attribute store. */
HRESULT CamCreateActivate(IMFAttributes *attributes, IMFActivate **out)
{
    return create_activate(attributes, FALSE, out);
}

HRESULT CamCreateRendererActivate(IMFAttributes *attributes, IMFActivate **out)
{
    return create_activate(attributes, TRUE, out);
}
