#include "vaultcli_private.h"

/*
 * The local PropertySet supplies storage and snapshots. This wrapper limits
 * keys and implements Vault's observable and iterable interfaces.
 */
typedef struct STORE {
    WRT_AGILE Object;
    IInspectable *Set;
    IInspectable *Map;
    WRT_EVENT Changed;
} STORE;

static const struct {
    const WCHAR *Name;
    INT32 Type;
} g_properties[] = {
    {L"application", 12},
    {L"applicationid", 16},
    {L"hidden", 11},
};

#define PROPERTY_TYPE_EMPTY 0
#define PROPERTY_TYPE_INSPECTABLE 13
#define PROPERTY_TYPE_GUID 16

static const GUID g_ie_app_id = {0x4E3CB6D5, 0x2556, 0x4CD8, {0xA4, 0x8D, 0xC7, 0x55, 0xC7, 0x37, 0xCB, 0xA6}};

static STORE *store_of(void *iface)
{
    return (STORE *)((WRT_IFACE *)iface)->Owner;
}

/* ValidateProperty: the key, then the type of the value, then the application of the browser. */
static HRESULT validate(HSTRING key, IInspectable *value)
{
    IInspectable *pv = nullptr;
    HRESULT query = S_OK;
    if (value) {
        query = value->lpVtbl->QueryInterface(value, &IID_IPropertyValue, (void **)&pv);
        if (query == E_NOINTERFACE)
            query = S_OK;
    }
    ULONG i;
    for (i = 0; i < ARRAYSIZE(g_properties); i++) {
        HSTRING_HEADER header;
        HSTRING name;
        INT32 order = 1;
        WindowsCreateStringReference(g_properties[i].Name, (UINT32)wcslen(g_properties[i].Name), &header, &name);
        WindowsCompareStringOrdinal(name, key, &order);
        if (!order)
            break;
    }
    HRESULT hr = S_OK;
    if (i == ARRAYSIZE(g_properties)) {
        VaultOriginate(E_INVALIDARG, VAULT_PROPERTY_NOT_FOUND);
        hr = E_INVALIDARG;
        goto done;
    }
    if (FAILED(query)) {
        hr = query;
        goto done;
    }
    INT32 type = !value ? PROPERTY_TYPE_EMPTY : PROPERTY_TYPE_INSPECTABLE;
    if (pv) {
        hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, INT32 *))SLOT(pv, 6))(pv, &type);
        if (FAILED(hr))
            goto done;
    }
    if (type != g_properties[i].Type) {
        VaultOriginate(E_INVALIDARG, VAULT_INVALID_TYPE);
        hr = E_INVALIDARG;
        goto done;
    }
    if (type == PROPERTY_TYPE_GUID) {
        GUID id;
        hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, GUID *))SLOT(pv, 20))(pv, &id);
        if (FAILED(hr) || !IsEqualGUID(&id, &g_ie_app_id))
            goto done;
        /* an app container without the capability cannot claim the application of the browser. */
        BOOL unprivileged = FALSE;
        DWORD error = VaultPrivilege(TRUE, &unprivileged);
        if (error) {
            hr = HRESULT_FROM_WIN32(error);
        } else if (unprivileged) {
            VaultOriginate(E_INVALIDARG, VAULT_RESTRICTED);
            hr = E_INVALIDARG;
        }
    }
done:
    if (pv)
        pv->lpVtbl->Release(pv);
    return hr;
}

/* ------------------------------------------------------------------ IMap of String and Object */

static HRESULT STDMETHODCALLTYPE map_lookup(void *This, HSTRING key, IInspectable **value)
{
    IInspectable *m = store_of(This)->Map;
    return ((HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, IInspectable **))SLOT(m, 6))(m, key, value);
}

static HRESULT STDMETHODCALLTYPE map_size(void *This, UINT32 *size)
{
    IInspectable *m = store_of(This)->Map;
    return ((HRESULT(STDMETHODCALLTYPE *)(void *, UINT32 *))SLOT(m, 7))(m, size);
}

