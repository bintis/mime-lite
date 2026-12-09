/* windowscodecsext.dll: WPF WIC color transform entry points backed by windowscodecs.dll. */
#define MIME_BUILD_WINDOWSCODECSEXT
#include <mime/win32/wincodec.h>

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, PVOID reserved)
{
    return TRUE;
}

DECLSPEC_EXPORT HRESULT WINAPI WICCreateColorTransform_Proxy(IWICColorTransform **ppIWICColorTransform)
{
    if (!ppIWICColorTransform)
        return E_INVALIDARG;
    *ppIWICColorTransform = nullptr;
    IWICImagingFactory *factory = nullptr;
    HRESULT hr = WICCreateImagingFactory_Proxy(WINCODEC_SDK_VERSION2, &factory);
    if (FAILED(hr))
        return hr;
    hr = factory->lpVtbl->CreateColorTransformer(factory, ppIWICColorTransform);
    factory->lpVtbl->Release(factory);
    return hr;
}

DECLSPEC_EXPORT HRESULT WINAPI IWICColorTransform_Initialize_Proxy(IWICColorTransform *This, IWICBitmapSource *pISource,
                                                                   IWICColorContext *pIContextSource,
                                                                   IWICColorContext *pIContextDest,
                                                                   REFWICPixelFormatGUID pixelFmtDest)
{
    if (!This)
        return E_INVALIDARG;
    return This->lpVtbl->Initialize(This, pISource, pIContextSource, pIContextDest, pixelFmtDest);
}
