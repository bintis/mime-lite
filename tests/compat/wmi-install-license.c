/* Non-mutating WMI regression: inspect the ABI and reject missing and untrusted licenses. */
#include <mime/win32/objbase.h>
#include <mime/win32/oleauto.h>
#include <mime/win32/wbemcli.h>
#include <mime/win32/winbase.h>
#include <mime/win32/wintrust.h>

static unsigned failures;

static void out(const char *text)
{
    DWORD n = 0, written;
    while (text[n])
        n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, n, &written, nullptr);
}

static BOOL check(BOOL ok, const char *name, HRESULT hr)
{
    char status[] = " (0x00000000)\r\n";
    const char digits[] = "0123456789abcdef";
    for (unsigned i = 0; i < 8; i++)
        status[4 + i] = digits[((DWORD)hr >> (28 - 4 * i)) & 15];
    out(ok ? "PASS " : "FAIL ");
    out(name);
    out(status);
    if (!ok)
        failures++;
    return ok;
}

static void check_schema(IWbemClassObject *obj, const WCHAR *name, CIMTYPE expected, const char *description)
{
    VARIANT value;
    VariantInit(&value);
    CIMTYPE type = 0;
    HRESULT hr = obj->lpVtbl->Get(obj, name, 0, &value, &type, nullptr);
    check(SUCCEEDED(hr) && type == expected, description, hr);
    VariantClear(&value);
}

void mainCRTStartup(void)
{
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (!check(SUCCEEDED(hr), "COM initialization", hr))
        ExitProcess(1);
    IWbemLocator *locator = nullptr;
    IWbemServices *svc = nullptr;
    IWbemClassObject *cls = nullptr, *in = nullptr, *result = nullptr, *parameters = nullptr;
    BSTR ns = SysAllocString(L"ROOT\\CIMV2");
    BSTR name = SysAllocString(L"SoftwareLicensingService");
    BSTR method = SysAllocString(L"InstallLicense");
    if (!check(ns && name && method, "allocate WMI paths", ns && name && method ? S_OK : E_OUTOFMEMORY))
        goto done;
    hr = CoCreateInstance(&CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, &IID_IWbemLocator, (void **)&locator);
    if (!check(SUCCEEDED(hr), "create WMI locator", hr))
        goto done;
    hr = locator->lpVtbl->ConnectServer(locator, ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc);
    if (!check(SUCCEEDED(hr), "connect to ROOT\\CIMV2", hr))
        goto done;
    hr = svc->lpVtbl->GetObject(svc, name, 0, nullptr, &cls, nullptr);
    if (!check(SUCCEEDED(hr), "get SoftwareLicensingService", hr))
        goto done;
    hr = cls->lpVtbl->GetMethod(cls, method, 0, &in, &result);
    if (!check(SUCCEEDED(hr) && in && result, "get InstallLicense signature", hr))
        goto done;
    check_schema(in, L"License", CIM_STRING, "accept a CIM string License");
    check_schema(result, L"ReturnValue", CIM_UINT32, "declare a uint32 ReturnValue");
    hr = svc->lpVtbl->ExecMethod(svc, name, method, 0, nullptr, nullptr, nullptr, nullptr);
    check(hr == WBEM_E_INVALID_METHOD_PARAMETERS, "reject missing license", hr);

    hr = in->lpVtbl->SpawnInstance(in, 0, &parameters);
    if (!check(SUCCEEDED(hr), "spawn input parameters", hr))
        goto done;
    VARIANT argument;
    VariantInit(&argument);
    argument.vt = VT_BSTR;
    argument.bstrVal = SysAllocString(L"<license>untrusted fixture</license>");
    if (!check(argument.bstrVal != nullptr, "allocate untrusted fixture", E_OUTOFMEMORY))
        goto done;
    hr = parameters->lpVtbl->Put(parameters, L"License", 0, &argument, 0);
    VariantClear(&argument);
    if (!check(SUCCEEDED(hr), "set untrusted fixture", hr))
        goto done;
    hr = svc->lpVtbl->ExecMethod(svc, name, method, 0, nullptr, parameters, nullptr, nullptr);
    check(hr == TRUST_E_BAD_DIGEST || hr == WBEM_E_ACCESS_DENIED, "reject an untrusted license", hr);

done:
    if (parameters)
        parameters->lpVtbl->Release(parameters);
    if (result)
        result->lpVtbl->Release(result);
    if (in)
        in->lpVtbl->Release(in);
    if (cls)
        cls->lpVtbl->Release(cls);
    if (svc)
        svc->lpVtbl->Release(svc);
    if (locator)
        locator->lpVtbl->Release(locator);
    SysFreeString(ns);
    SysFreeString(name);
    SysFreeString(method);
    CoUninitialize();
    out(failures ? "REGRESSION FAIL\r\n" : "REGRESSION PASS\r\n");
    ExitProcess(failures != 0);
}