static HRESULT STDMETHODCALLTYPE map_has_key(void *This, HSTRING key, BOOLEAN *found)
{
    IInspectable *m = store_of(This)->Map;
    return ((HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, BOOLEAN *))SLOT(m, 8))(m, key, found);
}

static HRESULT STDMETHODCALLTYPE map_get_view(void *This, void **view)
{
    IInspectable *m = store_of(This)->Map;
    return ((HRESULT(STDMETHODCALLTYPE *)(void *, void **))SLOT(m, 9))(m, view);
}

static void release(IInspectable *object);

MIME_DEFINE_GUID(IID_IMapChangedEventArgs_String, 0x60141efb, 0xf2f9, 0x5377, 0x96, 0xfd, 0xf8, 0xc6, 0x0d, 0x95, 0x58, 0xb5);
MIME_DEFINE_GUID(IID_IKeyValuePair_String_Object, 0x09335560, 0x6c6b, 0x5a26, 0x93, 0x48, 0x97, 0xb7, 0x81, 0x13, 0x2b, 0x20);
MIME_DEFINE_GUID(IID_IIterator_Pair_String_Object, 0x5db5fa32, 0x707c, 0x5849, 0xa0, 0x6b, 0x91, 0xc8, 0xeb, 0x9d, 0x10, 0xe8);

enum { MAP_RESET, MAP_INSERTED, MAP_REMOVED, MAP_CHANGED };

typedef struct STORE_ENTRY {
    WRT_AGILE Object;
    HSTRING Key;
    IInspectable *Value;
    INT32 Change;
} STORE_ENTRY;

static HRESULT STDMETHODCALLTYPE entry_key(void *This, HSTRING *out)
{
    STORE_ENTRY *entry = (STORE_ENTRY *)((WRT_IFACE *)This)->Owner;
    return out ? WindowsDuplicateString(entry->Key, out) : E_POINTER;
}

static HRESULT STDMETHODCALLTYPE entry_value(void *This, IInspectable **out)
{
    if (!out)
        return E_POINTER;
    STORE_ENTRY *entry = (STORE_ENTRY *)((WRT_IFACE *)This)->Owner;
    *out = entry->Value;
    if (*out)
        (*out)->lpVtbl->AddRef(*out);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE entry_change(void *This, INT32 *out)
{
    if (!out)
        return E_POINTER;
    STORE_ENTRY *entry = (STORE_ENTRY *)((WRT_IFACE *)This)->Owner;
    *out = entry->Change;
    return S_OK;
}

static void entry_destroy(WRT_OBJECT *object)
{
    STORE_ENTRY *entry = (STORE_ENTRY *)object;
    WindowsDeleteString(entry->Key);
    release(entry->Value);
    HeapFree(GetProcessHeap(), 0, entry);
}

static const WRT_CLASS g_change_class = {nullptr, 1, {&IID_IMapChangedEventArgs_String}, 0, entry_destroy};
static const WRT_CLASS g_pair_class = {nullptr, 1, {&IID_IKeyValuePair_String_Object}, 0, entry_destroy};
static const void *const g_change_vtbl[] = {WRT_SLOTS_INSPECTABLE, entry_change, entry_key};
static const void *const g_pair_vtbl[] = {WRT_SLOTS_INSPECTABLE, entry_key, entry_value};

static HRESULT entry_create(HSTRING key, IInspectable *value, INT32 change, BOOL event, IInspectable **out)
{
    STORE_ENTRY *entry = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*entry));
    if (!entry)
        return E_OUTOFMEMORY;
    HRESULT hr = WindowsDuplicateString(key, &entry->Key);
    if (FAILED(hr)) {
        HeapFree(GetProcessHeap(), 0, entry);
        return hr;
    }
    const void *vtables[] = {event ? g_change_vtbl : g_pair_vtbl};
    WrtAgileInit(&entry->Object, event ? &g_change_class : &g_pair_class, vtables);
    entry->Value = value;
    if (value)
        value->lpVtbl->AddRef(value);
    entry->Change = change;
    *out = WrtAgileIface(&entry->Object);
    return S_OK;
}

