/*
 * WMI Scripting COM automation (WbemScripting.SWbemLocator, SWbemServices, SWbemObjectSet, SWbemObject, SWbemSecurity)
 * wrapping IWbemLocator / IWbemServices / IWbemClassObject for VBScript / JScript / WSH clients such as OSPP.VBS.
 */
#include "wbemcore.h"

MIME_DEFINE_GUID(CLSID_SWbemLocator, 0x76A64158, 0xCB41, 0x11D1, 0x8B, 0x02, 0x00, 0x60, 0x08, 0x06, 0xD9, 0xB6);

/* ------------------------------------------------------------------ variant helpers */

static const VARIANT *arg_at(const DISPPARAMS *dp, UINT idx)
{
    if (!dp || idx >= dp->cArgs)
        return nullptr;
    const VARIANT *v = &dp->rgvarg[dp->cArgs - 1 - idx];
    if ((v->vt & VT_BYREF) && (v->vt & ~VT_BYREF) == VT_VARIANT && v->pvarVal)
        return v->pvarVal;
    return v;
}

static BSTR arg_bstr(const DISPPARAMS *dp, UINT idx, BOOL *owned)
{
    *owned = FALSE;
    const VARIANT *v = arg_at(dp, idx);
    if (!v || v->vt == VT_EMPTY || v->vt == VT_NULL || v->vt == VT_ERROR)
        return nullptr;
    if (v->vt == VT_BSTR)
        return v->bstrVal;
    if (v->vt == (VT_BYREF | VT_BSTR) && v->pbstrVal)
        return *v->pbstrVal;
    VARIANT tmp;
    VariantInit(&tmp);
    if (SUCCEEDED(VariantChangeType(&tmp, (VARIANT *)v, 0, VT_BSTR))) {
        *owned = TRUE;
        return tmp.bstrVal;
    }
    return nullptr;
}

static LONG arg_i4(const DISPPARAMS *dp, UINT idx, LONG defval)
{
    const VARIANT *v = arg_at(dp, idx);
    if (!v || v->vt == VT_EMPTY || v->vt == VT_NULL || v->vt == VT_ERROR)
        return defval;
    VARIANT tmp;
    VariantInit(&tmp);
    if (SUCCEEDED(VariantChangeType(&tmp, (VARIANT *)v, 0, VT_I4)))
        return tmp.lVal;
    return defval;
}

static void coerce_for_script(VARIANT *v)
{
    if (!v)
        return;
    switch (v->vt) {
    case VT_UI1: {
        LONG n = v->bVal;
        v->vt = VT_I4;
        v->lVal = n;
        break;
    }
    case VT_UI2: {
        LONG n = v->uiVal;
        v->vt = VT_I4;
        v->lVal = n;
        break;
    }
    case VT_UI4: {
        LONG n = (LONG)v->ulVal;
        v->vt = VT_I4;
        v->lVal = n;
        break;
    }
    case VT_I8: {
        LONGLONG n = v->llVal;
        if (n >= -2147483648LL && n <= 2147483647LL) {
            v->vt = VT_I4;
            v->lVal = (LONG)n;
        } else {
            v->vt = VT_R8;
            v->dblVal = (double)n;
        }
        break;
    }
    case VT_UI8: {
        ULONGLONG n = v->ullVal;
        if (n <= 2147483647ULL) {
            v->vt = VT_I4;
            v->lVal = (LONG)n;
        } else {
            v->vt = VT_R8;
            v->dblVal = (double)n;
        }
        break;
    }
    default:
        break;
    }
}

static HRESULT set_excep(EXCEPINFO *excep, HRESULT hr)
{
    if (excep) {
        memset(excep, 0, sizeof(*excep));
        excep->scode = hr;
        excep->bstrSource = SysAllocString(L"SWbemObjectEx");
        return DISP_E_EXCEPTION;
    }
    return hr;
}

/* ------------------------------------------------------------------ SWbemSecurity */

typedef struct SWbemSecurity {
    const IDispatchVtbl *lpVtbl;
    LONG refs;
    LONG impersonation;
    LONG authentication;
} SWbemSecurity;

