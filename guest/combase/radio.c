#include "combase_private.h"
#include <mime/winrt_object.h>
#include <mime/win32/winrt_async.h>

const WCHAR CbRadioClass[] = L"Windows.Devices.Radios.Radio";
MIME_DEFINE_GUID(IID_IRadioStatics, 0x5FB6A12E, 0x67CB, 0x46AE, 0xAA, 0xE9, 0x65, 0x91, 0x9F, 0x86, 0xEF, 0xF4);

typedef struct IRadioStatics IRadioStatics;
#define IRadioStatics_METHODS(T)                                                                                       \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *GetRadiosAsync)(T *This, IAsyncOperation **operation);                                   \
    HRESULT(STDMETHODCALLTYPE *GetDeviceSelector)(T *This, HSTRING *selector);                                          \
    HRESULT(STDMETHODCALLTYPE *FromIdAsync)(T *This, HSTRING id, IAsyncOperation **operation);                          \
    HRESULT(STDMETHODCALLTYPE *RequestAccessAsync)(T *This, IAsyncOperation **operation);
MIME_COM_INTERFACE(IRadioStatics)

WRT_INSPECTABLE_THUNKS(IActivationFactory)
WRT_INSPECTABLE_THUNKS(IRadioStatics)

static HRESULT STDMETHODCALLTYPE get_radios(IRadioStatics *This, IAsyncOperation **operation)
{
    if (!operation)
        return E_POINTER;
    *operation = nullptr;
    /* The guest exposes no Bluetooth radios or other Radio backend. A WLAN IP
     * interface does not expose the underlying hardware's radio controls. */
    void *view;
    HRESULT hr = CbNewVectorView(CB_VECTOR_RADIOS, nullptr, 0, &view);
    if (FAILED(hr))
        return hr;
    return CbAsyncFinished(CB_ASYNC_RADIOS, S_OK, FALSE, view, (void **)operation);
}

static HRESULT STDMETHODCALLTYPE get_selector(IRadioStatics *This, HSTRING *selector)
{
    if (!selector)
        return E_POINTER;
    *selector = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE request_access(IRadioStatics *This, IAsyncOperation **operation)
{
    if (!operation)
        return E_POINTER;
    *operation = nullptr;
    /* No guest consent provider exists for radio control. Do not manufacture a policy decision. */
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE from_id(IRadioStatics *This, HSTRING id, IAsyncOperation **operation)
{
    if (!operation)
        return E_POINTER;
    *operation = nullptr;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE activate(IActivationFactory *This, IInspectable **instance)
{
    if (!instance)
        return E_POINTER;
    *instance = nullptr;
    return E_NOTIMPL;
}

static const IActivationFactoryVtbl factory_vtbl = {WRT_INSPECTABLE_ENTRIES(IActivationFactory), activate};
static const IRadioStaticsVtbl statics_vtbl = {WRT_INSPECTABLE_ENTRIES(IRadioStatics), get_radios, get_selector, from_id,
                                              request_access};

/* The factory keeps its initial reference for the process lifetime. */
static const WRT_CLASS factory_class = {CbRadioClass, 2, {&IID_IActivationFactory, &IID_IRadioStatics}, 0, nullptr};
static WRT_OBJECT g_factory;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK make_factory(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    const void *vtables[] = {&factory_vtbl, &statics_vtbl};
    WrtInit(&g_factory, &factory_class, vtables);
    return TRUE;
}

HRESULT CbRadioFactory(REFIID riid, void **factory)
{
    InitOnceExecuteOnce(&g_once, make_factory, nullptr, nullptr);
    return WrtQuery(&g_factory.Ifaces[0], riid, factory);
}