static void notify_change(STORE *store, INT32 change, HSTRING key)
{
    if (!WrtEventCount(&store->Changed))
        return;
    IInspectable *args = nullptr, *sender = nullptr;
    if (SUCCEEDED(entry_create(key, nullptr, change, TRUE, &args))) {
        IInspectable *root = WrtAgileIface(&store->Object);
        if (SUCCEEDED(root->lpVtbl->QueryInterface(root, &IID_IObservableMap_String_Object, (void **)&sender))) {
            WrtEventInvoke(&store->Changed, sender, args);
            release(sender);
        }
        release(args);
    }
}

static HRESULT STDMETHODCALLTYPE map_insert(void *This, HSTRING key, IInspectable *value, BOOLEAN *replaced)
{
    IInspectable *m = store_of(This)->Map;
    HRESULT hr = validate(key, value);
    if (FAILED(hr))
        return hr;
    hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, IInspectable *, BOOLEAN *))SLOT(m, 10))(m, key, value,
                                                                                                  replaced);
    if (SUCCEEDED(hr))
        notify_change(store_of(This), *replaced ? MAP_CHANGED : MAP_INSERTED, key);
    return hr;
}

static HRESULT STDMETHODCALLTYPE map_remove(void *This, HSTRING key)
{
    STORE *store = store_of(This);
    IInspectable *m = store->Map;
    HRESULT hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING))SLOT(m, 11))(m, key);
    if (SUCCEEDED(hr))
        notify_change(store, MAP_REMOVED, key);
    return hr;
}

static HRESULT STDMETHODCALLTYPE map_clear(void *This)
{
    STORE *store = store_of(This);
    IInspectable *m = store->Map;
    HRESULT hr = ((HRESULT(STDMETHODCALLTYPE *)(void *))SLOT(m, 12))(m);
    if (SUCCEEDED(hr))
        notify_change(store, MAP_RESET, nullptr);
    return hr;
}

static const void *const g_map_vtbl[] = {WRT_SLOTS_INSPECTABLE, map_lookup, map_size,   map_has_key, map_get_view,
                                         map_insert,            map_remove, map_clear};

/* ------------------------------------------------------------------ IIterable, IObservableMap, IPropertySet */

typedef struct STORE_ITERATOR {
    WRT_AGILE Object;
    SRWLOCK Lock;
    UINT32 Index, Count;
    IInspectable *Pairs[ARRAYSIZE(g_properties)];
} STORE_ITERATOR;

static STORE_ITERATOR *iterator_of(void *This)
{
    return (STORE_ITERATOR *)((WRT_IFACE *)This)->Owner;
}

static HRESULT STDMETHODCALLTYPE iterator_current(void *This, IInspectable **out)
{
    if (!out)
        return E_POINTER;
    STORE_ITERATOR *iterator = iterator_of(This);
    AcquireSRWLockShared(&iterator->Lock);
    *out = iterator->Index < iterator->Count ? iterator->Pairs[iterator->Index] : nullptr;
    if (*out)
        (*out)->lpVtbl->AddRef(*out);
    ReleaseSRWLockShared(&iterator->Lock);
    return *out ? S_OK : E_BOUNDS;
}

