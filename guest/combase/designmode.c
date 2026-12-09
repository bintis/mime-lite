#include "combase_private.h"
#include <mime/winrt_object.h>

const WCHAR CbDesignModeClass[] = L"Windows.ApplicationModel.DesignMode";
MIME_DEFINE_GUID(IID_IDesignModeStatics, 0x2c3893cc, 0xf81a, 0x4e7a, 0xb8, 0x57, 0x76, 0xa8, 0x08, 0x87, 0xe1, 0x85);
MIME_DEFINE_GUID(IID_IDesignModeStatics2, 0x80cf8137, 0xb064, 0x4858, 0xbe, 0xc8, 0x3e, 0xba, 0x22, 0x35, 0x75, 0x35);

typedef struct IDesignModeStatics IDesignModeStatics;
typedef struct IDesignModeStatics2 IDesignModeStatics2;
#define IDesignModeStatics_METHODS(T)                                                                                  \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *get_DesignModeEnabled)(T *This, BOOLEAN *value);
#define IDesignModeStatics2_METHODS(T)                                                                                 \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *get_DesignMode2Enabled)(T *This, BOOLEAN *value);
MIME_COM_INTERFACE(IDesignModeStatics)
MIME_COM_INTERFACE(IDesignModeStatics2)
WRT_INSPECTABLE_THUNKS(IActivationFactory)
WRT_INSPECTABLE_THUNKS(IDesignModeStatics)
WRT_INSPECTABLE_THUNKS(IDesignModeStatics2)

/* There is no WinRT XAML designer host in the guest. A normal desktop process is not in design mode. */
static HRESULT STDMETHODCALLTYPE design_mode(IDesignModeStatics *This, BOOLEAN *value)
{
    if (!value)
        return E_POINTER;
    *value = FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE design_mode2(IDesignModeStatics2 *This, BOOLEAN *value)
{
    if (!value)
        return E_POINTER;
    *value = FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE activate(IActivationFactory *This, IInspectable **instance)
{
    if (!instance)
        return E_POINTER;
    *instance = nullptr;
    return E_NOTIMPL;
}

static const IActivationFactoryVtbl factory_vtbl = {WRT_INSPECTABLE_ENTRIES(IActivationFactory), activate};
static const IDesignModeStaticsVtbl statics_vtbl = {WRT_INSPECTABLE_ENTRIES(IDesignModeStatics), design_mode};
static const IDesignModeStatics2Vtbl statics2_vtbl = {WRT_INSPECTABLE_ENTRIES(IDesignModeStatics2), design_mode2};

static void retain_factory(WRT_OBJECT *object)
{
    object->Refs = 1;
}

static const WRT_CLASS factory_class = {CbDesignModeClass, 3,
    {&IID_IActivationFactory, &IID_IDesignModeStatics, &IID_IDesignModeStatics2}, BaseTrust, retain_factory};
static WRT_OBJECT g_factory;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK make_factory(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    const void *vtables[] = {&factory_vtbl, &statics_vtbl, &statics2_vtbl};
    WrtInit(&g_factory, &factory_class, vtables);
    return TRUE;
}

HRESULT CbDesignModeFactory(REFIID riid, void **factory)
{
    InitOnceExecuteOnce(&g_once, make_factory, nullptr, nullptr);
    return WrtQuery(&g_factory.Ifaces[0], riid, factory);
}
