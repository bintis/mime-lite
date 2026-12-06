/*
 * the proxy and stub of the windows runtime interfaces an out of process activation carries: IActivationFactory and
 * IInspectable. windows' combase has its own marshaler for them; mime keeps the runtime objects in combase and the
 * object rpc in ole32, so their wire form lives here. the methods with an object result marshal it through the same
 * object rpc with IID_IInspectable, and the class name crosses as the characters of its HSTRING.
 */
#include "orpc.h"
#include <mime/win32/roapi.h>

#define WINRT_INVALID_DATAPACKET ((HRESULT)0x80010009L)

typedef struct WINRT_PROXY {
    IRpcProxyBuffer Buffer;
    IActivationFactory Interface;
    LONG Refs;
    IUnknown *Outer;
    BOOL Factory;
    IID Iid;
    IRpcChannelBuffer *Channel;
} WINRT_PROXY;

typedef struct WINRT_STUB {
    IRpcStubBuffer Stub;
    LONG Refs;
    IID Iid;
    IUnknown *Server;
} WINRT_STUB;

static WINRT_PROXY *proxy_of(IActivationFactory *interface)
{
    return (WINRT_PROXY *)((BYTE *)interface - offsetof(WINRT_PROXY, Interface));
}

/* combase owns HSTRING; ole32 only carries its characters. */
static HMODULE string_module(void)
{
    HMODULE module = GetModuleHandleW(L"combase.dll");
    return module ? module : LoadLibraryW(L"combase.dll");
}

static HRESULT create_hstring(const WCHAR *text, UINT32 chars, HSTRING *string)
{
    typedef HRESULT(WINAPI * CREATE)(LPCWSTR, UINT32, HSTRING *);
    HMODULE module = string_module();
    CREATE create = module ? (CREATE)(void *)GetProcAddress(module, "WindowsCreateString") : nullptr;
    return create ? create(text, chars, string) : E_NOTIMPL;
}

static const WCHAR *hstring_text(HSTRING string, UINT32 *chars)
{
    typedef LPCWSTR(WINAPI * RAW)(HSTRING, UINT32 *);
    HMODULE module = string_module();
    RAW raw = module ? (RAW)(void *)GetProcAddress(module, "WindowsGetStringRawBuffer") : nullptr;
    if (!raw) {
        if (chars)
            *chars = 0;
        return L"";
    }
    return raw(string, chars);
}

static void delete_hstring(HSTRING string)
{
    typedef HRESULT(WINAPI * REMOVE_STRING)(HSTRING);
    HMODULE module = string_module();
    REMOVE_STRING remove = module ? (REMOVE_STRING)(void *)GetProcAddress(module, "WindowsDeleteString") : nullptr;
    if (remove)
        remove(string);
}

