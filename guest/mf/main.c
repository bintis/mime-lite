/*
 * mf.dll, only the capture device functions. cameras come from the host, see source.c. microphone lists are empty
 * because their endpoints have no media source on top of them.
 */
#include "camera.h"

/* the compiler references it from code using floating point, without a crt to define it. */
int _fltused = 0x9875;

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved)
{
    return TRUE;
}

static HRESULT source_type(IMFAttributes *attributes, BOOL *video)
{
    GUID type;
    HRESULT hr = attributes->lpVtbl->GetGUID(attributes, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, &type);
    if (FAILED(hr))
        return hr;
    if (IsEqualGUID(&type, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID))
        *video = TRUE;
    else if (IsEqualGUID(&type, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_AUDCAP_GUID))
        *video = FALSE;
    else
        return E_INVALIDARG;
    return S_OK;
}

static HRESULT activate_camera(PCWSTR link, IMFActivate **out)
{
    WCHAR name[128];
    HRESULT hr = CamFriendlyName(link, name, RTL_NUMBER_OF(name));
    if (FAILED(hr))
        return hr;
    IMFAttributes *attributes;
    hr = MFCreateAttributes(&attributes, 3);
    if (FAILED(hr))
        return hr;
    attributes->lpVtbl->SetGUID(attributes, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                                &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    attributes->lpVtbl->SetString(attributes, &MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, name);
    attributes->lpVtbl->SetString(attributes, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, link);
    hr = CamCreateActivate(attributes, out);
    attributes->lpVtbl->Release(attributes);
    return hr;
}

/*
 * one activation object per interface of the camera category. the category attribute selects another interface
 * class instead, such as sensor cameras, which are none here. microphones have no media source, so their list is
 * empty.
 */
HRESULT WINAPI MFEnumDeviceSources(IMFAttributes *attributes, IMFActivate ***sources, UINT32 *count)
{
    if (!attributes)
        return E_INVALIDARG;
    if (!sources || !count)
        return E_POINTER;
    BOOL video;
    HRESULT hr = source_type(attributes, &video);
    if (FAILED(hr))
        return hr;
    *sources = nullptr;
    *count = 0;
    if (!video)
        return S_OK;
    GUID category = KSCATEGORY_VIDEO_CAMERA;
    attributes->lpVtbl->GetGUID(attributes, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_CATEGORY, &category);
    WCHAR *paths = nullptr;
    hr = CamEnumeratePaths(&category, &paths);
    if (FAILED(hr) || !paths)
        return hr;
    UINT32 n = 0;
    for (WCHAR *p = paths; *p; p += lstrlenW(p) + 1)
        n++;
    IMFActivate **list = CoTaskMemAlloc(n * sizeof(*list));
    if (!list) {
        CamFree(paths);
        return E_OUTOFMEMORY;
    }
    UINT32 made = 0;
    for (WCHAR *p = paths; *p; p += lstrlenW(p) + 1)
        if (SUCCEEDED(activate_camera(p, &list[made])))
            made++;
    CamFree(paths);
    if (!made) {
        CoTaskMemFree(list);
        return S_OK;
    }
    *sources = list;
    *count = made;
    return S_OK;
}

/*
 * a camera needs its symbolic link, one that names no camera fails with the error of opening it. a microphone may
 * name its endpoint or a role for the default one, not both. the endpoint exists in mmdevapi but has no media source
 * here.
 */
HRESULT WINAPI MFCreateDeviceSource(IMFAttributes *attributes, IMFMediaSource **source)
{
    if (!attributes)
        return E_INVALIDARG;
    if (!source)
        return E_POINTER;
    *source = nullptr;
    BOOL video;
    HRESULT hr = source_type(attributes, &video);
    if (FAILED(hr))
        return hr;
    if (video)
        return CamCreateSource(attributes, source);
    return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

/* the activation object keeps a copy of the attributes and makes the source when asked. */
HRESULT WINAPI MFCreateDeviceSourceActivate(IMFAttributes *attributes, IMFActivate **activate)
{
    if (!attributes)
        return E_INVALIDARG;
    if (!activate)
        return E_POINTER;
    *activate = nullptr;
    BOOL video;
    HRESULT hr = source_type(attributes, &video);
    if (FAILED(hr))
        return hr;
    IMFAttributes *copy;
    UINT32 count = 0;
    attributes->lpVtbl->GetCount(attributes, &count);
    hr = MFCreateAttributes(&copy, count);
    if (SUCCEEDED(hr))
        hr = attributes->lpVtbl->CopyAllItems(attributes, copy);
    if (SUCCEEDED(hr))
        hr = CamCreateActivate(copy, activate);
    if (copy)
        copy->lpVtbl->Release(copy);
    return hr;
}

HRESULT WINAPI MFGetService(IUnknown *object, REFGUID service, REFIID riid, void **result)
{
    if (!object || !result)
        return E_POINTER;
    IMFGetService *get_service = nullptr;
    if (FAILED(object->lpVtbl->QueryInterface(object, &IID_IMFGetService, (void **)&get_service)))
        return MF_E_UNSUPPORTED_SERVICE;
    HRESULT hr = get_service->lpVtbl->GetService(get_service, service, riid, result);
    get_service->lpVtbl->Release(get_service);
    return hr;
}

/* objects without IMFShutdown need nothing. */
HRESULT WINAPI MFShutdownObject(IUnknown *object)
{
    if (!object)
        return S_OK;
    IMFShutdown *shutdown = nullptr;
    if (FAILED(object->lpVtbl->QueryInterface(object, &IID_IMFShutdown, (void **)&shutdown)))
        return S_OK;
    HRESULT hr = shutdown->lpVtbl->Shutdown(shutdown);
    shutdown->lpVtbl->Release(shutdown);
    return hr;
}

static HRESULT create_renderer_activate(IMFActivate **activate)
{
    if (!activate)
        return E_POINTER;
    *activate = nullptr;
    IMFAttributes *attrs = nullptr;
    HRESULT hr = MFCreateAttributes(&attrs, 0);
    if (FAILED(hr))
        return hr;
    hr = CamCreateRendererActivate(attrs, activate);
    attrs->lpVtbl->Release(attrs);
    return hr;
}

HRESULT WINAPI MFCreateAudioRendererActivate(IMFActivate **activate)
{
    return create_renderer_activate(activate);
}

HRESULT WINAPI MFCreateVideoRendererActivate(HWND hwnd, IMFActivate **activate)
{
    (void)hwnd;
    return create_renderer_activate(activate);
}

/* ------------------------------------------------------------------ topology node */

typedef struct TopologyNode {
    IMFTopologyNode iface;
    LONG refs;
    IMFAttributes *attributes;
    CRITICAL_SECTION lock;
    MF_TOPOLOGY_TYPE type;
    TOPOID id;
    IUnknown *object;
} TopologyNode;

static LONG g_next_topo_id = 1;

static HRESULT STDMETHODCALLTYPE node_query_interface(IMFTopologyNode *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMFAttributes) ||
        IsEqualIID(riid, &IID_IMFTopologyNode)) {
        *out = iface;
        iface->lpVtbl->AddRef(iface);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE node_add_ref(IMFTopologyNode *iface)
{
    return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, TopologyNode, iface)->refs);
}

