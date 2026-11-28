/* The native MSXML namespace manager. A context owns its prefix declarations. */
#include <xmldom/xmldom.h>

#define XML_BUFFER_TOO_SMALL ((HRESULT)0xC00CE226)

static const WCHAR xml_uri[] = L"http://www.w3.org/XML/1998/namespace";
static const WCHAR xmlns_uri[] = L"http://www.w3.org/2000/xmlns/";

typedef struct Binding {
    struct Binding *next;
    WCHAR *prefix;
    WCHAR *uri;
} Binding;

typedef struct NamespaceScope {
    struct NamespaceScope *parent;
    Binding *bindings;
} NamespaceScope;

typedef struct NamespaceManager {
    const struct NamespaceVtbl *vtbl;
    LONG refs;
    VARIANT_BOOL allow_override;
    NamespaceScope base;
    NamespaceScope *scope;
} NamespaceManager;

typedef struct NamespaceVtbl {
    MIME_IUNKNOWN_METHODS(NamespaceManager)
    HRESULT(STDMETHODCALLTYPE *putAllowOverride)(NamespaceManager *, VARIANT_BOOL);
    HRESULT(STDMETHODCALLTYPE *getAllowOverride)(NamespaceManager *, VARIANT_BOOL *);
    HRESULT(STDMETHODCALLTYPE *reset)(NamespaceManager *);
    HRESULT(STDMETHODCALLTYPE *pushContext)(NamespaceManager *);
    HRESULT(STDMETHODCALLTYPE *pushNodeContext)(NamespaceManager *, XNode *, VARIANT_BOOL);
    HRESULT(STDMETHODCALLTYPE *popContext)(NamespaceManager *);
    HRESULT(STDMETHODCALLTYPE *declarePrefix)(NamespaceManager *, const WCHAR *, const WCHAR *);
    HRESULT(STDMETHODCALLTYPE *getDeclaredPrefix)(NamespaceManager *, LONG, WCHAR *, int *);
    HRESULT(STDMETHODCALLTYPE *getPrefix)(NamespaceManager *, const WCHAR *, LONG, WCHAR *, int *);
    HRESULT(STDMETHODCALLTYPE *getURI)(NamespaceManager *, const WCHAR *, XNode *, WCHAR *, int *);
} NamespaceVtbl;

static void clear_scope(NamespaceScope *scope)
{
    while (scope->bindings) {
        Binding *binding = scope->bindings;
        scope->bindings = binding->next;
        xd_free(binding->prefix);
        xd_free(binding->uri);
        xd_free(binding);
    }
}