static HRESULT STDMETHODCALLTYPE iterator_has_current(void *This, BOOLEAN *out)
{
    if (!out)
        return E_POINTER;
    STORE_ITERATOR *iterator = iterator_of(This);
    AcquireSRWLockShared(&iterator->Lock);
    *out = iterator->Index < iterator->Count;
    ReleaseSRWLockShared(&iterator->Lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE iterator_next(void *This, BOOLEAN *out)
{
    if (!out)
        return E_POINTER;
    STORE_ITERATOR *iterator = iterator_of(This);
    AcquireSRWLockExclusive(&iterator->Lock);
    if (iterator->Index < iterator->Count)
        iterator->Index++;
    *out = iterator->Index < iterator->Count;
    ReleaseSRWLockExclusive(&iterator->Lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE iterator_get_many(void *This, UINT32 capacity, IInspectable **out, UINT32 *actual)
{
    if (!actual || (capacity && !out))
        return E_POINTER;
    STORE_ITERATOR *iterator = iterator_of(This);
    UINT32 count = 0;
    AcquireSRWLockExclusive(&iterator->Lock);
    while (count < capacity && iterator->Index < iterator->Count) {
        IInspectable *pair = iterator->Pairs[iterator->Index++];
        pair->lpVtbl->AddRef(pair);
        out[count++] = pair;
    }
    ReleaseSRWLockExclusive(&iterator->Lock);
    *actual = count;
    return S_OK;
}

static void iterator_destroy(WRT_OBJECT *object)
{
    STORE_ITERATOR *iterator = (STORE_ITERATOR *)object;
    for (UINT32 i = 0; i < iterator->Count; i++)
        release(iterator->Pairs[i]);
    HeapFree(GetProcessHeap(), 0, iterator);
}

static const WRT_CLASS g_iterator_class = {
    nullptr, 1, {&IID_IIterator_Pair_String_Object}, 0, iterator_destroy};
static const void *const g_iterator_vtbl[] = {WRT_SLOTS_INSPECTABLE,
    iterator_current, iterator_has_current, iterator_next, iterator_get_many};

static HRESULT STDMETHODCALLTYPE iterable_first(void *This, void **first)
{
    if (!first)
        return E_POINTER;
    *first = nullptr;
    IInspectable *view = nullptr;
    HRESULT hr = map_get_view(This, (void **)&view);
    if (FAILED(hr))
        return hr;
    STORE_ITERATOR *iterator = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*iterator));
    if (!iterator) {
        release(view);
        return E_OUTOFMEMORY;
    }
    const void *vtables[] = {g_iterator_vtbl};
    WrtAgileInit(&iterator->Object, &g_iterator_class, vtables);
    for (UINT32 i = 0; i < ARRAYSIZE(g_properties); i++) {
        HSTRING key;
        HSTRING_HEADER header;
        IInspectable *value = nullptr;
        WindowsCreateStringReference(g_properties[i].Name, (UINT32)wcslen(g_properties[i].Name), &header, &key);
        hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, IInspectable **))SLOT(view, 6))(view, key, &value);
        if (hr == E_BOUNDS) {
            hr = S_OK;
            continue;
        }
        if (SUCCEEDED(hr)) {
            hr = entry_create(key, value, 0, FALSE, &iterator->Pairs[iterator->Count]);
            release(value);
            if (SUCCEEDED(hr))
                iterator->Count++;
        }
        if (FAILED(hr))
            break;
    }
    release(view);
    IInspectable *result = WrtAgileIface(&iterator->Object);
    if (FAILED(hr))
        release(result);
    else
        *first = result;
    return hr;
}

static const void *const g_iterable_vtbl[] = {WRT_SLOTS_INSPECTABLE, iterable_first};

static HRESULT STDMETHODCALLTYPE observable_add(void *This, IUnknown *handler, EventRegistrationToken *token)
{
    return WrtEventAdd(&store_of(This)->Changed, (IWrtEventHandler *)handler, token);
}

static HRESULT STDMETHODCALLTYPE observable_remove(void *This, EventRegistrationToken token)
{
    return WrtEventRemove(&store_of(This)->Changed, token);
}

static const void *const g_observable_vtbl[] = {WRT_SLOTS_INSPECTABLE, observable_add, observable_remove};
static const void *const g_set_vtbl[] = {WRT_SLOTS_INSPECTABLE};