static HRESULT proxy_call(WINRT_PROXY *proxy, ULONG method, const void *data, ULONG size, RPCOLEMESSAGE *message)
{
    memset(message, 0, sizeof(*message));
    message->iMethod = method;
    message->cbBuffer = size;
    HRESULT hr = proxy->Channel->lpVtbl->GetBuffer(proxy->Channel, message, &proxy->Iid);
    if (FAILED(hr))
        return hr;
    if (size)
        memcpy(message->pvBuffer, data, size);
    ULONG status = 0;
    hr = proxy->Channel->lpVtbl->SendReceive(proxy->Channel, message, &status);
    if (FAILED(hr)) {
        proxy->Channel->lpVtbl->FreeBuffer(proxy->Channel, message);
        return hr;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE proxy_query(IActivationFactory *This, REFIID riid, void **object)
{
    WINRT_PROXY *proxy = proxy_of(This);
    if (!object)
        return E_POINTER;
    return proxy->Outer->lpVtbl->QueryInterface(proxy->Outer, riid, object);
}

static ULONG STDMETHODCALLTYPE proxy_add_ref(IActivationFactory *This)
{
    WINRT_PROXY *proxy = proxy_of(This);
    return proxy->Outer->lpVtbl->AddRef(proxy->Outer);
}

static ULONG STDMETHODCALLTYPE proxy_release(IActivationFactory *This)
{
    WINRT_PROXY *proxy = proxy_of(This);
    return proxy->Outer->lpVtbl->Release(proxy->Outer);
}

static ULONG proxy_buffer_release(WINRT_PROXY *proxy)
{
    LONG refs = InterlockedDecrement(&proxy->Refs);
    if (!refs) {
        if (proxy->Channel)
            proxy->Channel->lpVtbl->Release(proxy->Channel);
        HeapFree(GetProcessHeap(), 0, proxy);
    }
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE proxy_get_iids(IActivationFactory *This, ULONG *count, IID **iids)
{
    if (!count || !iids)
        return E_POINTER;
    *count = 0;
    *iids = nullptr;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE proxy_get_class_name(IActivationFactory *This, HSTRING *name)
{
    if (!name)
        return E_POINTER;
    *name = nullptr;
    RPCOLEMESSAGE message;
    WINRT_PROXY *proxy = proxy_of(This);
    HRESULT hr = proxy_call(proxy, 4, nullptr, 0, &message);
    if (FAILED(hr))
        return hr;
    if (message.cbBuffer < sizeof(ULONG)) {
        hr = WINRT_INVALID_DATAPACKET;
    } else {
        ULONG bytes;
        memcpy(&bytes, message.pvBuffer, sizeof(bytes));
        if (bytes > message.cbBuffer - sizeof(bytes) || bytes % sizeof(WCHAR)) {
            hr = WINRT_INVALID_DATAPACKET;
        } else {
            hr = create_hstring((const WCHAR *)((const BYTE *)message.pvBuffer + sizeof(bytes)), bytes / sizeof(WCHAR),
                                name);
        }
    }
    proxy->Channel->lpVtbl->FreeBuffer(proxy->Channel, &message);
    return hr;
}

static HRESULT STDMETHODCALLTYPE proxy_get_trust(IActivationFactory *This, TrustLevel *level)
{
    if (!level)
        return E_POINTER;
    RPCOLEMESSAGE message;
    WINRT_PROXY *proxy = proxy_of(This);
    HRESULT hr = proxy_call(proxy, 5, nullptr, 0, &message);
    if (FAILED(hr))
        return hr;
    if (message.cbBuffer < sizeof(ULONG))
        hr = WINRT_INVALID_DATAPACKET;
    else
        memcpy(level, message.pvBuffer, sizeof(ULONG));
    proxy->Channel->lpVtbl->FreeBuffer(proxy->Channel, &message);
    return hr;
}

static HRESULT STDMETHODCALLTYPE proxy_activate(IActivationFactory *This, IInspectable **instance)
{
    if (!instance)
        return E_POINTER;
    *instance = nullptr;
    RPCOLEMESSAGE message;
    WINRT_PROXY *proxy = proxy_of(This);
    HRESULT hr = proxy_call(proxy, 6, nullptr, 0, &message);
    if (FAILED(hr))
        return hr;
    if (message.cbBuffer < sizeof(ULONG)) {
        hr = WINRT_INVALID_DATAPACKET;
    } else {
        ULONG size;
        memcpy(&size, message.pvBuffer, sizeof(size));
        if (!size || size > message.cbBuffer - sizeof(size)) {
            hr = WINRT_INVALID_DATAPACKET;
        } else {
            IStream *stream = nullptr;
            hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
            if (SUCCEEDED(hr)) {
                ULONG written;
                LARGE_INTEGER zero = {};
                hr = stream->lpVtbl->Write(stream, (const BYTE *)message.pvBuffer + sizeof(size), size, &written);
                if (SUCCEEDED(hr) && written == size)
                    hr = stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr);
                if (SUCCEEDED(hr))
                    hr = CoUnmarshalInterface(stream, &IID_IInspectable, (void **)instance);
                stream->lpVtbl->Release(stream);
            }
        }
    }
    proxy->Channel->lpVtbl->FreeBuffer(proxy->Channel, &message);
    return hr;
}

static const IActivationFactoryVtbl g_proxy_vtbl = {
    proxy_query,       proxy_add_ref,      proxy_release,    proxy_get_iids,
    proxy_get_class_name, proxy_get_trust, proxy_activate,
};

static HRESULT STDMETHODCALLTYPE buffer_query(IRpcProxyBuffer *This, REFIID riid, void **object)
{
    WINRT_PROXY *proxy = (WINRT_PROXY *)This;
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IRpcProxyBuffer)) {
        *object = This;
        InterlockedIncrement(&proxy->Refs);
    } else if (IsEqualIID(riid, &proxy->Iid)) {
        *object = &proxy->Interface;
        proxy->Interface.lpVtbl->AddRef(&proxy->Interface);
    } else {
        return E_NOINTERFACE;
    }
    return S_OK;
}

static ULONG STDMETHODCALLTYPE buffer_add_ref(IRpcProxyBuffer *This)
{
    return (ULONG)InterlockedIncrement(&((WINRT_PROXY *)This)->Refs);
}

static ULONG STDMETHODCALLTYPE buffer_release(IRpcProxyBuffer *This)
{
    return proxy_buffer_release((WINRT_PROXY *)This);
}

static HRESULT STDMETHODCALLTYPE buffer_connect(IRpcProxyBuffer *This, IRpcChannelBuffer *channel)
{
    WINRT_PROXY *proxy = (WINRT_PROXY *)This;
    if (!channel)
        return E_POINTER;
    if (proxy->Channel)
        proxy->Channel->lpVtbl->Release(proxy->Channel);
    channel->lpVtbl->AddRef(channel);
    proxy->Channel = channel;
    return S_OK;
}

static void STDMETHODCALLTYPE buffer_disconnect(IRpcProxyBuffer *This)
{
    WINRT_PROXY *proxy = (WINRT_PROXY *)This;
    if (proxy->Channel) {
        proxy->Channel->lpVtbl->Release(proxy->Channel);
        proxy->Channel = nullptr;
    }
}

static const IRpcProxyBufferVtbl g_buffer_vtbl = {
    buffer_query, buffer_add_ref, buffer_release, buffer_connect, buffer_disconnect,
};

static HRESULT stub_reply(WINRT_STUB *stub, RPCOLEMESSAGE *message, IRpcChannelBuffer *channel, const void *data,
                          ULONG size)
{
    message->cbBuffer = size;
    HRESULT hr = channel->lpVtbl->GetBuffer(channel, message, &stub->Iid);
    if (SUCCEEDED(hr) && size)
        memcpy(message->pvBuffer, data, size);
    message->cbBuffer = size;
    return hr;
}

static HRESULT STDMETHODCALLTYPE stub_invoke(IRpcStubBuffer *This, RPCOLEMESSAGE *message,
                                             IRpcChannelBuffer *channel)
{
    WINRT_STUB *stub = (WINRT_STUB *)This;
    if (!stub->Server)
        return RPC_E_INVALID_OBJECT_HR;
    switch (message->iMethod) {
    case 3: {
        ULONG count = 0;
        return stub_reply(stub, message, channel, &count, sizeof(count));
    }
    case 4: {
        HSTRING name = nullptr;
        HRESULT hr = ((IInspectable *)stub->Server)->lpVtbl->GetRuntimeClassName((IInspectable *)stub->Server, &name);
        if (FAILED(hr))
            return hr;
        UINT32 chars = 0;
        const WCHAR *text = name ? hstring_text(name, &chars) : L"";
        ULONG bytes = (ULONG)chars * sizeof(WCHAR);
        BYTE *reply = HeapAlloc(GetProcessHeap(), 0, sizeof(ULONG) + bytes);
        if (!reply) {
            if (name)
                delete_hstring(name);
            return E_OUTOFMEMORY;
        }
        memcpy(reply, &bytes, sizeof(bytes));
        if (bytes)
            memcpy(reply + sizeof(bytes), text, bytes);
        hr = stub_reply(stub, message, channel, reply, sizeof(ULONG) + bytes);
        HeapFree(GetProcessHeap(), 0, reply);
        if (name)
            delete_hstring(name);
        return hr;
    }
    case 5: {
        TrustLevel level = BaseTrust;
        HRESULT hr = ((IInspectable *)stub->Server)->lpVtbl->GetTrustLevel((IInspectable *)stub->Server, &level);
        if (FAILED(hr))
            return hr;
        ULONG value = (ULONG)level;
        return stub_reply(stub, message, channel, &value, sizeof(value));
    }
    case 6: {
        IInspectable *instance = nullptr;
        HRESULT hr = ((IActivationFactory *)stub->Server)
                         ->lpVtbl->ActivateInstance((IActivationFactory *)stub->Server, &instance);
        if (FAILED(hr))
            return hr;
        if (!instance)
            return E_POINTER;
        IStream *stream = nullptr;
        hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
        if (SUCCEEDED(hr)) {
            hr = CoMarshalInterface(stream, &IID_IInspectable, (IUnknown *)instance, MSHCTX_LOCAL, nullptr,
                                    MSHLFLAGS_NORMAL);
            if (SUCCEEDED(hr)) {
                LARGE_INTEGER zero = {};
                ULARGE_INTEGER end;
                hr = stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_CUR, &end);
                if (SUCCEEDED(hr) && end.QuadPart && end.QuadPart <= 0x7FFFFFFF) {
                    ULONG size = (ULONG)end.QuadPart;
                    BYTE *reply = HeapAlloc(GetProcessHeap(), 0, sizeof(ULONG) + size);
                    if (!reply) {
                        hr = E_OUTOFMEMORY;
                    } else {
                        hr = stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr);
                        ULONG read = 0;
                        if (SUCCEEDED(hr))
                            hr = stream->lpVtbl->Read(stream, reply + sizeof(ULONG), size, &read);
                        if (SUCCEEDED(hr) && read == size) {
                            memcpy(reply, &size, sizeof(size));
                            hr = stub_reply(stub, message, channel, reply, sizeof(ULONG) + size);
                        } else if (SUCCEEDED(hr)) {
                            hr = STG_E_READFAULT;
                        }
                        HeapFree(GetProcessHeap(), 0, reply);
                    }
                } else if (SUCCEEDED(hr)) {
                    hr = E_FAIL;
                }
            }
            stream->lpVtbl->Release(stream);
        }
        instance->lpVtbl->Release(instance);
        return hr;
    }
    default:
        return RPC_E_INVALIDMETHOD_HR;
    }
}