static ULONG STDMETHODCALLTYPE node_release(IMFTopologyNode *iface)
{
    TopologyNode *n = CONTAINING_RECORD(iface, TopologyNode, iface);
    LONG refs = InterlockedDecrement(&n->refs);
    if (!refs) {
        if (n->object)
            n->object->lpVtbl->Release(n->object);
        n->attributes->lpVtbl->Release(n->attributes);
        DeleteCriticalSection(&n->lock);
        CamFree(n);
    }
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE node_set_object(IMFTopologyNode *iface, IUnknown *object)
{
    TopologyNode *n = CONTAINING_RECORD(iface, TopologyNode, iface);
    EnterCriticalSection(&n->lock);
    if (object)
        object->lpVtbl->AddRef(object);
    if (n->object)
        n->object->lpVtbl->Release(n->object);
    n->object = object;
    LeaveCriticalSection(&n->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE node_get_object(IMFTopologyNode *iface, IUnknown **object)
{
    if (!object)
        return E_POINTER;
    TopologyNode *n = CONTAINING_RECORD(iface, TopologyNode, iface);
    EnterCriticalSection(&n->lock);
    *object = n->object;
    if (*object)
        (*object)->lpVtbl->AddRef(*object);
    LeaveCriticalSection(&n->lock);
    return *object ? S_OK : E_FAIL;
}

static HRESULT STDMETHODCALLTYPE node_get_type(IMFTopologyNode *iface, MF_TOPOLOGY_TYPE *type)
{
    if (!type)
        return E_POINTER;
    *type = CONTAINING_RECORD(iface, TopologyNode, iface)->type;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE node_get_id(IMFTopologyNode *iface, TOPOID *id)
{
    if (!id)
        return E_POINTER;
    *id = CONTAINING_RECORD(iface, TopologyNode, iface)->id;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE node_set_id(IMFTopologyNode *iface, TOPOID id)
{
    CONTAINING_RECORD(iface, TopologyNode, iface)->id = id;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE node_get_input_count(IMFTopologyNode *iface, DWORD *count)
{
    if (!count)
        return E_POINTER;
    *count = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE node_get_output_count(IMFTopologyNode *iface, DWORD *count)
{
    if (!count)
        return E_POINTER;
    *count = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE node_connect_output(IMFTopologyNode *iface, DWORD output_index, IMFTopologyNode *node,
                                                     DWORD input_index)
{
    (void)output_index;
    (void)input_index;
    return node ? S_OK : E_POINTER;
}

static HRESULT STDMETHODCALLTYPE node_disconnect_output(IMFTopologyNode *iface, DWORD index)
{
    (void)index;
    return MF_E_INVALIDINDEX;
}

static HRESULT STDMETHODCALLTYPE node_get_input(IMFTopologyNode *iface, DWORD input_index, IMFTopologyNode **node,
                                                DWORD *output_index)
{
    (void)input_index;
    if (node)
        *node = nullptr;
    if (output_index)
        *output_index = 0;
    return MF_E_INVALIDINDEX;
}

static HRESULT STDMETHODCALLTYPE node_get_output(IMFTopologyNode *iface, DWORD output_index, IMFTopologyNode **node,
                                                 DWORD *input_index)
{
    (void)output_index;
    if (node)
        *node = nullptr;
    if (input_index)
        *input_index = 0;
    return MF_E_INVALIDINDEX;
}

static HRESULT STDMETHODCALLTYPE node_set_pref_type(IMFTopologyNode *iface, DWORD index, IMFMediaType *type)
{
    (void)index;
    (void)type;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE node_get_pref_type(IMFTopologyNode *iface, DWORD index, IMFMediaType **type)
{
    (void)index;
    if (type)
        *type = nullptr;
    return MF_E_NOT_FOUND;
}

static HRESULT STDMETHODCALLTYPE node_clone_from(IMFTopologyNode *iface, IMFTopologyNode *node)
{
    return node ? E_NOTIMPL : E_POINTER;
}

static const IMFTopologyNodeVtbl TOPOLOGY_NODE_VTBL = {
    node_query_interface,
    node_add_ref,
    node_release,
    MF_WRAP_ATTRIBUTES_METHODS,
    node_set_object,
    node_get_object,
    node_get_type,
    node_get_id,
    node_set_id,
    node_get_input_count,
    node_get_output_count,
    node_connect_output,
    node_disconnect_output,
    node_get_input,
    node_get_output,
    node_set_pref_type,
    node_get_pref_type,
    node_set_pref_type,
    node_get_pref_type,
    node_clone_from,
};

HRESULT WINAPI MFCreateTopologyNode(MF_TOPOLOGY_TYPE node_type, IMFTopologyNode **node)
{
    if (!node)
        return E_POINTER;
    *node = nullptr;
    if (node_type > MF_TOPOLOGY_TEE_NODE)
        return E_INVALIDARG;
    IMFAttributes *attrs = nullptr;
    HRESULT hr = MFCreateAttributes(&attrs, 0);
    if (FAILED(hr))
        return hr;
    TopologyNode *n = CamAlloc(sizeof(*n));
    if (!n) {
        attrs->lpVtbl->Release(attrs);
        return E_OUTOFMEMORY;
    }
    n->iface.lpVtbl = &TOPOLOGY_NODE_VTBL;
    n->refs = 1;
    n->attributes = attrs;
    InitializeCriticalSection(&n->lock);
    n->type = node_type;
    n->id = (TOPOID)InterlockedIncrement(&g_next_topo_id);
    n->object = nullptr;
    *node = &n->iface;
    return S_OK;
}

/* ------------------------------------------------------------------ topology */

typedef struct Topology {
    IMFTopology iface;
    LONG refs;
    IMFAttributes *attributes;
    CRITICAL_SECTION lock;
    TOPOID id;
    IMFCollection *nodes;
} Topology;

static HRESULT STDMETHODCALLTYPE topo_query_interface(IMFTopology *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMFAttributes) ||
        IsEqualIID(riid, &IID_IMFTopology)) {
        *out = iface;
        iface->lpVtbl->AddRef(iface);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE topo_add_ref(IMFTopology *iface)
{
    return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, Topology, iface)->refs);
}

static ULONG STDMETHODCALLTYPE topo_release(IMFTopology *iface)
{
    Topology *t = CONTAINING_RECORD(iface, Topology, iface);
    LONG refs = InterlockedDecrement(&t->refs);
    if (!refs) {
        t->nodes->lpVtbl->Release(t->nodes);
        t->attributes->lpVtbl->Release(t->attributes);
        DeleteCriticalSection(&t->lock);
        CamFree(t);
    }
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE topo_get_id(IMFTopology *iface, TOPOID *id)
{
    if (!id)
        return E_POINTER;
    *id = CONTAINING_RECORD(iface, Topology, iface)->id;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE topo_add_node(IMFTopology *iface, IMFTopologyNode *node)
{
    if (!node)
        return E_POINTER;
    Topology *t = CONTAINING_RECORD(iface, Topology, iface);
    EnterCriticalSection(&t->lock);
    HRESULT hr = t->nodes->lpVtbl->AddElement(t->nodes, (IUnknown *)node);
    LeaveCriticalSection(&t->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE topo_remove_node(IMFTopology *iface, IMFTopologyNode *node)
{
    if (!node)
        return E_POINTER;
    Topology *t = CONTAINING_RECORD(iface, Topology, iface);
    EnterCriticalSection(&t->lock);
    DWORD count = 0;
    t->nodes->lpVtbl->GetElementCount(t->nodes, &count);
    HRESULT hr = E_INVALIDARG;
    for (DWORD i = 0; i < count; i++) {
        IUnknown *el = nullptr;
        if (SUCCEEDED(t->nodes->lpVtbl->GetElement(t->nodes, i, &el)) && el) {
            BOOL match = (el == (IUnknown *)node);
            el->lpVtbl->Release(el);
            if (match) {
                hr = t->nodes->lpVtbl->RemoveElement(t->nodes, i, &el);
                if (SUCCEEDED(hr) && el)
                    el->lpVtbl->Release(el);
                break;
            }
        }
    }
    LeaveCriticalSection(&t->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE topo_get_node_count(IMFTopology *iface, WORD *nodes)
{
    if (!nodes)
        return E_POINTER;
    Topology *t = CONTAINING_RECORD(iface, Topology, iface);
    DWORD count = 0;
    EnterCriticalSection(&t->lock);
    t->nodes->lpVtbl->GetElementCount(t->nodes, &count);
    LeaveCriticalSection(&t->lock);
    *nodes = (WORD)count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE topo_get_node(IMFTopology *iface, WORD index, IMFTopologyNode **node)
{
    if (!node)
        return E_POINTER;
    *node = nullptr;
    Topology *t = CONTAINING_RECORD(iface, Topology, iface);
    EnterCriticalSection(&t->lock);
    IUnknown *el = nullptr;
    HRESULT hr = t->nodes->lpVtbl->GetElement(t->nodes, index, &el);
    LeaveCriticalSection(&t->lock);
    if (SUCCEEDED(hr) && el) {
        hr = el->lpVtbl->QueryInterface(el, &IID_IMFTopologyNode, (void **)node);
        el->lpVtbl->Release(el);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE topo_clear(IMFTopology *iface)
{
    Topology *t = CONTAINING_RECORD(iface, Topology, iface);
    EnterCriticalSection(&t->lock);
    HRESULT hr = t->nodes->lpVtbl->RemoveAllElements(t->nodes);
    LeaveCriticalSection(&t->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE topo_clone_from(IMFTopology *iface, IMFTopology *topology)
{
    return topology ? E_NOTIMPL : E_POINTER;
}

static HRESULT STDMETHODCALLTYPE topo_get_node_by_id(IMFTopology *iface, TOPOID id, IMFTopologyNode **node)
{
    if (!node)
        return E_POINTER;
    *node = nullptr;
    Topology *t = CONTAINING_RECORD(iface, Topology, iface);
    EnterCriticalSection(&t->lock);
    DWORD count = 0;
    t->nodes->lpVtbl->GetElementCount(t->nodes, &count);
    HRESULT hr = MF_E_NOT_FOUND;
    for (DWORD i = 0; i < count; i++) {
        IUnknown *el = nullptr;
        if (SUCCEEDED(t->nodes->lpVtbl->GetElement(t->nodes, i, &el)) && el) {
            IMFTopologyNode *cand = nullptr;
            if (SUCCEEDED(el->lpVtbl->QueryInterface(el, &IID_IMFTopologyNode, (void **)&cand)) && cand) {
                TOPOID cand_id = 0;
                if (SUCCEEDED(cand->lpVtbl->GetTopoNodeID(cand, &cand_id)) && cand_id == id) {
                    *node = cand;
                    el->lpVtbl->Release(el);
                    hr = S_OK;
                    break;
                }
                cand->lpVtbl->Release(cand);
            }
            el->lpVtbl->Release(el);
        }
    }
    LeaveCriticalSection(&t->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE topo_get_nodes_by_type(IMFTopology *iface, MF_TOPOLOGY_TYPE want,
                                                        IMFCollection **collection)
{
    if (!collection)
        return E_POINTER;
    *collection = nullptr;
    IMFCollection *col = nullptr;
    HRESULT hr = MFCreateCollection(&col);
    if (FAILED(hr))
        return hr;
    Topology *t = CONTAINING_RECORD(iface, Topology, iface);
    EnterCriticalSection(&t->lock);
    DWORD count = 0;
    t->nodes->lpVtbl->GetElementCount(t->nodes, &count);
    for (DWORD i = 0; i < count; i++) {
        IUnknown *el = nullptr;
        if (SUCCEEDED(t->nodes->lpVtbl->GetElement(t->nodes, i, &el)) && el) {
            IMFTopologyNode *cand = nullptr;
            if (SUCCEEDED(el->lpVtbl->QueryInterface(el, &IID_IMFTopologyNode, (void **)&cand)) && cand) {
                MF_TOPOLOGY_TYPE type = MF_TOPOLOGY_MAX;
                if (SUCCEEDED(cand->lpVtbl->GetNodeType(cand, &type)) && type == want)
                    col->lpVtbl->AddElement(col, el);
                cand->lpVtbl->Release(cand);
            }
            el->lpVtbl->Release(el);
        }
    }
    LeaveCriticalSection(&t->lock);
    *collection = col;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE topo_get_source_nodes(IMFTopology *iface, IMFCollection **collection)
{
    return topo_get_nodes_by_type(iface, MF_TOPOLOGY_SOURCESTREAM_NODE, collection);
}

static HRESULT STDMETHODCALLTYPE topo_get_output_nodes(IMFTopology *iface, IMFCollection **collection)
{
    return topo_get_nodes_by_type(iface, MF_TOPOLOGY_OUTPUT_NODE, collection);
}

static const IMFTopologyVtbl TOPOLOGY_VTBL = {
    topo_query_interface,
    topo_add_ref,
    topo_release,
    MF_WRAP_ATTRIBUTES_METHODS,
    topo_get_id,
    topo_add_node,
    topo_remove_node,
    topo_get_node_count,
    topo_get_node,
    topo_clear,
    topo_clone_from,
    topo_get_node_by_id,
    topo_get_source_nodes,
    topo_get_output_nodes,
};

HRESULT WINAPI MFCreateTopology(IMFTopology **topology)
{
    if (!topology)
        return E_POINTER;
    *topology = nullptr;
    IMFAttributes *attrs = nullptr;
    HRESULT hr = MFCreateAttributes(&attrs, 0);
    if (FAILED(hr))
        return hr;
    IMFCollection *nodes = nullptr;
    hr = MFCreateCollection(&nodes);
    if (FAILED(hr)) {
        attrs->lpVtbl->Release(attrs);
        return hr;
    }
    Topology *t = CamAlloc(sizeof(*t));
    if (!t) {
        nodes->lpVtbl->Release(nodes);
        attrs->lpVtbl->Release(attrs);
        return E_OUTOFMEMORY;
    }
    t->iface.lpVtbl = &TOPOLOGY_VTBL;
    t->refs = 1;
    t->attributes = attrs;
    InitializeCriticalSection(&t->lock);
    t->id = (TOPOID)InterlockedIncrement(&g_next_topo_id);
    t->nodes = nodes;
    *topology = &t->iface;
    return S_OK;
}

/* ------------------------------------------------------------------ media session */

typedef struct MediaSession {
    IMFMediaSession iface;
    LONG refs;
    CRITICAL_SECTION lock;
    IMFMediaEventQueue *events;
    IMFTopology *topology;
    BOOL shutdown;
} MediaSession;

static HRESULT STDMETHODCALLTYPE session_query_interface(IMFMediaSession *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMFMediaEventGenerator) ||
        IsEqualIID(riid, &IID_IMFMediaSession)) {
        *out = iface;
        iface->lpVtbl->AddRef(iface);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE session_add_ref(IMFMediaSession *iface)
{
    return (ULONG)InterlockedIncrement(&CONTAINING_RECORD(iface, MediaSession, iface)->refs);
}

static ULONG STDMETHODCALLTYPE session_release(IMFMediaSession *iface)
{
    MediaSession *s = CONTAINING_RECORD(iface, MediaSession, iface);
    LONG refs = InterlockedDecrement(&s->refs);
    if (!refs) {
        if (s->topology)
            s->topology->lpVtbl->Release(s->topology);
        s->events->lpVtbl->Shutdown(s->events);
        s->events->lpVtbl->Release(s->events);
        DeleteCriticalSection(&s->lock);
        CamFree(s);
    }
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE session_get_event(IMFMediaSession *iface, DWORD flags, IMFMediaEvent **event)
{
    MediaSession *s = CONTAINING_RECORD(iface, MediaSession, iface);
    return s->events->lpVtbl->GetEvent(s->events, flags, event);
}

static HRESULT STDMETHODCALLTYPE session_begin_get_event(IMFMediaSession *iface, IMFAsyncCallback *callback,
                                                         IUnknown *state)
{
    MediaSession *s = CONTAINING_RECORD(iface, MediaSession, iface);
    return s->events->lpVtbl->BeginGetEvent(s->events, callback, state);
}

static HRESULT STDMETHODCALLTYPE session_end_get_event(IMFMediaSession *iface, IMFAsyncResult *result,
                                                       IMFMediaEvent **event)
{
    MediaSession *s = CONTAINING_RECORD(iface, MediaSession, iface);
    return s->events->lpVtbl->EndGetEvent(s->events, result, event);
}

static HRESULT STDMETHODCALLTYPE session_queue_event(IMFMediaSession *iface, MediaEventType type, REFGUID extended,
                                                     HRESULT status, const PROPVARIANT *value)
{
    MediaSession *s = CONTAINING_RECORD(iface, MediaSession, iface);
    return s->events->lpVtbl->QueueEventParamVar(s->events, type, extended, status, value);
}

static HRESULT STDMETHODCALLTYPE session_set_topology(IMFMediaSession *iface, DWORD flags, IMFTopology *topology)
{
    (void)flags;
    MediaSession *s = CONTAINING_RECORD(iface, MediaSession, iface);
    EnterCriticalSection(&s->lock);
    if (s->shutdown) {
        LeaveCriticalSection(&s->lock);
        return MF_E_SHUTDOWN;
    }
    if (topology)
        topology->lpVtbl->AddRef(topology);
    if (s->topology)
        s->topology->lpVtbl->Release(s->topology);
    s->topology = topology;
    LeaveCriticalSection(&s->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE session_clear_topologies(IMFMediaSession *iface)
{
    MediaSession *s = CONTAINING_RECORD(iface, MediaSession, iface);
    EnterCriticalSection(&s->lock);
    if (s->shutdown) {
        LeaveCriticalSection(&s->lock);
        return MF_E_SHUTDOWN;
    }
    if (s->topology) {
        s->topology->lpVtbl->Release(s->topology);
        s->topology = nullptr;
    }
    LeaveCriticalSection(&s->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE session_start(IMFMediaSession *iface, const GUID *format, const PROPVARIANT *start)
{
    (void)format;
    (void)start;
    MediaSession *s = CONTAINING_RECORD(iface, MediaSession, iface);
    return s->shutdown ? MF_E_SHUTDOWN : E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE session_pause(IMFMediaSession *iface)
{
    MediaSession *s = CONTAINING_RECORD(iface, MediaSession, iface);
    return s->shutdown ? MF_E_SHUTDOWN : E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE session_stop(IMFMediaSession *iface)
{
    MediaSession *s = CONTAINING_RECORD(iface, MediaSession, iface);
    return s->shutdown ? MF_E_SHUTDOWN : S_OK;
}

static HRESULT STDMETHODCALLTYPE session_close(IMFMediaSession *iface)
{
    MediaSession *s = CONTAINING_RECORD(iface, MediaSession, iface);
    return s->shutdown ? MF_E_SHUTDOWN : S_OK;
}

static HRESULT STDMETHODCALLTYPE session_shutdown(IMFMediaSession *iface)
{
    MediaSession *s = CONTAINING_RECORD(iface, MediaSession, iface);
    EnterCriticalSection(&s->lock);
    s->shutdown = TRUE;
    IMFTopology *topo = s->topology;
    s->topology = nullptr;
    LeaveCriticalSection(&s->lock);
    if (topo)
        topo->lpVtbl->Release(topo);
    return s->events->lpVtbl->Shutdown(s->events);
}

static HRESULT STDMETHODCALLTYPE session_get_clock(IMFMediaSession *iface, IMFClock **clock)
{
    if (!clock)
        return E_POINTER;
    *clock = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE session_get_caps(IMFMediaSession *iface, DWORD *caps)
{
    if (!caps)
        return E_POINTER;
    MediaSession *s = CONTAINING_RECORD(iface, MediaSession, iface);
    if (s->shutdown)
        return MF_E_SHUTDOWN;
    *caps = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE session_get_full_topology(IMFMediaSession *iface, DWORD flags, TOPOID id,
                                                             IMFTopology **topology)
{
    (void)flags;
    (void)id;
    if (!topology)
        return E_POINTER;
    *topology = nullptr;
    return MF_E_NOT_FOUND;
}

static const IMFMediaSessionVtbl MEDIA_SESSION_VTBL = {
    session_query_interface,
    session_add_ref,
    session_release,
    session_get_event,
    session_begin_get_event,
    session_end_get_event,
    session_queue_event,
    session_set_topology,
    session_clear_topologies,
    session_start,
    session_pause,
    session_stop,
    session_close,
    session_shutdown,
    session_get_clock,
    session_get_caps,
    session_get_full_topology,
};

HRESULT WINAPI MFCreateMediaSession(IMFAttributes *config, IMFMediaSession **session)
{
    (void)config;
    if (!session)
        return E_POINTER;
    *session = nullptr;
    IMFMediaEventQueue *events = nullptr;
    HRESULT hr = MFCreateEventQueue(&events);
    if (FAILED(hr))
        return hr;
    MediaSession *s = CamAlloc(sizeof(*s));
    if (!s) {
        events->lpVtbl->Release(events);
        return E_OUTOFMEMORY;
    }
    s->iface.lpVtbl = &MEDIA_SESSION_VTBL;
    s->refs = 1;
    InitializeCriticalSection(&s->lock);
    s->events = events;
    s->topology = nullptr;
    s->shutdown = FALSE;
    *session = &s->iface;
    return S_OK;
}
