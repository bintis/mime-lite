/*
 * XMLSchemaCache60: IXMLDOMSchemaCollection and IXMLDOMSchemaCollection2.
 * Stores schema documents keyed by namespace URI so callers such as AppVManifest.dll can attach schemas to a DOM
 * document and call validate().
 */
#include <xmldom/xmldom.h>

typedef struct XSchemaEntry {
    WCHAR *ns;
    IUnknown *node;
} XSchemaEntry;

typedef struct XSchemaCache XSchemaCache;

typedef struct XSchemaCacheVtbl {
    MIME_IUNKNOWN_METHODS(XSchemaCache)
    HRESULT(STDMETHODCALLTYPE *GetTypeInfoCount)(XSchemaCache *This, UINT *pctinfo);
    HRESULT(STDMETHODCALLTYPE *GetTypeInfo)(XSchemaCache *This, UINT iTInfo, LCID lcid, ITypeInfo **ppTInfo);
    HRESULT(STDMETHODCALLTYPE *GetIDsOfNames)(XSchemaCache *This, REFIID riid, LPOLESTR *rgszNames, UINT cNames,
                                              LCID lcid, DISPID *rgDispId);
    HRESULT(STDMETHODCALLTYPE *Invoke)(XSchemaCache *This, DISPID dispIdMember, REFIID riid, LCID lcid, WORD wFlags,
                                       DISPPARAMS *pDispParams, VARIANT *pVarResult, EXCEPINFO *pExcepInfo,
                                       UINT *puArgErr);
    HRESULT(STDMETHODCALLTYPE *add)(XSchemaCache *This, BSTR ns, VARIANT var);
    HRESULT(STDMETHODCALLTYPE *get)(XSchemaCache *This, BSTR ns, void **node);
    HRESULT(STDMETHODCALLTYPE *remove)(XSchemaCache *This, BSTR ns);
    HRESULT(STDMETHODCALLTYPE *get_length)(XSchemaCache *This, LONG *length);
    HRESULT(STDMETHODCALLTYPE *get_namespaceURI)(XSchemaCache *This, LONG index, BSTR *uri);
    HRESULT(STDMETHODCALLTYPE *addCollection)(XSchemaCache *This, XSchemaCache *other);
    HRESULT(STDMETHODCALLTYPE *get__newEnum)(XSchemaCache *This, IUnknown **ppUnk);
    HRESULT(STDMETHODCALLTYPE *validate)(XSchemaCache *This);
    HRESULT(STDMETHODCALLTYPE *put_validateOnLoad)(XSchemaCache *This, VARIANT_BOOL validateOnLoad);
    HRESULT(STDMETHODCALLTYPE *get_validateOnLoad)(XSchemaCache *This, VARIANT_BOOL *validateOnLoad);
    HRESULT(STDMETHODCALLTYPE *getSchema)(XSchemaCache *This, BSTR ns, void **schema);
    HRESULT(STDMETHODCALLTYPE *getDeclaration)(XSchemaCache *This, void *node, void **item);
} XSchemaCacheVtbl;

struct XSchemaCache {
    const XSchemaCacheVtbl *vtbl;
    LONG refs;
    UINT flags;
    VARIANT_BOOL validate_on_load;
    XSchemaEntry *entries;
    UINT count;
    UINT cap;
};

static int sc_find(const XSchemaCache *sc, const WCHAR *ns)
{
    const WCHAR *key = ns ? ns : L"";
    for (UINT i = 0; i < sc->count; i++) {
        const WCHAR *cur = sc->entries[i].ns ? sc->entries[i].ns : L"";
        if (wcscmp(cur, key) == 0)
            return (int)i;
    }
    return -1;
}

static void sc_entry_clear(XSchemaEntry *e)
{
    if (e->ns) {
        xd_free(e->ns);
        e->ns = nullptr;
    }
    if (e->node) {
        e->node->lpVtbl->Release(e->node);
        e->node = nullptr;
    }
}