static HRESULT STDMETHODCALLTYPE sec_QueryInterface(IDispatch *This, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDispatch)) {
        *out = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE sec_AddRef(IDispatch *This)
{
    return (ULONG)InterlockedIncrement(&((SWbemSecurity *)This)->refs);
}

static ULONG STDMETHODCALLTYPE sec_Release(IDispatch *This)
{
    SWbemSecurity *s = (SWbemSecurity *)This;
    LONG n = InterlockedDecrement(&s->refs);
    if (!n) {
        wb_free(s);
        InterlockedDecrement(&g_wbem_locks);
    }
    return (ULONG)n;
}

static HRESULT STDMETHODCALLTYPE disp_GetTypeInfoCount(IDispatch *This, UINT *count)
{
    if (!count)
        return E_POINTER;
    *count = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE disp_GetTypeInfo(IDispatch *This, UINT index, LCID lcid, ITypeInfo **out)
{
    if (out)
        *out = nullptr;
    return DISP_E_BADINDEX;
}

static HRESULT STDMETHODCALLTYPE sec_GetIDsOfNames(IDispatch *This, REFIID riid, LPOLESTR *names, UINT count, LCID lcid,
                                                   DISPID *ids)
{
    if (!names || !ids || !count)
        return E_INVALIDARG;
    for (UINT i = 0; i < count; i++)
        ids[i] = DISPID_UNKNOWN;
    if (wb_eq(names[0], L"ImpersonationLevel")) {
        ids[0] = 1;
        return S_OK;
    }
    if (wb_eq(names[0], L"AuthenticationLevel")) {
        ids[0] = 2;
        return S_OK;
    }
    return DISP_E_UNKNOWNNAME;
}

static HRESULT STDMETHODCALLTYPE sec_Invoke(IDispatch *This, DISPID id, REFIID riid, LCID lcid, WORD flags,
                                            DISPPARAMS *dp, VARIANT *res, EXCEPINFO *excep, UINT *argerr)
{
    SWbemSecurity *s = (SWbemSecurity *)This;
    if (id == 1) {
        if (flags & (DISPATCH_PROPERTYPUT | DISPATCH_PROPERTYPUTREF)) {
            s->impersonation = arg_i4(dp, 0, s->impersonation);
            return S_OK;
        }
        if (res) {
            res->vt = VT_I4;
            res->lVal = s->impersonation;
        }
        return S_OK;
    }
    if (id == 2) {
        if (flags & (DISPATCH_PROPERTYPUT | DISPATCH_PROPERTYPUTREF)) {
            s->authentication = arg_i4(dp, 0, s->authentication);
            return S_OK;
        }
        if (res) {
            res->vt = VT_I4;
            res->lVal = s->authentication;
        }
        return S_OK;
    }
    return DISP_E_MEMBERNOTFOUND;
}

static const IDispatchVtbl SEC_VTBL = {sec_QueryInterface, sec_AddRef, sec_Release, disp_GetTypeInfoCount,
                                       disp_GetTypeInfo,   sec_GetIDsOfNames, sec_Invoke};

static IDispatch *swbem_security_new(void)
{
    SWbemSecurity *s = wb_alloc(sizeof(SWbemSecurity));
    if (!s)
        return nullptr;
    s->lpVtbl = &SEC_VTBL;
    s->refs = 1;
    s->impersonation = 3;
    s->authentication = 4;
    InterlockedIncrement(&g_wbem_locks);
    return (IDispatch *)s;
}

/* ------------------------------------------------------------------ SWbemObject */

typedef struct SWbemObject {
    const IDispatchVtbl *lpVtbl;
    LONG refs;
    IWbemServices *svc;
    IWbemClassObject *obj;
    WCHAR **names;
    UINT name_count, name_cap;
} SWbemObject;

static IDispatch *swbem_object_new(IWbemServices *svc, IWbemClassObject *obj);

static HRESULT STDMETHODCALLTYPE obj_QueryInterface(IDispatch *This, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDispatch)) {
        *out = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE obj_AddRef(IDispatch *This)
{
    return (ULONG)InterlockedIncrement(&((SWbemObject *)This)->refs);
}

static ULONG STDMETHODCALLTYPE obj_Release(IDispatch *This)
{
    SWbemObject *o = (SWbemObject *)This;
    LONG n = InterlockedDecrement(&o->refs);
    if (!n) {
        if (o->svc)
            o->svc->lpVtbl->Release(o->svc);
        if (o->obj)
            o->obj->lpVtbl->Release(o->obj);
        for (UINT i = 0; i < o->name_count; i++)
            wb_free(o->names[i]);
        wb_free(o->names);
        wb_free(o);
        InterlockedDecrement(&g_wbem_locks);
    }
    return (ULONG)n;
}

static DISPID obj_intern_name(SWbemObject *o, const WCHAR *name)
{
    for (UINT i = 0; i < o->name_count; i++) {
        if (wb_eq(o->names[i], name))
            return (DISPID)(1000 + i);
    }
    WB_GROW(o->names, o->name_count, o->name_cap);
    o->names[o->name_count] = wb_wcsdup(name);
    return (DISPID)(1000 + o->name_count++);
}

static HRESULT STDMETHODCALLTYPE obj_GetIDsOfNames(IDispatch *This, REFIID riid, LPOLESTR *names, UINT count, LCID lcid,
                                                   DISPID *ids)
{
    SWbemObject *o = (SWbemObject *)This;
    if (!names || !ids || !count)
        return E_INVALIDARG;
    for (UINT i = 0; i < count; i++)
        ids[i] = DISPID_UNKNOWN;
    ids[0] = obj_intern_name(o, names[0]);
    return S_OK;
}

static HRESULT obj_exec_method(SWbemObject *o, const WCHAR *method, DISPPARAMS *dp, VARIANT *res, EXCEPINFO *excep)
{
    if (!o->svc || !o->obj)
        return set_excep(excep, WBEM_E_FAILED);
    VARIANT vrel, vcls;
    VariantInit(&vrel);
    VariantInit(&vcls);
    o->obj->lpVtbl->Get(o->obj, L"__RELPATH", 0, &vrel, nullptr, nullptr);
    o->obj->lpVtbl->Get(o->obj, L"__CLASS", 0, &vcls, nullptr, nullptr);
    BSTR target = (vrel.vt == VT_BSTR && vrel.bstrVal && *vrel.bstrVal) ? vrel.bstrVal
                                                                        : (vcls.vt == VT_BSTR ? vcls.bstrVal : nullptr);
    BSTR clsname = (vcls.vt == VT_BSTR) ? vcls.bstrVal : nullptr;
    if (!target || !clsname) {
        VariantClear(&vrel);
        VariantClear(&vcls);
        return set_excep(excep, WBEM_E_INVALID_OBJECT_PATH);
    }

    IWbemClassObject *cls = nullptr;
    IWbemClassObject *in_sig = nullptr;
    IWbemClassObject *in_inst = nullptr;
    HRESULT hr = o->svc->lpVtbl->GetObject(o->svc, clsname, 0, nullptr, &cls, nullptr);
    if (SUCCEEDED(hr) && cls) {
        hr = cls->lpVtbl->GetMethod(cls, method, 0, &in_sig, nullptr);
        cls->lpVtbl->Release(cls);
    }
    if (FAILED(hr)) {
        VariantClear(&vrel);
        VariantClear(&vcls);
        return set_excep(excep, hr);
    }

    if (in_sig && dp && dp->cArgs > 0) {
        hr = in_sig->lpVtbl->SpawnInstance(in_sig, 0, &in_inst);
        if (SUCCEEDED(hr) && in_inst) {
            /* Match positional args to parameter properties by their ID qualifier (0, 1, 2, ...), or enumeration order. */
            SAFEARRAY *sa = nullptr;
            if (SUCCEEDED(in_sig->lpVtbl->GetNames(in_sig, nullptr, WBEM_FLAG_NONSYSTEM_ONLY, nullptr, &sa)) && sa) {
                LONG lbound = 0, ubound = -1;
                SafeArrayGetLBound(sa, 1, &lbound);
                SafeArrayGetUBound(sa, 1, &ubound);
                LONG nprops = ubound - lbound + 1;
                for (UINT a = 0; a < dp->cArgs; a++) {
                    const VARIANT *av = arg_at(dp, a);
                    if (!av || av->vt == VT_ERROR)
                        continue;
                    BSTR matched = nullptr;
                    BSTR fallback = nullptr;
                    LONG seen = 0;
                    for (LONG k = lbound; k <= ubound; k++) {
                        BSTR pname = nullptr;
                        if (FAILED(SafeArrayGetElement(sa, &k, &pname)) || !pname)
                            continue;
                        if (seen == (LONG)a)
                            fallback = SysAllocString(pname);
                        seen++;
                        IWbemQualifierSet *qs = nullptr;
                        if (SUCCEEDED(in_sig->lpVtbl->GetPropertyQualifierSet(in_sig, pname, &qs)) && qs) {
                            VARIANT vid;
                            VariantInit(&vid);
                            if (SUCCEEDED(qs->lpVtbl->Get(qs, L"ID", 0, &vid, nullptr))) {
                                VARIANT vi4;
                                VariantInit(&vi4);
                                if (SUCCEEDED(VariantChangeType(&vi4, &vid, 0, VT_I4)) && vi4.lVal == (LONG)a)
                                    matched = SysAllocString(pname);
                                VariantClear(&vi4);
                            }
                            VariantClear(&vid);
                            qs->lpVtbl->Release(qs);
                        }
                        SysFreeString(pname);
                        if (matched)
                            break;
                    }
                    BSTR use = matched ? matched : fallback;
                    if (use) {
                        VARIANT copy;
                        VariantInit(&copy);
                        VariantCopy(&copy, (VARIANT *)av);
                        in_inst->lpVtbl->Put(in_inst, use, 0, &copy, 0);
                        VariantClear(&copy);
                    }
                    if (matched)
                        SysFreeString(matched);
                    if (fallback)
                        SysFreeString(fallback);
                    (void)nprops;
                }
                SafeArrayDestroy(sa);
            }
        }
    }
    if (in_sig)
        in_sig->lpVtbl->Release(in_sig);

    BSTR bmethod = SysAllocString(method);
    IWbemClassObject *out_inst = nullptr;
    hr = o->svc->lpVtbl->ExecMethod(o->svc, target, bmethod, 0, nullptr, in_inst, &out_inst, nullptr);
    SysFreeString(bmethod);
    if (in_inst)
        in_inst->lpVtbl->Release(in_inst);
    VariantClear(&vrel);
    VariantClear(&vcls);

    if (FAILED(hr)) {
        if (out_inst)
            out_inst->lpVtbl->Release(out_inst);
        return set_excep(excep, hr);
    }
    if (out_inst) {
        if (res) {
            VARIANT vret;
            VariantInit(&vret);
            if (SUCCEEDED(out_inst->lpVtbl->Get(out_inst, L"ReturnValue", 0, &vret, nullptr, nullptr))) {
                coerce_for_script(&vret);
                *res = vret;
            }
        }
        out_inst->lpVtbl->Release(out_inst);
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE obj_Invoke(IDispatch *This, DISPID id, REFIID riid, LCID lcid, WORD flags,
                                            DISPPARAMS *dp, VARIANT *res, EXCEPINFO *excep, UINT *argerr)
{
    SWbemObject *o = (SWbemObject *)This;
    if (id < 1000 || (UINT)(id - 1000) >= o->name_count)
        return DISP_E_MEMBERNOTFOUND;
    const WCHAR *name = o->names[id - 1000];

    if (flags & (DISPATCH_PROPERTYPUT | DISPATCH_PROPERTYPUTREF)) {
        const VARIANT *v = arg_at(dp, 0);
        if (!v)
            return DISP_E_BADPARAMCOUNT;
        VARIANT copy;
        VariantInit(&copy);
        VariantCopy(&copy, (VARIANT *)v);
        HRESULT hr = o->obj->lpVtbl->Put(o->obj, name, 0, &copy, 0);
        VariantClear(&copy);
        return SUCCEEDED(hr) ? S_OK : set_excep(excep, hr);
    }

    if ((flags & DISPATCH_PROPERTYGET) && (!dp || dp->cArgs == 0)) {
        VARIANT v;
        VariantInit(&v);
        HRESULT hr = o->obj->lpVtbl->Get(o->obj, name, 0, &v, nullptr, nullptr);
        if (SUCCEEDED(hr)) {
            coerce_for_script(&v);
            if (res)
                *res = v;
            else
                VariantClear(&v);
            return S_OK;
        }
        if (!(flags & DISPATCH_METHOD))
            return DISP_E_MEMBERNOTFOUND;
    }

    if (flags & DISPATCH_METHOD)
        return obj_exec_method(o, name, dp, res, excep);

    return DISP_E_MEMBERNOTFOUND;
}

static const IDispatchVtbl OBJ_VTBL = {obj_QueryInterface, obj_AddRef, obj_Release, disp_GetTypeInfoCount,
                                       disp_GetTypeInfo,   obj_GetIDsOfNames, obj_Invoke};

static IDispatch *swbem_object_new(IWbemServices *svc, IWbemClassObject *obj)
{
    SWbemObject *o = wb_alloc(sizeof(SWbemObject));
    if (!o)
        return nullptr;
    o->lpVtbl = &OBJ_VTBL;
    o->refs = 1;
    o->svc = svc;
    if (svc)
        svc->lpVtbl->AddRef(svc);
    o->obj = obj;
    if (obj)
        obj->lpVtbl->AddRef(obj);
    InterlockedIncrement(&g_wbem_locks);
    return (IDispatch *)o;
}

/* ------------------------------------------------------------------ SWbemObjectSet + IEnumVARIANT */

typedef struct SWbemObjectSet {
    const IDispatchVtbl *lpVtbl;
    LONG refs;
    IWbemServices *svc;
    IWbemClassObject **items;
    UINT count;
} SWbemObjectSet;

typedef struct SWbemEnum {
    const IEnumVARIANTVtbl *lpVtbl;
    LONG refs;
    SWbemObjectSet *set;
    UINT index;
} SWbemEnum;

static HRESULT STDMETHODCALLTYPE ev_QueryInterface(IEnumVARIANT *This, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IEnumVARIANT)) {
        *out = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE ev_AddRef(IEnumVARIANT *This)
{
    return (ULONG)InterlockedIncrement(&((SWbemEnum *)This)->refs);
}

static ULONG STDMETHODCALLTYPE ev_Release(IEnumVARIANT *This)
{
    SWbemEnum *e = (SWbemEnum *)This;
    LONG n = InterlockedDecrement(&e->refs);
    if (!n) {
        ((IDispatch *)e->set)->lpVtbl->Release((IDispatch *)e->set);
        wb_free(e);
        InterlockedDecrement(&g_wbem_locks);
    }
    return (ULONG)n;
}

static HRESULT STDMETHODCALLTYPE ev_Next(IEnumVARIANT *This, ULONG celt, VARIANT *rgvar, ULONG *fetched)
{
    SWbemEnum *e = (SWbemEnum *)This;
    if (!rgvar)
        return E_POINTER;
    ULONG n = 0;
    while (n < celt && e->index < e->set->count) {
        VariantInit(&rgvar[n]);
        IDispatch *d = swbem_object_new(e->set->svc, e->set->items[e->index]);
        if (!d)
            return E_OUTOFMEMORY;
        rgvar[n].vt = VT_DISPATCH;
        rgvar[n].pdispVal = d;
        e->index++;
        n++;
    }
    if (fetched)
        *fetched = n;
    return n == celt ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE ev_Skip(IEnumVARIANT *This, ULONG celt)
{
    SWbemEnum *e = (SWbemEnum *)This;
    if (e->index + celt > e->set->count) {
        e->index = e->set->count;
        return S_FALSE;
    }
    e->index += celt;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ev_Reset(IEnumVARIANT *This)
{
    ((SWbemEnum *)This)->index = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ev_Clone(IEnumVARIANT *This, IEnumVARIANT **out);

static const IEnumVARIANTVtbl EV_VTBL = {ev_QueryInterface, ev_AddRef, ev_Release, ev_Next,
                                         ev_Skip,            ev_Reset,  ev_Clone};

static HRESULT STDMETHODCALLTYPE ev_Clone(IEnumVARIANT *This, IEnumVARIANT **out)
{
    if (!out)
        return E_POINTER;
    SWbemEnum *src = (SWbemEnum *)This;
    SWbemEnum *e = wb_alloc(sizeof(SWbemEnum));
    if (!e)
        return E_OUTOFMEMORY;
    e->lpVtbl = &EV_VTBL;
    e->refs = 1;
    e->set = src->set;
    ((IDispatch *)e->set)->lpVtbl->AddRef((IDispatch *)e->set);
    e->index = src->index;
    InterlockedIncrement(&g_wbem_locks);
    *out = (IEnumVARIANT *)e;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE set_QueryInterface(IDispatch *This, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDispatch)) {
        *out = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE set_AddRef(IDispatch *This)
{
    return (ULONG)InterlockedIncrement(&((SWbemObjectSet *)This)->refs);
}

static ULONG STDMETHODCALLTYPE set_Release(IDispatch *This)
{
    SWbemObjectSet *s = (SWbemObjectSet *)This;
    LONG n = InterlockedDecrement(&s->refs);
    if (!n) {
        for (UINT i = 0; i < s->count; i++)
            s->items[i]->lpVtbl->Release(s->items[i]);
        wb_free(s->items);
        if (s->svc)
            s->svc->lpVtbl->Release(s->svc);
        wb_free(s);
        InterlockedDecrement(&g_wbem_locks);
    }
    return (ULONG)n;
}

static HRESULT STDMETHODCALLTYPE set_GetIDsOfNames(IDispatch *This, REFIID riid, LPOLESTR *names, UINT count, LCID lcid,
                                                   DISPID *ids)
{
    if (!names || !ids || !count)
        return E_INVALIDARG;
    for (UINT i = 0; i < count; i++)
        ids[i] = DISPID_UNKNOWN;
    if (wb_eq(names[0], L"Count")) {
        ids[0] = 1;
        return S_OK;
    }
    if (wb_eq(names[0], L"Item")) {
        ids[0] = 2;
        return S_OK;
    }
    if (wb_eq(names[0], L"ItemIndex")) {
        ids[0] = 3;
        return S_OK;
    }
    if (wb_eq(names[0], L"_NewEnum")) {
        ids[0] = DISPID_NEWENUM;
        return S_OK;
    }
    return DISP_E_UNKNOWNNAME;
}

static HRESULT STDMETHODCALLTYPE set_Invoke(IDispatch *This, DISPID id, REFIID riid, LCID lcid, WORD flags,
                                            DISPPARAMS *dp, VARIANT *res, EXCEPINFO *excep, UINT *argerr)
{
    SWbemObjectSet *s = (SWbemObjectSet *)This;
    if (id == DISPID_NEWENUM) {
        if (!res)
            return S_OK;
        SWbemEnum *e = wb_alloc(sizeof(SWbemEnum));
        if (!e)
            return E_OUTOFMEMORY;
        e->lpVtbl = &EV_VTBL;
        e->refs = 1;
        e->set = s;
        This->lpVtbl->AddRef(This);
        e->index = 0;
        InterlockedIncrement(&g_wbem_locks);
        res->vt = VT_UNKNOWN;
        res->punkVal = (IUnknown *)e;
        return S_OK;
    }
    if (id == 1) {
        if (res) {
            res->vt = VT_I4;
            res->lVal = (LONG)s->count;
        }
        return S_OK;
    }
    if (id == 3) {
        LONG idx = arg_i4(dp, 0, -1);
        if (idx < 0 || (UINT)idx >= s->count)
            return DISP_E_BADINDEX;
        if (res) {
            IDispatch *d = swbem_object_new(s->svc, s->items[idx]);
            if (!d)
                return E_OUTOFMEMORY;
            res->vt = VT_DISPATCH;
            res->pdispVal = d;
        }
        return S_OK;
    }
    if (id == 2 || id == DISPID_VALUE) {
        BOOL owned = FALSE;
        BSTR path = arg_bstr(dp, 0, &owned);
        IWbemClassObject *found = nullptr;
        for (UINT i = 0; path && i < s->count; i++) {
            VARIANT vrel;
            VariantInit(&vrel);
            if (SUCCEEDED(s->items[i]->lpVtbl->Get(s->items[i], L"__RELPATH", 0, &vrel, nullptr, nullptr)) &&
                vrel.vt == VT_BSTR && vrel.bstrVal && wb_eq(vrel.bstrVal, path)) {
                found = s->items[i];
                VariantClear(&vrel);
                break;
            }
            VariantClear(&vrel);
        }
        if (owned)
            SysFreeString(path);
        if (!found)
            return set_excep(excep, WBEM_E_NOT_FOUND);
        if (res) {
            IDispatch *d = swbem_object_new(s->svc, found);
            if (!d)
                return E_OUTOFMEMORY;
            res->vt = VT_DISPATCH;
            res->pdispVal = d;
        }
        return S_OK;
    }
    return DISP_E_MEMBERNOTFOUND;
}

static const IDispatchVtbl SET_VTBL = {set_QueryInterface, set_AddRef, set_Release, disp_GetTypeInfoCount,
                                       disp_GetTypeInfo,   set_GetIDsOfNames, set_Invoke};

static IDispatch *swbem_set_from_enum(IWbemServices *svc, IEnumWbemClassObject *en)
{
    SWbemObjectSet *s = wb_alloc(sizeof(SWbemObjectSet));
    if (!s)
        return nullptr;
    s->lpVtbl = &SET_VTBL;
    s->refs = 1;
    s->svc = svc;
    if (svc)
        svc->lpVtbl->AddRef(svc);
    UINT cap = 0;
    for (;;) {
        IWbemClassObject *item = nullptr;
        ULONG got = 0;
        HRESULT hr = en->lpVtbl->Next(en, WBEM_INFINITE, 1, &item, &got);
        if (FAILED(hr) || got == 0 || !item)
            break;
        WB_GROW(s->items, s->count, cap);
        s->items[s->count++] = item;
    }
    InterlockedIncrement(&g_wbem_locks);
    return (IDispatch *)s;
}

/* ------------------------------------------------------------------ SWbemServices */

typedef struct SWbemServices {
    const IDispatchVtbl *lpVtbl;
    LONG refs;
    IWbemServices *svc;
    IDispatch *security;
} SWbemServices;

static HRESULT STDMETHODCALLTYPE svc_QueryInterface(IDispatch *This, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDispatch)) {
        *out = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE svc_AddRef(IDispatch *This)
{
    return (ULONG)InterlockedIncrement(&((SWbemServices *)This)->refs);
}

static ULONG STDMETHODCALLTYPE svc_Release(IDispatch *This)
{
    SWbemServices *s = (SWbemServices *)This;
    LONG n = InterlockedDecrement(&s->refs);
    if (!n) {
        if (s->svc)
            s->svc->lpVtbl->Release(s->svc);
        if (s->security)
            s->security->lpVtbl->Release(s->security);
        wb_free(s);
        InterlockedDecrement(&g_wbem_locks);
    }
    return (ULONG)n;
}

static HRESULT STDMETHODCALLTYPE svc_GetIDsOfNames(IDispatch *This, REFIID riid, LPOLESTR *names, UINT count, LCID lcid,
                                                   DISPID *ids)
{
    if (!names || !ids || !count)
        return E_INVALIDARG;
    for (UINT i = 0; i < count; i++)
        ids[i] = DISPID_UNKNOWN;
    if (wb_eq(names[0], L"ExecQuery")) {
        ids[0] = 1;
        return S_OK;
    }
    if (wb_eq(names[0], L"InstancesOf")) {
        ids[0] = 2;
        return S_OK;
    }
    if (wb_eq(names[0], L"Get")) {
        ids[0] = 3;
        return S_OK;
    }
    if (wb_eq(names[0], L"Security_")) {
        ids[0] = 4;
        return S_OK;
    }
    return DISP_E_UNKNOWNNAME;
}

static HRESULT STDMETHODCALLTYPE svc_Invoke(IDispatch *This, DISPID id, REFIID riid, LCID lcid, WORD flags,
                                            DISPPARAMS *dp, VARIANT *res, EXCEPINFO *excep, UINT *argerr)
{
    SWbemServices *s = (SWbemServices *)This;
    if (id == 1) { /* ExecQuery */
        BOOL q_own = FALSE, l_own = FALSE;
        BSTR query = arg_bstr(dp, 0, &q_own);
        BSTR lang = arg_bstr(dp, 1, &l_own);
        BSTR use_lang = (lang && *lang) ? lang : SysAllocString(L"WQL");
        IEnumWbemClassObject *en = nullptr;
        HRESULT hr = s->svc->lpVtbl->ExecQuery(s->svc, use_lang, query, WBEM_FLAG_FORWARD_ONLY, nullptr, &en);
        if (use_lang != lang)
            SysFreeString(use_lang);
        if (q_own)
            SysFreeString(query);
        if (l_own)
            SysFreeString(lang);
        if (FAILED(hr))
            return set_excep(excep, hr);
        IDispatch *set = swbem_set_from_enum(s->svc, en);
        en->lpVtbl->Release(en);
        if (!set)
            return E_OUTOFMEMORY;
        if (res) {
            res->vt = VT_DISPATCH;
            res->pdispVal = set;
        } else {
            set->lpVtbl->Release(set);
        }
        return S_OK;
    }
    if (id == 2) { /* InstancesOf */
        BOOL c_own = FALSE;
        BSTR cls = arg_bstr(dp, 0, &c_own);
        IEnumWbemClassObject *en = nullptr;
        HRESULT hr = s->svc->lpVtbl->CreateInstanceEnum(s->svc, cls, WBEM_FLAG_SHALLOW, nullptr, &en);
        if (c_own)
            SysFreeString(cls);
        if (FAILED(hr))
            return set_excep(excep, hr);
        IDispatch *set = swbem_set_from_enum(s->svc, en);
        en->lpVtbl->Release(en);
        if (!set)
            return E_OUTOFMEMORY;
        if (res) {
            res->vt = VT_DISPATCH;
            res->pdispVal = set;
        } else {
            set->lpVtbl->Release(set);
        }
        return S_OK;
    }
    if (id == 3) { /* Get */
        BOOL p_own = FALSE;
        BSTR path = arg_bstr(dp, 0, &p_own);
        IWbemClassObject *obj = nullptr;
        HRESULT hr = s->svc->lpVtbl->GetObject(s->svc, path, 0, nullptr, &obj, nullptr);
        if (p_own)
            SysFreeString(path);
        if (FAILED(hr))
            return set_excep(excep, hr);
        IDispatch *d = swbem_object_new(s->svc, obj);
        obj->lpVtbl->Release(obj);
        if (!d)
            return E_OUTOFMEMORY;
        if (res) {
            res->vt = VT_DISPATCH;
            res->pdispVal = d;
        } else {
            d->lpVtbl->Release(d);
        }
        return S_OK;
    }
    if (id == 4) { /* Security_ */
        if (res && s->security) {
            s->security->lpVtbl->AddRef(s->security);
            res->vt = VT_DISPATCH;
            res->pdispVal = s->security;
        }
        return S_OK;
    }
    return DISP_E_MEMBERNOTFOUND;
}

static const IDispatchVtbl SVC_VTBL = {svc_QueryInterface, svc_AddRef, svc_Release, disp_GetTypeInfoCount,
                                       disp_GetTypeInfo,   svc_GetIDsOfNames, svc_Invoke};

static IDispatch *swbem_services_new(IWbemServices *svc)
{
    SWbemServices *s = wb_alloc(sizeof(SWbemServices));
    if (!s)
        return nullptr;
    s->lpVtbl = &SVC_VTBL;
    s->refs = 1;
    s->svc = svc;
    svc->lpVtbl->AddRef(svc);
    s->security = swbem_security_new();
    InterlockedIncrement(&g_wbem_locks);
    return (IDispatch *)s;
}

/* ------------------------------------------------------------------ SWbemLocator */

typedef struct SWbemLocator {
    const IDispatchVtbl *lpVtbl;
    LONG refs;
    IDispatch *security;
} SWbemLocator;

static HRESULT STDMETHODCALLTYPE loc_QueryInterface(IDispatch *This, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDispatch)) {
        *out = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE loc_AddRef(IDispatch *This)
{
    return (ULONG)InterlockedIncrement(&((SWbemLocator *)This)->refs);
}

static ULONG STDMETHODCALLTYPE loc_Release(IDispatch *This)
{
    SWbemLocator *l = (SWbemLocator *)This;
    LONG n = InterlockedDecrement(&l->refs);
    if (!n) {
        if (l->security)
            l->security->lpVtbl->Release(l->security);
        wb_free(l);
        InterlockedDecrement(&g_wbem_locks);
    }
    return (ULONG)n;
}

static HRESULT STDMETHODCALLTYPE loc_GetIDsOfNames(IDispatch *This, REFIID riid, LPOLESTR *names, UINT count, LCID lcid,
                                                   DISPID *ids)
{
    if (!names || !ids || !count)
        return E_INVALIDARG;
    for (UINT i = 0; i < count; i++)
        ids[i] = DISPID_UNKNOWN;
    if (wb_eq(names[0], L"ConnectServer")) {
        ids[0] = 1;
        return S_OK;
    }
    if (wb_eq(names[0], L"Security_")) {
        ids[0] = 2;
        return S_OK;
    }
    return DISP_E_UNKNOWNNAME;
}

static HRESULT STDMETHODCALLTYPE loc_Invoke(IDispatch *This, DISPID id, REFIID riid, LCID lcid, WORD flags,
                                            DISPPARAMS *dp, VARIANT *res, EXCEPINFO *excep, UINT *argerr)
{
    SWbemLocator *l = (SWbemLocator *)This;
    if (id == 2) {
        if (res && l->security) {
            l->security->lpVtbl->AddRef(l->security);
            res->vt = VT_DISPATCH;
            res->pdispVal = l->security;
        }
        return S_OK;
    }
    if (id != 1)
        return DISP_E_MEMBERNOTFOUND;

    BOOL srv_own = FALSE, ns_own = FALSE;
    BSTR server = arg_bstr(dp, 0, &srv_own);
    BSTR ns = arg_bstr(dp, 1, &ns_own);
    const WCHAR *use_srv = (server && *server) ? server : L".";
    const WCHAR *use_ns = (ns && *ns) ? ns : L"root\\cimv2";
    while (*use_ns == L'\\' || *use_ns == L'/')
        use_ns++;

    WCHAR *full = wb_format(L"\\\\%s\\%s", use_srv, use_ns);
    if (srv_own)
        SysFreeString(server);
    if (ns_own)
        SysFreeString(ns);

    IWbemLocator *wloc = nullptr;
    HRESULT hr = wm_locator_new(&IID_IWbemLocator, (void **)&wloc);
    IWbemServices *wsvc = nullptr;
    if (SUCCEEDED(hr)) {
        BSTR bres = SysAllocString(full);
        hr = wloc->lpVtbl->ConnectServer(wloc, bres, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &wsvc);
        SysFreeString(bres);
        wloc->lpVtbl->Release(wloc);
    }
    wb_free(full);
    if (FAILED(hr))
        return set_excep(excep, hr);

    IDispatch *dsvc = swbem_services_new(wsvc);
    wsvc->lpVtbl->Release(wsvc);
    if (!dsvc)
        return E_OUTOFMEMORY;
    if (res) {
        res->vt = VT_DISPATCH;
        res->pdispVal = dsvc;
    } else {
        dsvc->lpVtbl->Release(dsvc);
    }
    return S_OK;
}

static const IDispatchVtbl LOC_VTBL = {loc_QueryInterface, loc_AddRef, loc_Release, disp_GetTypeInfoCount,
                                       disp_GetTypeInfo,   loc_GetIDsOfNames, loc_Invoke};

HRESULT wm_swbem_locator_new(REFIID riid, void **out)
{
    SWbemLocator *l = wb_alloc(sizeof(SWbemLocator));
    if (!l)
        return E_OUTOFMEMORY;
    l->lpVtbl = &LOC_VTBL;
    l->refs = 1;
    l->security = swbem_security_new();
    InterlockedIncrement(&g_wbem_locks);
    HRESULT hr = loc_QueryInterface((IDispatch *)l, riid, out);
    loc_Release((IDispatch *)l);
    return hr;
}