static HRESULT STDMETHODCALLTYPE stub_query(IRpcStubBuffer *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IRpcStubBuffer)) {
        *object = This;
        InterlockedIncrement(&((WINRT_STUB *)This)->Refs);
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE stub_add_ref(IRpcStubBuffer *This)
{
    return (ULONG)InterlockedIncrement(&((WINRT_STUB *)This)->Refs);
}

static ULONG STDMETHODCALLTYPE stub_release(IRpcStubBuffer *This)
{
    WINRT_STUB *stub = (WINRT_STUB *)This;
    LONG refs = InterlockedDecrement(&stub->Refs);
    if (!refs) {
        if (stub->Server)
            stub->Server->lpVtbl->Release(stub->Server);
        HeapFree(GetProcessHeap(), 0, stub);
    }
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE stub_connect(IRpcStubBuffer *This, IUnknown *server)
{
    WINRT_STUB *stub = (WINRT_STUB *)This;
    if (!server)
        return E_POINTER;
    if (stub->Server)
        stub->Server->lpVtbl->Release(stub->Server);
    server->lpVtbl->AddRef(server);
    stub->Server = server;
    return S_OK;
}

static void STDMETHODCALLTYPE stub_disconnect(IRpcStubBuffer *This)
{
    WINRT_STUB *stub = (WINRT_STUB *)This;
    if (stub->Server) {
        stub->Server->lpVtbl->Release(stub->Server);
        stub->Server = nullptr;
    }
}

static IRpcStubBuffer *STDMETHODCALLTYPE stub_supported(IRpcStubBuffer *This, REFIID riid)
{
    WINRT_STUB *stub = (WINRT_STUB *)This;
    if (!IsEqualIID(riid, &stub->Iid))
        return nullptr;
    stub->Stub.lpVtbl->AddRef(&stub->Stub);
    return &stub->Stub;
}

static ULONG STDMETHODCALLTYPE stub_count(IRpcStubBuffer *This)
{
    return (ULONG)((WINRT_STUB *)This)->Refs;
}

static HRESULT STDMETHODCALLTYPE stub_debug_query(IRpcStubBuffer *This, void **object)
{
    return E_NOTIMPL;
}

static void STDMETHODCALLTYPE stub_debug_release(IRpcStubBuffer *This, void *object)
{
}

static const IRpcStubBufferVtbl g_stub_vtbl = {
    stub_query,        stub_add_ref,      stub_release,        stub_connect,
    stub_disconnect,   stub_invoke,       stub_supported,      stub_count,
    stub_debug_query,  stub_debug_release,
};

static HRESULT STDMETHODCALLTYPE ps_query(IPSFactoryBuffer *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IPSFactoryBuffer)) {
        *object = This;
        return S_OK;
    }
    *object = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE ps_add_ref(IPSFactoryBuffer *This)
{
    return 2;
}

static ULONG STDMETHODCALLTYPE ps_release(IPSFactoryBuffer *This)
{
    return 1;
}

static HRESULT STDMETHODCALLTYPE ps_create_proxy(IPSFactoryBuffer *This, IUnknown *outer, REFIID riid,
                                                 IRpcProxyBuffer **proxy, void **object)
{
    if (!proxy || !object)
        return E_POINTER;
    *proxy = nullptr;
    *object = nullptr;
    if (!IsEqualIID(riid, &IID_IActivationFactory) && !IsEqualIID(riid, &IID_IInspectable))
        return E_NOINTERFACE;
    WINRT_PROXY *made = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*made));
    if (!made)
        return E_OUTOFMEMORY;
    made->Buffer.lpVtbl = &g_buffer_vtbl;
    made->Interface.lpVtbl = &g_proxy_vtbl;
    made->Refs = 1;
    made->Outer = outer ? outer : (IUnknown *)&made->Buffer;
    made->Factory = IsEqualIID(riid, &IID_IActivationFactory);
    made->Iid = *riid;
    *proxy = &made->Buffer;
    *object = &made->Interface;
    made->Interface.lpVtbl->AddRef(&made->Interface);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE ps_create_stub(IPSFactoryBuffer *This, REFIID riid, IUnknown *server,
                                                IRpcStubBuffer **stub)
{
    if (!stub)
        return E_POINTER;
    *stub = nullptr;
    if (!server)
        return E_POINTER;
    if (!IsEqualIID(riid, &IID_IActivationFactory) && !IsEqualIID(riid, &IID_IInspectable))
        return E_NOINTERFACE;
    WINRT_STUB *made = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*made));
    if (!made)
        return E_OUTOFMEMORY;
    made->Stub.lpVtbl = &g_stub_vtbl;
    made->Refs = 1;
    made->Iid = *riid;
    server->lpVtbl->AddRef(server);
    made->Server = server;
    *stub = &made->Stub;
    return S_OK;
}

static const IPSFactoryBufferVtbl g_ps_vtbl = {ps_query, ps_add_ref, ps_release, ps_create_proxy, ps_create_stub};
static IPSFactoryBuffer g_ps = {&g_ps_vtbl};

BOOL OrpcWinRtFactory(REFIID iid, IPSFactoryBuffer **factory)
{
    if (!factory)
        return FALSE;
    if (!IsEqualIID(iid, &IID_IActivationFactory) && !IsEqualIID(iid, &IID_IInspectable))
        return FALSE;
    *factory = &g_ps;
    return TRUE;
}
