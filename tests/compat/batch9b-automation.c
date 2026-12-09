#include <mime/win32/adodb.h>
#include <mime/win32/objbase.h>
#include <mime/win32/oleauto.h>
#include <mime/win32/winbase.h>
typedef struct IStream IStream;
DECLSPEC_IMPORT HRESULT WINAPI CoMarshalInterThreadInterfaceInStream(REFIID, IUnknown*, IStream**);
DECLSPEC_IMPORT HRESULT WINAPI CoGetInterfaceAndReleaseStream(IStream*, REFIID, void**);
static unsigned fails;
static void check(BOOL ok, const char *s) {
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(h, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(h, s, lstrlenA(s), 0, 0);
  WriteFile(h, "\r\n", 2, 0, 0);
  fails += !ok;
}
static void rel(void *p) {
  if (p)
    ((IUnknown *)p)->lpVtbl->Release(p);
}
#define RG(n)                                                                  \
  {0x3f4dac00 + (n),                                                           \
   0x160d,                                                                     \
   0x11d2,                                                                     \
   {0xa8, 0xe9, 0, 0x10, 0x4b, 0x36, 0x5c, 0x9f}}
static const GUID cls = RG(0xa4), iid1 = RG(0xa0), iid2 = RG(0xb0),
                  lib = RG(0xa7);
#define CALL(p, n, T) ((T)((*(void ***)(p))[n]))
typedef HRESULT(STDMETHODCALLTYPE *PUTSTR)(void *, BSTR);
typedef HRESULT(STDMETHODCALLTYPE *TEST)(void *, BSTR, VARIANT_BOOL *);
typedef HRESULT(STDMETHODCALLTYPE *EXEC)(void *, BSTR, IDispatch **);
typedef HRESULT(STDMETHODCALLTYPE *COUNT)(void *, LONG *);
static void regexp_test(void) {
  IDispatch *d = 0, *old = 0;
  HRESULT hr =
      CoCreateInstance(&cls, 0, CLSCTX_INPROC_SERVER, &iid2, (void **)&d);
  check(hr == S_OK && d, "RegExp2 activation");
  if (!d)
    return;
  check(d->lpVtbl->QueryInterface(d, &iid1, (void **)&old) == S_OK && old &&
            old != d,
        "RegExp legacy independent interface");
  UINT n = 0;
  check(d->lpVtbl->GetTypeInfoCount(d, &n) == S_OK && n == 1,
        "RegExp typeinfo exposed");
  ITypeInfo *ti = 0;
  check(d->lpVtbl->GetTypeInfo(d, 0, 0, &ti) == S_OK && ti,
        "RegExp typeinfo load");
  if (ti) {
    TYPEATTR *a = 0;
    check(ti->lpVtbl->GetTypeAttr(ti, &a) == S_OK && a &&
              IsEqualGUID(&a->guid, &iid2),
          "typeinfo is IRegExp2");
    if (a)
      ti->lpVtbl->ReleaseTypeAttr(ti, a);
    rel(ti);
  }
  const WCHAR *names[] = {L"Execute", L"Test", L"Replace", L"Multiline"};
  for (unsigned i = 0; i < 4; i++) {
    LPOLESTR name = (LPOLESTR)names[i];
    DISPID id = 0;
    check(d->lpVtbl->GetIDsOfNames(d, &IID_NULL, &name, 1, 0, &id) == S_OK &&
              id == 10004 + (DISPID)i,
          "documented DISPID");
  }
  BSTR pat = SysAllocString(L"(ab)+"), src = SysAllocString(L"zababz");
  check(CALL(d, 8, PUTSTR)(d, pat) == S_OK, "early bound pattern");
  VARIANT_BOOL yes = 0;
  check(CALL(d, 16, TEST)(d, src, &yes) == S_OK && yes == VARIANT_TRUE,
        "early bound Test");
  if (old) {
    yes = 0;
    check(CALL(old, 14, TEST)(old, src, &yes) == S_OK && yes == VARIANT_TRUE,
          "legacy early bound Test");
  }
  IDispatch *matches = 0;
  check(CALL(d, 15, EXEC)(d, src, &matches) == S_OK && matches,
        "early bound Execute");
  if (matches) {
    LONG count = 0;
    check(CALL(matches, 8, COUNT)(matches, &count) == S_OK && count == 1,
          "match collection count");
    rel(matches);
  }
  VARIANT arg = {0}, out = {0};
  arg.vt = VT_BSTR;
  arg.bstrVal = src;
  DISPPARAMS params = {&arg, 0, 1, 0};
  check(d->lpVtbl->Invoke(d, 10005, &IID_NULL, 0, DISPATCH_METHOD, &params,
                          &out, 0, 0) == S_OK &&
            out.vt == VT_BOOL && out.boolVal == VARIANT_TRUE,
        "IDispatch Invoke Test");
  VariantClear(&out);
  SysFreeString(pat);
  SysFreeString(src);
  rel(old);
  rel(d);
  for (unsigned i = 0; i < 2; i++) {
    ITypeLib *l = 0;
    check(LoadRegTypeLib(&lib, i ? 5 : 1, i ? 5 : 0, 0, &l) == S_OK && l,
          "both RegExp registered type libraries");
    rel(l);
  }
}
static IStream *stream;
static DWORD WINAPI consumer(void *p) {
  CoInitializeEx(0, COINIT_MULTITHREADED);
  ADOConnection *c = 0;
  HRESULT hr =
      CoGetInterfaceAndReleaseStream(stream, &IID_ADOConnection, (void **)&c);
  check(hr == S_OK && c, "ADO Connection unmarshal in MTA");
  if (c) {
    LONG state = -1;
    check(c->lpVtbl->get_State(c, &state) == S_OK && state == 0,
          "ADO marshaled state");
    rel(c);
  }
  CoUninitialize();
  return 0;
}
static void ado_test(void) {
  ADOConnection *c = 0;
  check(CoCreateInstance(&CLSID_CadoConnection, 0, CLSCTX_INPROC_SERVER,
                         &IID_ADOConnection, (void **)&c) == S_OK &&
            c,
        "ADO Connection activation STA");
  if (!c)
    return;
  HRESULT hr = CoMarshalInterThreadInterfaceInStream(&IID_ADOConnection,
                                                     (IUnknown *)c, &stream);
  check(hr == S_OK && stream, "ADO inter-apartment marshal");
  if (hr == S_OK && stream) {
    HANDLE t = CreateThread(0, 0, consumer, 0, 0, 0);
    check(t != 0, "ADO consumer thread");
    if (t) {
      check(WaitForSingleObject(t, 5000) == WAIT_OBJECT_0,
            "ADO consumer finishes");
      CloseHandle(t);
    }
  }
  rel(c);
}
static void check_apartment_registration(LPCWSTR path, const char *description)
{
  WCHAR model[24] = {0};
  DWORD bytes = sizeof(model), type = 0;
  LONG err = RegGetValueW(HKEY_CLASSES_ROOT, path, L"ThreadingModel",
                          RRF_RT_REG_SZ, &type, model, &bytes);
  check(!err && !lstrcmpW(model, L"Apartment"), description);
}
static void typelib_test(void) {
  const WCHAR *paths[] = {L"shell32.dll", L"oleacc.dll", L"explorerframe.dll"};
  for (unsigned i = 0; i < 3; i++) {
    ITypeLib *l = 0;
    check(LoadTypeLibEx(paths[i], REGKIND_NONE, &l) == S_OK && l,
          "system typelib load");
    if (l) {
      UINT n = l->lpVtbl->GetTypeInfoCount(l);
      check(n > 0, "system typelib count");
      for (UINT j = 0; j < n; j++) {
        ITypeInfo *t = 0;
        check(l->lpVtbl->GetTypeInfo(l, j, &t) == S_OK && t, "typeinfo entry");
        if (t) {
          TYPEATTR *a = 0;
          HRESULT hr = t->lpVtbl->GetTypeAttr(t, &a);
          check(hr == S_OK && a, "type attributes");
          if (a) {
            for (UINT k = 0; k < a->cFuncs; k++) {
              FUNCDESC *f = 0;
              check(t->lpVtbl->GetFuncDesc(t, k, &f) == S_OK && f,
                    "function descriptor");
              if (f)
                t->lpVtbl->ReleaseFuncDesc(t, f);
            }
            t->lpVtbl->ReleaseTypeAttr(t, a);
          }
          rel(t);
        }
      }
      rel(l);
    }
  }
}
void mainCRTStartup(void) {
  CoInitializeEx(0, COINIT_APARTMENTTHREADED);
  regexp_test();
  ado_test();
  check_apartment_registration(
      L"CLSID\\{00000514-0000-0010-8000-00AA006D2EA4}\\InprocServer32",
      "ADO Connection is registered Apartment");
  check_apartment_registration(
      L"CLSID\\{A4B544A1-438D-4B41-9325-869523E2D6C7}\\InprocServer32",
      "text category manager is registered Apartment");
  typelib_test();
  CoUninitialize();
  check(!fails, "BATCH9B AUTOMATION REGRESSION PASS");
  ExitProcess(fails ? 1 : 0);
}
