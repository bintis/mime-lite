/*
 * sppcext.dll: Software Licensing Client activation extension.
 */
#include <mime/win32/winbase.h>
#include <mime/win32/objbase.h>

#define SL_E_PRODUCT_KEY_NOT_INSTALLED ((HRESULT)0xC004F014L)

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

DECLSPEC_EXPORT HRESULT WINAPI SLActivateProduct(PVOID hSLC, const GUID *pProductSkuId, UINT cbAppSpecificData,
                                                 const PVOID pvAppSpecificData, const PVOID pActivationInfo,
                                                 PCWSTR pwszProxyServer, WORD wProxyPort)
{
    if (!hSLC || !pProductSkuId)
        return E_INVALIDARG;
    typedef HRESULT(WINAPI * PFN_ACT)(PVOID, const GUID *, UINT, const PVOID, const PVOID, PCWSTR, WORD);
    HMODULE sppc = LoadLibraryW(L"sppc.dll");
    PFN_ACT fn = sppc ? (PFN_ACT)(void *)GetProcAddress(sppc, "SLActivateProduct") : nullptr;
    if (fn)
        return fn(hSLC, pProductSkuId, cbAppSpecificData, pvAppSpecificData, pActivationInfo, pwszProxyServer,
                  wProxyPort);
    return SL_E_PRODUCT_KEY_NOT_INSTALLED;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetTokenActivationGrants(PVOID hSLC, const GUID *pProductSkuId, DWORD *pdwCount,
                                                          PWSTR **ppwszGrants)
{
    if (pdwCount)
        *pdwCount = 0;
    if (ppwszGrants)
        *ppwszGrants = nullptr;
    if (!hSLC || !pProductSkuId || !pdwCount || !ppwszGrants)
        return E_INVALIDARG;
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLFreeTokenActivationGrants(DWORD dwCount, PWSTR *ppwszGrants)
{
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGetTokenActivationCertificates(PVOID hSLC, const GUID *pProductSkuId,
                                                                PCWSTR pwszCertFilter, DWORD *pdwCount,
                                                                PWSTR **ppwszCerts)
{
    if (pdwCount)
        *pdwCount = 0;
    if (ppwszCerts)
        *ppwszCerts = nullptr;
    if (!hSLC || !pdwCount || !ppwszCerts)
        return E_INVALIDARG;
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLFreeTokenActivationCertificates(DWORD dwCount, PWSTR *ppwszCerts)
{
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI SLGenerateTokenActivationChallenge(PVOID hSLC, const GUID *pProductSkuId,
                                                                  PCWSTR pwszCert, DWORD *pcbChallenge,
                                                                  PBYTE *ppbChallenge)
{
    if (pcbChallenge)
        *pcbChallenge = 0;
    if (ppbChallenge)
        *ppbChallenge = nullptr;
    return E_NOTIMPL;
}

DECLSPEC_EXPORT HRESULT WINAPI SLSignTokenActivationChallenge(PVOID hSLC, PCWSTR pwszCert, PCWSTR pwszPin,
                                                              DWORD cbChallenge, const BYTE *pbChallenge,
                                                              DWORD *pcbSigned, PBYTE *ppbSigned)
{
    if (pcbSigned)
        *pcbSigned = 0;
    if (ppbSigned)
        *ppbSigned = nullptr;
    return E_NOTIMPL;
}

DECLSPEC_EXPORT HRESULT WINAPI SLDepositTokenActivationResponse(PVOID hSLC, const GUID *pProductSkuId, PCWSTR pwszCert,
                                                                DWORD cbResponse, const BYTE *pbResponse)
{
    return E_NOTIMPL;
}