static HRESULT STDMETHODCALLTYPE sc_qi(XSchemaCache *sc, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDispatch) ||
        IsEqualIID(riid, &IID_IXMLDOMSchemaCollection) || IsEqualIID(riid, &IID_IXMLDOMSchemaCollection2) ||
        IsEqualIID(riid, &CLSID_XMLSchemaCache60)) {
        InterlockedIncrement(&sc->refs);
        *out = sc;
        return S_OK;
    }
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE sc_addref(XSchemaCache *sc)
{
    return (ULONG)InterlockedIncrement(&sc->refs);
}

static ULONG STDMETHODCALLTYPE sc_release(XSchemaCache *sc)
{
    LONG refs = InterlockedDecrement(&sc->refs);
    if (refs == 0) {
        for (UINT i = 0; i < sc->count; i++)
            sc_entry_clear(&sc->entries[i]);
        xd_free(sc->entries);
        xd_free(sc);
        InterlockedDecrement(&xd_objects);
    }
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE sc_type_count(XSchemaCache *sc, UINT *count)
{
    if (!count)
        return E_POINTER;
    *count = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_type_info(XSchemaCache *sc, UINT index, LCID lcid, ITypeInfo **info)
{
    if (info)
        *info = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE sc_ids_of_names(XSchemaCache *sc, REFIID riid, LPOLESTR *names, UINT cnames,
                                                 LCID lcid, DISPID *ids)
{
    return DISP_E_UNKNOWNNAME;
}

static HRESULT STDMETHODCALLTYPE sc_invoke(XSchemaCache *sc, DISPID id, REFIID riid, LCID lcid, WORD flags,
                                           DISPPARAMS *params, VARIANT *result, EXCEPINFO *excep, UINT *argerr)
{
    return DISP_E_MEMBERNOTFOUND;
}

static HRESULT sc_store(XSchemaCache *sc, const WCHAR *ns, IUnknown *node)
{
    int idx = sc_find(sc, ns);
    if (idx >= 0) {
        if (sc->entries[idx].node)
            sc->entries[idx].node->lpVtbl->Release(sc->entries[idx].node);
        sc->entries[idx].node = node;
        return S_OK;
    }
    if (sc->count == sc->cap) {
        UINT ncap = sc->cap ? sc->cap * 2 : 8;
        XSchemaEntry *nentries = xd_realloc(sc->entries, ncap * sizeof(*nentries));
        if (!nentries) {
            if (node)
                node->lpVtbl->Release(node);
            return E_OUTOFMEMORY;
        }
        sc->entries = nentries;
        sc->cap = ncap;
    }
    const WCHAR *key = ns ? ns : L"";
    WCHAR *copy = xd_wcsdup(key, xd_wlen(key));
    if (!copy) {
        if (node)
            node->lpVtbl->Release(node);
        return E_OUTOFMEMORY;
    }
    sc->entries[sc->count].ns = copy;
    sc->entries[sc->count].node = node;
    sc->count++;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_remove(XSchemaCache *sc, BSTR ns)
{
    int idx = sc_find(sc, ns);
    if (idx < 0)
        return S_OK;
    sc_entry_clear(&sc->entries[idx]);
    for (UINT i = (UINT)idx + 1; i < sc->count; i++)
        sc->entries[i - 1] = sc->entries[i];
    sc->count--;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_add(XSchemaCache *sc, BSTR ns, VARIANT var)
{
    const VARIANT *v = xv_deref(&var);
    if (!v || v->vt == VT_EMPTY || v->vt == VT_NULL)
        return sc_remove(sc, ns);
    IUnknown *kept = nullptr;
    if (v->vt == VT_DISPATCH || v->vt == VT_UNKNOWN) {
        IUnknown *src = v->punkVal;
        if (!src)
            return E_INVALIDARG;
        if (FAILED(src->lpVtbl->QueryInterface(src, &IID_IXMLDOMNode, (void **)&kept))) {
            src->lpVtbl->AddRef(src);
            kept = src;
        }
        return sc_store(sc, ns, kept);
    }
    if (v->vt == VT_BSTR) {
        if (!v->bstrVal || !v->bstrVal[0])
            return E_INVALIDARG;
        return sc_store(sc, ns, nullptr);
    }
    return E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE sc_get(XSchemaCache *sc, BSTR ns, void **node)
{
    if (!node)
        return E_POINTER;
    *node = nullptr;
    int idx = sc_find(sc, ns);
    if (idx < 0 || !sc->entries[idx].node)
        return S_OK;
    return sc->entries[idx].node->lpVtbl->QueryInterface(sc->entries[idx].node, &IID_IXMLDOMNode, node);
}

static HRESULT STDMETHODCALLTYPE sc_get_length(XSchemaCache *sc, LONG *length)
{
    if (!length)
        return E_POINTER;
    *length = (LONG)sc->count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_namespace_uri(XSchemaCache *sc, LONG index, BSTR *uri)
{
    if (!uri)
        return E_POINTER;
    *uri = nullptr;
    if (index < 0 || (UINT)index >= sc->count)
        return E_INVALIDARG;
    const WCHAR *ns = sc->entries[index].ns ? sc->entries[index].ns : L"";
    *uri = xd_bstr(ns, xd_wlen(ns));
    return *uri ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE sc_add_collection(XSchemaCache *sc, XSchemaCache *other)
{
    if (!other)
        return E_INVALIDARG;
    LONG len = 0;
    HRESULT hr = other->vtbl->get_length(other, &len);
    if (FAILED(hr))
        return hr;
    for (LONG i = 0; i < len; i++) {
        BSTR ns = nullptr;
        hr = other->vtbl->get_namespaceURI(other, i, &ns);
        if (FAILED(hr))
            return hr;
        IUnknown *node = nullptr;
        hr = other->vtbl->get(other, ns, (void **)&node);
        if (SUCCEEDED(hr)) {
            hr = sc_store(sc, ns, node);
        } else if (node) {
            node->lpVtbl->Release(node);
        }
        SysFreeString(ns);
        if (FAILED(hr))
            return hr;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_new_enum(XSchemaCache *sc, IUnknown **ppUnk)
{
    if (!ppUnk)
        return E_POINTER;
    *ppUnk = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE sc_validate(XSchemaCache *sc)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_put_validate_on_load(XSchemaCache *sc, VARIANT_BOOL validateOnLoad)
{
    sc->validate_on_load = validateOnLoad ? VARIANT_TRUE : VARIANT_FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_validate_on_load(XSchemaCache *sc, VARIANT_BOOL *validateOnLoad)
{
    if (!validateOnLoad)
        return E_POINTER;
    *validateOnLoad = sc->validate_on_load;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sc_get_schema(XSchemaCache *sc, BSTR ns, void **schema)
{
    if (schema)
        *schema = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE sc_get_declaration(XSchemaCache *sc, void *node, void **item)
{
    if (item)
        *item = nullptr;
    return E_NOTIMPL;
}

static const XSchemaCacheVtbl g_schema_cache_vtbl = {
    sc_qi,
    sc_addref,
    sc_release,
    sc_type_count,
    sc_type_info,
    sc_ids_of_names,
    sc_invoke,
    sc_add,
    sc_get,
    sc_remove,
    sc_get_length,
    sc_get_namespace_uri,
    sc_add_collection,
    sc_get_new_enum,
    sc_validate,
    sc_put_validate_on_load,
    sc_get_validate_on_load,
    sc_get_schema,
    sc_get_declaration,
};

HRESULT xd_create_schema_cache(UINT flags, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    XSchemaCache *sc = xd_alloc(sizeof(*sc));
    if (!sc)
        return E_OUTOFMEMORY;
    sc->vtbl = &g_schema_cache_vtbl;
    sc->refs = 1;
    sc->flags = flags;
    sc->validate_on_load = VARIANT_TRUE;
    InterlockedIncrement(&xd_objects);
    HRESULT hr = sc_qi(sc, riid, out);
    sc_release(sc);
    return hr;
}
