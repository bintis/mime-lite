#include <mime/win32/msxml.h>

typedef struct Manager Manager;
struct Manager {
    const struct ManagerVtbl *vtbl;
};
struct ManagerVtbl {
    MIME_IUNKNOWN_METHODS(Manager)
    HRESULT (STDMETHODCALLTYPE *put_override)(Manager *, VARIANT_BOOL);
    HRESULT (STDMETHODCALLTYPE *get_override)(Manager *, VARIANT_BOOL *);
    HRESULT (STDMETHODCALLTYPE *reset)(Manager *);
    HRESULT (STDMETHODCALLTYPE *push)(Manager *);
    HRESULT (STDMETHODCALLTYPE *push_node)(Manager *, IUnknown *, VARIANT_BOOL);
    HRESULT (STDMETHODCALLTYPE *pop)(Manager *);
    HRESULT (STDMETHODCALLTYPE *declare)(Manager *, const WCHAR *, const WCHAR *);
    HRESULT (STDMETHODCALLTYPE *declared)(Manager *, LONG, WCHAR *, int *);
    HRESULT (STDMETHODCALLTYPE *prefix)(Manager *, const WCHAR *, LONG, WCHAR *, int *);
    HRESULT (STDMETHODCALLTYPE *uri)(Manager *, const WCHAR *, IUnknown *, WCHAR *, int *);
};

static unsigned failures;
static void out(const char *text)
{
    DWORD n = 0, wrote;
    while (text[n]) n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, n, &wrote, NULL);
}

static void check(BOOL pass, const char *name)
{
    if (!pass) failures++;
    out(pass ? "PASS " : "FAIL ");
    out(name);
    out("\r\n");
}

static BOOL equal(const WCHAR *a, const WCHAR *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

void mainCRTStartup(void)
{
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) ExitProcess(2);
    Manager *m = NULL;
    CLSID clsid;
    hr = CLSIDFromProgID(L"Msxml2.MXNamespaceManager.6.0", &clsid);
    check(hr == S_OK && IsEqualGUID(&clsid, &CLSID_MXNamespaceManager60), "resolve namespace manager ProgID");
    hr = CoCreateInstance(&CLSID_MXNamespaceManager60, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IMXNamespaceManager, (void **)&m);
    check(hr == S_OK && m, "activate native namespace manager");
    if (FAILED(hr) || !m) goto done;
    const struct ManagerVtbl *v = m->vtbl;
    VARIANT_BOOL value = 0;
    check(v->get_override(m, &value) == S_OK && value == VARIANT_TRUE, "overrides enabled by default");
    WCHAR buf[64];
    int size = 0;
    check(v->declared(m, 0, NULL, &size) == S_OK && size == 3, "built-in xml binding and length probe");
    size = 3; buf[0] = L'!';
    check(v->declared(m, 0, buf, &size) == (HRESULT)0xC00CE226 && size == 3 && buf[0] == L'!',
          "insufficient space for terminator leaves buffer unchanged");
    size = 64;
    check(v->uri(m, L"absent", NULL, buf, &size) == S_FALSE && !size && !buf[0], "absent URI clears result");
    check(v->declare(m, NULL, NULL) == S_OK && v->declare(m, NULL, L"urn:default") == S_FALSE,
          "default namespace declaration and override");
    check(v->declare(m, L"p", L"urn:outer") == S_OK && v->declare(m, L"q", L"urn:second") == S_OK,
          "declare two prefixed namespaces");
    size = 64;
    check(v->declared(m, 1, buf, &size) == S_OK && equal(buf, L"q"), "most recent declaration follows xml");
    check(v->put_override(m, VARIANT_FALSE) == S_OK && v->declare(m, L"p", L"urn:rejected") == E_FAIL,
          "reject a duplicate when overrides are off");
    check(v->push(m) == S_OK && v->declare(m, L"p", L"urn:inner") == S_OK, "nested context can shadow outer binding");
    size = 64;
    check(v->uri(m, L"p", NULL, buf, &size) == S_OK && equal(buf, L"urn:inner"), "nested binding is visible");
    check(v->pop(m) == S_OK && v->pop(m) == E_FAIL, "pop nested context and reject popping base");
    size = 64;
    check(v->prefix(m, L"urn:outer", 0, buf, &size) == S_OK && equal(buf, L"p"), "pop restores reverse lookup");
    check(v->declare(m, L"xml", L"urn:rejected") == E_INVALIDARG && v->reset(m) == S_OK,
          "preserve reserved xml binding and reset scopes");
    size = 64;
    check(v->uri(m, L"p", NULL, buf, &size) == S_FALSE && size == 0, "reset clears former declarations");
    v->Release(m);
done:
    CoUninitialize();
    out(failures ? "MSXML6 NAMESPACE REGRESSION FAIL\r\n" : "MSXML6 NAMESPACE REGRESSION PASS\r\n");
    ExitProcess(failures != 0);
}