static void release(IInspectable *object)
{
    if (object)
        object->lpVtbl->Release(object);
}

static void store_destroy(WRT_OBJECT *object)
{
    STORE *s = (STORE *)object;
    release(s->Map);
    WrtEventClear(&s->Changed);
    release(s->Set);
    HeapFree(GetProcessHeap(), 0, s);
}

static const WRT_CLASS g_store_class = {L"Windows.Security.Credentials.PasswordCredentialPropertyStore",
                                        5,
                                        {&IID_IMap_String_Object, &IID_IWeakReferenceSource,
                                         &IID_IIterable_Pair_String_Object, &IID_IObservableMap_String_Object,
                                         &IID_IPropertySet},
                                        0,
                                        store_destroy};

static HRESULT create(const WCHAR *class_name, IInspectable **out)
{
    HSTRING_HEADER header;
    HSTRING name;
    HRESULT hr = WindowsCreateStringReference(class_name, (UINT32)wcslen(class_name), &header, &name);
    return SUCCEEDED(hr) ? RoActivateInstance(name, out) : hr;
}

HRESULT StoreNew(IInspectable **out)
{
    *out = nullptr;
    STORE *s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
    if (!s)
        return E_OUTOFMEMORY;
    const void *vtables[] = {g_map_vtbl, &WrtWeakSourceVtbl, g_iterable_vtbl, g_observable_vtbl, g_set_vtbl};
    WrtAgileInit(&s->Object, &g_store_class, vtables);
    IInspectable *created = nullptr;
    HRESULT hr = create(L"Windows.Foundation.Collections.PropertySet", &created);
    if (SUCCEEDED(hr)) {
        hr = created->lpVtbl->QueryInterface(created, &IID_IPropertySet, (void **)&s->Set);
        created->lpVtbl->Release(created);
    }
    if (FAILED(hr))
        VaultOriginate(hr, VAULT_CREATE_SET);
    if (SUCCEEDED(hr))
        hr = s->Set->lpVtbl->QueryInterface(s->Set, &IID_IMap_String_Object, (void **)&s->Map);
    if (FAILED(hr)) {
        WrtAgileRelease((WRT_IFACE *)WrtAgileIface(&s->Object));
        return hr;
    }
    *out = WrtAgileIface(&s->Object);
    return S_OK;
}

static HRESULT insert(IInspectable *store, const WCHAR *key, IInspectable *value)
{
    HSTRING_HEADER header;
    HSTRING name;
    WindowsCreateStringReference(key, (UINT32)wcslen(key), &header, &name);
    BOOLEAN replaced;
    HRESULT hr = map_insert(store, name, value, &replaced);
    if (FAILED(hr))
        VaultOriginate(hr, VAULT_INSERT_FAILED);
    return hr;
}

/*
 * CreatePropertySet: a store with the application, empty, its id, null unless given, and whether it is hidden, all
 * made by the PropertyValue statics of wintypes.
 */
