/*
 * Verify WindowsCodecsExt.dll loads and exports WICCreateColorTransform_Proxy and
 * IWICColorTransform_Initialize_Proxy (used by WPF PresentationCore for BitmapImage).
 */
#include <mime/win32/winbase.h>
#include <mime/win32/wincodec.h>

static unsigned failures;

static void check(BOOL ok, const char *s)
{
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &w, 0);
    if (!ok)
        failures++;
}

typedef HRESULT(WINAPI *PFN_WICCreateColorTransform_Proxy)(IWICColorTransform **);
typedef HRESULT(WINAPI *PFN_IWICColorTransform_Initialize_Proxy)(
    IWICColorTransform *, IWICBitmapSource *, IWICColorContext *, IWICColorContext *, REFWICPixelFormatGUID);
typedef HRESULT(WINAPI *PFN_WICCreateImagingFactory_Proxy)(UINT, IWICImagingFactory **);

void mainCRTStartup(void)
{
    static const GUID bgra = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0f}};

    HMODULE ext = LoadLibraryA("WindowsCodecsExt.dll");
    check(ext != nullptr, "LoadLibraryA(WindowsCodecsExt.dll)");

    HMODULE wc = LoadLibraryA("WindowsCodecs.dll");
    check(wc != nullptr, "LoadLibraryA(WindowsCodecs.dll)");

    if (ext && wc) {
        auto create_xform = (PFN_WICCreateColorTransform_Proxy)GetProcAddress(ext, "WICCreateColorTransform_Proxy");
        auto init_xform = (PFN_IWICColorTransform_Initialize_Proxy)GetProcAddress(ext, "IWICColorTransform_Initialize_Proxy");
        auto create_fac = (PFN_WICCreateImagingFactory_Proxy)GetProcAddress(wc, "WICCreateImagingFactory_Proxy");

        check(create_xform != nullptr, "GetProcAddress(WICCreateColorTransform_Proxy)");
        check(init_xform != nullptr, "GetProcAddress(IWICColorTransform_Initialize_Proxy)");
        check(create_fac != nullptr, "GetProcAddress(WICCreateImagingFactory_Proxy)");

        if (create_xform && init_xform && create_fac) {
            IWICImagingFactory *fac = nullptr;
            HRESULT hr = create_fac(WINCODEC_SDK_VERSION2, &fac);
            check(SUCCEEDED(hr) && fac != nullptr, "WICCreateImagingFactory_Proxy");

            IWICBitmap *bmp = nullptr;
            IWICColorContext *csrc = nullptr;
            IWICColorContext *cdst = nullptr;
            IWICColorTransform *xform = nullptr;

            if (fac) {
                hr = fac->lpVtbl->CreateBitmap(fac, 2, 2, &bgra, WICBitmapCacheOnLoad, &bmp);
                check(SUCCEEDED(hr) && bmp != nullptr, "CreateBitmap 2x2");
                hr = fac->lpVtbl->CreateColorContext(fac, &csrc);
                check(SUCCEEDED(hr) && csrc != nullptr, "CreateColorContext src");
                hr = fac->lpVtbl->CreateColorContext(fac, &cdst);
                check(SUCCEEDED(hr) && cdst != nullptr, "CreateColorContext dst");
                if (csrc)
                    check(SUCCEEDED(csrc->lpVtbl->InitializeFromExifColorSpace(csrc, 1)), "src Exif sRGB");
                if (cdst)
                    check(SUCCEEDED(cdst->lpVtbl->InitializeFromExifColorSpace(cdst, 1)), "dst Exif sRGB");
            }

            hr = create_xform(&xform);
            check(SUCCEEDED(hr) && xform != nullptr, "WICCreateColorTransform_Proxy");

            if (xform && bmp && csrc && cdst) {
                hr = init_xform(xform, (IWICBitmapSource *)bmp, csrc, cdst, &bgra);
                check(SUCCEEDED(hr), "IWICColorTransform_Initialize_Proxy");
                UINT w = 0, h = 0;
                hr = xform->lpVtbl->GetSize(xform, &w, &h);
                check(SUCCEEDED(hr) && w == 2 && h == 2, "ColorTransform GetSize == 2x2");
            }

            if (xform)
                xform->lpVtbl->Release(xform);
            if (cdst)
                cdst->lpVtbl->Release(cdst);
            if (csrc)
                csrc->lpVtbl->Release(csrc);
            if (bmp)
                bmp->lpVtbl->Release(bmp);
            if (fac)
                fac->lpVtbl->Release(fac);
        }
    }

    check(failures == 0, "WINDOWSCODECSEXT PROXY REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
