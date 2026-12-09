/* Regression test for ADODB.Stream (COM + IDispatch) binary/text file loading, BOM handling, and charsets. */
#include <mime/win32/adodb.h>
#include <mime/win32/objbase.h>
#include <mime/win32/oleauto.h>
#include <mime/win32/winbase.h>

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

static BOOL write_fixture(LPCWSTR path, const BYTE *data, DWORD len)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    DWORD wrote = 0;
    BOOL ok = WriteFile(h, data, len, &wrote, nullptr) && wrote == len;
    CloseHandle(h);
    return ok;
}

void mainCRTStartup(void)
{
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (!check(SUCCEEDED(hr), "COM initialization", hr))
        ExitProcess(1);

    CLSID clsid;
    hr = CLSIDFromProgID(L"ADODB.Stream", &clsid);
    check(SUCCEEDED(hr) && IsEqualCLSID(&clsid, &CLSID_CadoStream), "ProgID ADODB.Stream resolves", hr);

    WCHAR temp_dir[MAX_PATH], path[MAX_PATH];
    DWORD tlen = GetTempPathW(MAX_PATH, temp_dir);
    if (!check(tlen > 0 && tlen < MAX_PATH - 32, "GetTempPathW", tlen ? S_OK : E_FAIL))
        goto done;
    lstrcpyW(path, temp_dir);
    lstrcatW(path, L"mime-adostream-utf8.xml");

    static const BYTE utf8_bom_xml[] = {0xEF, 0xBB, 0xBF, '<', 'x', '>', 'O', 'K', '<', '/', 'x', '>'};
    if (!check(write_fixture(path, utf8_bom_xml, sizeof(utf8_bom_xml)), "write UTF-8 BOM fixture", S_OK))
        goto done;

    ADOStream *s = nullptr;
    hr = CoCreateInstance(&CLSID_CadoStream, nullptr, CLSCTX_INPROC_SERVER, &IID_ADOStream, (void **)&s);
    if (!check(SUCCEEDED(hr) && s, "CoCreateInstance ADODB.Stream", hr))
        goto cleanup_file;

    /* Binary mode: read BOM bytes like OSPP.VBS GetFileEncoding */
    VARIANT missing;
    VariantInit(&missing);
    missing.vt = VT_ERROR;
    missing.scode = DISP_E_PARAMNOTFOUND;
    BSTR bpath = SysAllocString(path);
    hr = s->lpVtbl->put_Type(s, ADO_TYPE_BINARY);
    check(SUCCEEDED(hr), "set binary type", hr);
    hr = s->lpVtbl->Open(s, missing, 0, -1, nullptr, nullptr);
    check(SUCCEEDED(hr), "open binary stream", hr);
    hr = s->lpVtbl->LoadFromFile(s, bpath);
    check(SUCCEEDED(hr), "LoadFromFile binary", hr);

    VARIANT head;
    VariantInit(&head);
    hr = s->lpVtbl->Read(s, 3, &head);
    BOOL bom_ok = FALSE;
    if (SUCCEEDED(hr) && head.vt == (VT_ARRAY | VT_UI1) && head.parray) {
        BYTE *p = nullptr;
        if (SUCCEEDED(SafeArrayAccessData(head.parray, (void **)&p))) {
            bom_ok = (p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF);
            SafeArrayUnaccessData(head.parray);
        }
    }
    check(bom_ok, "Read(3) returns UTF-8 BOM bytes", hr);
    VariantClear(&head);
    hr = s->lpVtbl->Close(s);
    check(SUCCEEDED(hr), "close binary stream", hr);

    /* Text mode via IDispatch: ReadText(-1) strips UTF-8 BOM and decodes XML */
    IDispatch *disp = nullptr;
    hr = s->lpVtbl->QueryInterface(s, &IID_IDispatch, (void **)&disp);
    if (check(SUCCEEDED(hr) && disp, "QI IDispatch", hr)) {
        LPOLESTR name = L"ReadText";
        DISPID id = DISPID_UNKNOWN;
        hr = disp->lpVtbl->GetIDsOfNames(disp, &IID_NULL, &name, 1, 0, &id);
        check(SUCCEEDED(hr) && id != DISPID_UNKNOWN, "GetIDsOfNames(ReadText)", hr);

        BSTR cs = SysAllocString(L"utf-8");
        hr = s->lpVtbl->put_Type(s, ADO_TYPE_TEXT);
        check(SUCCEEDED(hr), "set text type", hr);
        hr = s->lpVtbl->Open(s, missing, 0, -1, nullptr, nullptr);
        check(SUCCEEDED(hr), "open text stream", hr);
        hr = s->lpVtbl->put_Charset(s, cs);
        check(SUCCEEDED(hr), "set utf-8 charset", hr);
        hr = s->lpVtbl->LoadFromFile(s, bpath);
        check(SUCCEEDED(hr), "LoadFromFile text", hr);

        VARIANT arg, res;
        VariantInit(&arg);
        VariantInit(&res);
        arg.vt = VT_I4;
        arg.lVal = ADO_READ_ALL;
        DISPPARAMS dp = {&arg, nullptr, 1, 0};
        hr = disp->lpVtbl->Invoke(disp, id, &IID_NULL, 0, DISPATCH_METHOD, &dp, &res, nullptr, nullptr);
        BOOL text_ok = SUCCEEDED(hr) && res.vt == VT_BSTR && res.bstrVal && lstrcmpW(res.bstrVal, L"<x>OK</x>") == 0;
        check(text_ok, "Invoke ReadText(-1) strips UTF-8 BOM", hr);
        VariantClear(&res);
        SysFreeString(cs);
        disp->lpVtbl->Release(disp);
    }

    s->lpVtbl->Close(s);
    SysFreeString(bpath);
    s->lpVtbl->Release(s);

cleanup_file:
    DeleteFileW(path);
done:
    CoUninitialize();
    out(failures ? "REGRESSION FAIL\r\n" : "REGRESSION PASS\r\n");
    ExitProcess(failures != 0);
}