HRESULT StoreCreateSet(const WCHAR *application, const GUID *application_id, BOOLEAN hidden, IInspectable **out)
{
    *out = nullptr;
    IInspectable *store;
    HRESULT hr = StoreNew(&store);
    if (FAILED(hr))
        return hr;
    IInspectable *values = nullptr;
    HSTRING_HEADER header;
    HSTRING name;
    static const WCHAR property_value[] = L"Windows.Foundation.PropertyValue";
    hr = WindowsCreateStringReference(property_value, ARRAYSIZE(property_value) - 1, &header, &name);
    if (SUCCEEDED(hr))
        hr = RoGetActivationFactory(name, &IID_IPropertyValueStatics, (void **)&values);
    if (FAILED(hr))
        VaultOriginate(hr, VAULT_CREATE_SET);
    IInspectable *value = nullptr;
    HSTRING_HEADER text_header;
    HSTRING text = nullptr;
    if (SUCCEEDED(hr) && application && *application)
        hr = WindowsCreateStringReference(application, (UINT32)wcslen(application), &text_header, &text);
    if (SUCCEEDED(hr))
        hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, IInspectable **))SLOT(values, 18))(values, text, &value);
    if (SUCCEEDED(hr)) {
        hr = insert(store, g_properties[0].Name, value);
        release(value);
        value = nullptr;
    }
    static const GUID null_guid;
    if (SUCCEEDED(hr))
        hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, GUID, IInspectable **))SLOT(values, 20))(
            values, application_id ? *application_id : null_guid, &value);
    if (SUCCEEDED(hr)) {
        hr = insert(store, g_properties[1].Name, value);
        release(value);
        value = nullptr;
    }
    if (SUCCEEDED(hr))
        hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, BOOLEAN, IInspectable **))SLOT(values, 17))(values, hidden, &value);
    if (SUCCEEDED(hr)) {
        hr = insert(store, g_properties[2].Name, value);
        release(value);
    }
    release(values);
    if (FAILED(hr)) {
        release(store);
        return hr;
    }
    *out = store;
    return S_OK;
}

static HRESULT lookup(STORE *s, const WCHAR *key, IInspectable **value)
{
    HSTRING_HEADER header;
    HSTRING name;
    WindowsCreateStringReference(key, (UINT32)wcslen(key), &header, &name);
    *value = nullptr;
    IInspectable *found = nullptr;
    HRESULT hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING, IInspectable **))SLOT(s->Map, 6))(s->Map, name, &found);
    if (FAILED(hr) || !found)
        return hr;
    hr = found->lpVtbl->QueryInterface(found, &IID_IPropertyValue, (void **)value);
    found->lpVtbl->Release(found);
    return hr;
}

HRESULT StoreRead(IInspectable *store, HSTRING *application, GUID *application_id, BOOLEAN *hidden)
{
    *application = nullptr;
    memset(application_id, 0, sizeof(*application_id));
    *hidden = FALSE;
    STORE *s = store_of(store);
    IInspectable *value = nullptr;
    HRESULT hr = lookup(s, g_properties[0].Name, &value);
    if (SUCCEEDED(hr) && value) {
        hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, HSTRING *))SLOT(value, 19))(value, application);
        release(value);
    }
    if (SUCCEEDED(hr) || hr == E_BOUNDS) {
        hr = lookup(s, g_properties[1].Name, &value);
        if (SUCCEEDED(hr) && value) {
            hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, GUID *))SLOT(value, 20))(value, application_id);
            release(value);
        }
    }
    if (SUCCEEDED(hr) || hr == E_BOUNDS) {
        hr = lookup(s, g_properties[2].Name, &value);
        if (SUCCEEDED(hr) && value) {
            hr = ((HRESULT(STDMETHODCALLTYPE *)(void *, BOOLEAN *))SLOT(value, 18))(value, hidden);
            release(value);
        }
    }
    if (FAILED(hr) && hr != E_BOUNDS) {
        char text[96];
        _snprintf(text, sizeof(text), "vault StoreRead hr=%08lx win32=%lu\n", (unsigned long)hr, GetLastError());
        OutputDebugStringA(text);
    }
    return hr == E_BOUNDS ? S_OK : hr;
}

/* ------------------------------------------------------------------ the factory */

static HRESULT STDMETHODCALLTYPE store_activate(void *This, IInspectable **out)
{
    *out = nullptr;
    return StoreNew(out);
}

static const void *const g_store_factory_vtbl[] = {VAULT_FACTORY_SLOTS, store_activate};

static const WRT_CLASS g_store_factory = {nullptr, 1, {&IID_IActivationFactory}, 0, VaultFactoryDestroy};

HRESULT StoreFactory(IActivationFactory **out)
{
    const void *vtables[] = {g_store_factory_vtbl};
    return VaultFactoryNew(&g_store_factory, vtables, out);
}