static HRESULT STDMETHODCALLTYPE reset(NamespaceManager *manager)
{
    while (manager->scope != &manager->base) {
        NamespaceScope *scope = manager->scope;
        manager->scope = scope->parent;
        clear_scope(scope);
        xd_free(scope);
    }
    clear_scope(&manager->base);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE add_ref(NamespaceManager *manager)
{
    return InterlockedIncrement(&manager->refs);
}

static ULONG STDMETHODCALLTYPE release(NamespaceManager *manager)
{
    ULONG refs = InterlockedDecrement(&manager->refs);
    if (!refs) {
        reset(manager);
        xd_free(manager);
        InterlockedDecrement(&xd_objects);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE query(NamespaceManager *manager, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IMXNamespaceManager))
        return E_NOINTERFACE;
    add_ref(manager);
    *out = manager;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE put_override(NamespaceManager *manager, VARIANT_BOOL value)
{
    manager->allow_override = value ? VARIANT_TRUE : VARIANT_FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE get_override(NamespaceManager *manager, VARIANT_BOOL *value)
{
    if (!value)
        return E_POINTER;
    *value = manager->allow_override;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE push_context(NamespaceManager *manager)
{
    NamespaceScope *scope = xd_alloc(sizeof(*scope));
    if (!scope)
        return E_OUTOFMEMORY;
    scope->parent = manager->scope;
    manager->scope = scope;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE pop_context(NamespaceManager *manager)
{
    NamespaceScope *scope = manager->scope;
    if (!scope->parent)
        return E_FAIL;
    manager->scope = scope->parent;
    clear_scope(scope);
    xd_free(scope);
    return S_OK;
}

static Binding **find_slot(NamespaceScope *scope, const WCHAR *prefix)
{
    Binding **slot = &scope->bindings;
    while (*slot && wcscmp((*slot)->prefix, prefix))
        slot = &(*slot)->next;
    return slot;
}

static HRESULT bind(NamespaceScope *scope, const WCHAR *prefix, const WCHAR *uri, BOOL overwrite)
{
    Binding **slot = find_slot(scope, prefix);
    if (*slot && !overwrite)
        return E_FAIL;
    WCHAR *uri_copy = xd_wcsdup(uri, xd_wlen(uri));
    if (!uri_copy)
        return E_OUTOFMEMORY;
    if (*slot) {
        xd_free((*slot)->uri);
        (*slot)->uri = uri_copy;
        return S_FALSE;
    }
    Binding *binding = xd_alloc(sizeof(*binding));
    WCHAR *prefix_copy = xd_wcsdup(prefix, xd_wlen(prefix));
    if (!binding || !prefix_copy) {
        xd_free(binding);
        xd_free(prefix_copy);
        xd_free(uri_copy);
        return E_OUTOFMEMORY;
    }
    binding->prefix = prefix_copy;
    binding->uri = uri_copy;
    binding->next = scope->bindings;
    scope->bindings = binding;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE declare_prefix(NamespaceManager *manager, const WCHAR *prefix, const WCHAR *uri)
{
    if (!prefix)
        prefix = L"";
    if ((!uri && *prefix) || !wcscmp(prefix, L"xml") || !wcscmp(prefix, L"xmlns") ||
        (uri && (!wcscmp(uri, xml_uri) || !wcscmp(uri, xmlns_uri))) ||
        (*prefix && xd_check_name(prefix, xd_wlen(prefix), FALSE) >= 0))
        return E_INVALIDARG;
    return bind(manager->scope, prefix, uri ? uri : L"", manager->allow_override != VARIANT_FALSE);
}

static HRESULT STDMETHODCALLTYPE push_node_context(NamespaceManager *manager, XNode *node, VARIANT_BOOL deep)
{
    if (!xd_node_is_ours(node))
        return E_INVALIDARG;
    HRESULT hr = push_context(manager);
    if (FAILED(hr))
        return hr;
    for (XNode *at = node; at; at = at->parent) {
        if (at->type == XN_ELEMENT) {
            for (XNode *attr = at->attrs; attr; attr = attr->next) {
                if (!xd_is_xmlns_attr(attr))
                    continue;
                const WCHAR *prefix = attr->local ? attr->qname + attr->local : L"";
                if (!wcscmp(prefix, L"xml"))
                    continue;
                /* A declaration nearest the context node shadows every ancestor. */
                if (*find_slot(manager->scope, prefix))
                    continue;
                hr = bind(manager->scope, prefix, attr->value ? attr->value : L"", FALSE);
                if (FAILED(hr)) {
                    pop_context(manager);
                    return hr;
                }
            }
        }
        if (!deep)
            break;
    }
    return S_OK;
}

static const Binding *lookup_binding(NamespaceScope *scope, const WCHAR *prefix)
{
    for (NamespaceScope *at = scope; at; at = at->parent) {
        Binding *binding = *find_slot(at, prefix);
        if (binding)
            return binding;
    }
    return nullptr;
}

static HRESULT copy_result(const WCHAR *value, WCHAR *buffer, int *chars, HRESULT missing)
{
    if (!chars)
        return E_POINTER;
    if (!value) {
        if (missing == S_FALSE) {
            if (buffer && *chars > 0)
                *buffer = 0;
            *chars = 0;
        }
        return missing;
    }
    int length = (int)xd_wlen(value);
    if (buffer && *chars <= length)
        return XML_BUFFER_TOO_SMALL;
    if (buffer)
        memcpy(buffer, value, ((SIZE_T)length + 1) * sizeof(WCHAR));
    *chars = length;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE get_declared(NamespaceManager *manager, LONG index, WCHAR *buffer, int *chars)
{
    if (index < 0)
        return E_FAIL;
    if (manager->scope == &manager->base && !index--)
        return copy_result(L"xml", buffer, chars, E_FAIL);
    Binding *binding = manager->scope->bindings;
    while (binding && index-- > 0)
        binding = binding->next;
    return copy_result(binding ? binding->prefix : nullptr, buffer, chars, E_FAIL);
}

static HRESULT STDMETHODCALLTYPE get_prefix(NamespaceManager *manager, const WCHAR *uri, LONG index,
                                            WCHAR *buffer, int *chars)
{
    if (!chars)
        return E_POINTER;
    if (index < 0)
        return E_FAIL;
    if (!uri)
        return E_INVALIDARG;
    if (!wcscmp(uri, xml_uri))
        return copy_result(!index ? L"xml" : nullptr, buffer, chars, E_FAIL);
    for (NamespaceScope *scope = manager->scope; scope; scope = scope->parent) {
        for (Binding *binding = scope->bindings; binding; binding = binding->next) {
            if (!wcscmp(binding->uri, uri) && lookup_binding(manager->scope, binding->prefix) == binding && !index--)
                return copy_result(binding->prefix, buffer, chars, E_FAIL);
        }
    }
    return copy_result(nullptr, buffer, chars, E_FAIL);
}

static HRESULT STDMETHODCALLTYPE get_uri(NamespaceManager *manager, const WCHAR *prefix, XNode *node,
                                         WCHAR *buffer, int *chars)
{
    if (!prefix)
        return E_INVALIDARG;
    if (node && !xd_node_is_ours(node))
        return E_INVALIDARG;
    if (!wcscmp(prefix, L"xml"))
        return copy_result(xml_uri, buffer, chars, S_FALSE);
    if (node)
        return copy_result(xd_lookup_ns(node, prefix, xd_wlen(prefix)), buffer, chars, S_FALSE);
    const Binding *binding = lookup_binding(manager->scope, prefix);
    return copy_result(binding ? binding->uri : nullptr, buffer, chars, S_FALSE);
}

static const NamespaceVtbl manager_vtbl = {
    query, add_ref, release, put_override, get_override, reset, push_context, push_node_context,
    pop_context, declare_prefix, get_declared, get_prefix, get_uri,
};

HRESULT xd_create_namespace_manager(REFIID iid, void **out)
{
    NamespaceManager *manager = xd_alloc(sizeof(*manager));
    if (!manager)
        return E_OUTOFMEMORY;
    manager->vtbl = &manager_vtbl;
    manager->refs = 1;
    manager->allow_override = VARIANT_TRUE;
    manager->scope = &manager->base;
    InterlockedIncrement(&xd_objects);
    HRESULT hr = query(manager, iid, out);
    release(manager);
    return hr;
}
