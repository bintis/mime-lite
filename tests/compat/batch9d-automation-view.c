#include <mime/win32/objbase.h>
#include <mime/win32/shldisp.h>
#include <mime/win32/winbase.h>
static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
static const GUID service_iid = {
    0x5836fb00, 0x8187, 0x11cf, {0xa1, 0x2b, 0, 0xaa, 0, 0x4a, 0xe8, 0x37}};
typedef struct FOLDER FOLDER;
typedef struct VIEW VIEW;
typedef struct SERVICE SERVICE;
struct SERVICE {
  const struct {
    HRESULT(STDMETHODCALLTYPE *Query)(SERVICE *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *Add)(SERVICE *);
    ULONG(STDMETHODCALLTYPE *Release)(SERVICE *);
    HRESULT(STDMETHODCALLTYPE *SetOwner)(SERVICE *, IUnknown *);
  } *vt;
};
typedef struct {
  const IFolderViewVtbl *vt;
  LONG refs;
  FOLDER *folder;
} OWNER;
struct FOLDER {
  const IDispatchVtbl *vt;
  LONG refs;
};
static ULONG STDMETHODCALLTYPE folder_add(IDispatch *f) {
  return (ULONG)InterlockedIncrement(&((FOLDER *)f)->refs);
}
static ULONG STDMETHODCALLTYPE folder_release(IDispatch *f) {
  return (ULONG)InterlockedDecrement(&((FOLDER *)f)->refs);
}
static HRESULT STDMETHODCALLTYPE folder_qi(IDispatch *f, REFIID i, void **o) {
  if (!o)
    return E_POINTER;
  *o = 0;
  if (!IsEqualIID(i, &IID_IUnknown) && !IsEqualIID(i, &IID_IDispatch))
    return E_NOINTERFACE;
  *o = f;
  folder_add(f);
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE dispatch_count(IDispatch *f, UINT *c) {
  *c = 0;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE dispatch_info(IDispatch *f, UINT i, LCID l, ITypeInfo **t) {
  return DISP_E_BADINDEX;
}
static HRESULT STDMETHODCALLTYPE dispatch_ids(IDispatch *f, REFIID i, LPOLESTR *n, UINT c, LCID l, DISPID *d) {
  return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE dispatch_invoke(IDispatch *f, DISPID d, REFIID i, LCID l, WORD w, DISPPARAMS *p,
                                                VARIANT *r, EXCEPINFO *e, UINT *a) {
  return E_NOTIMPL;
}
static const IDispatchVtbl folder_vt = {folder_qi, folder_add, folder_release, dispatch_count, dispatch_info,
                                        dispatch_ids, dispatch_invoke};
static ULONG STDMETHODCALLTYPE owner_add(IFolderView *o) {
  return (ULONG)InterlockedIncrement(&((OWNER *)o)->refs);
}
static ULONG STDMETHODCALLTYPE owner_release(IFolderView *o) {
  return (ULONG)InterlockedDecrement(&((OWNER *)o)->refs);
}
static HRESULT STDMETHODCALLTYPE owner_qi(IFolderView *o, REFIID i, void **out) {
  if (!out)
    return E_POINTER;
  *out = 0;
  if (!IsEqualIID(i, &IID_IUnknown) && !IsEqualIID(i, &IID_IFolderView))
    return E_NOINTERFACE;
  *out = o;
  owner_add(o);
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE owner_mode(IFolderView *o, UINT *m) {
  *m = FVM_ICON;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE owner_set_mode(IFolderView *o, UINT m) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE owner_folder(IFolderView *o, REFIID i, void **out) {
  OWNER *self = (OWNER *)o;
  if (!IsEqualIID(i, &IID_IDispatch))
    return E_NOINTERFACE;
  *out = self->folder;
  folder_add((IDispatch *)self->folder);
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE owner_item(IFolderView *o, int i, PITEMID_CHILD *p) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE owner_count(IFolderView *o, UINT f, int *c) {
  *c = 0;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE owner_items(IFolderView *o, UINT f, REFIID i, void **out) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE owner_int(IFolderView *o, int *i) {
  *i = -1;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE owner_position(IFolderView *o, PCUITEMID_CHILD p, POINT *pt) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE owner_spacing(IFolderView *o, POINT *pt) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE owner_auto(IFolderView *o) { return S_FALSE; }
static HRESULT STDMETHODCALLTYPE owner_select(IFolderView *o, int i, DWORD f) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE owner_select_many(IFolderView *o, UINT c, PCUITEMID_CHILD *i, POINT *p, DWORD f) {
  return E_NOTIMPL;
}
static const IFolderViewVtbl owner_vt = {
    owner_qi, owner_add, owner_release, owner_mode, owner_set_mode, owner_folder, owner_item,
    owner_count, owner_items, owner_int, owner_int, owner_position, owner_spacing, owner_spacing,
    owner_auto, owner_select, owner_select_many};
static void desktop_view(void) {
  IShellWindows *windows = 0;
  check(CoCreateInstance(&CLSID_ShellWindows, 0, CLSCTX_LOCAL_SERVER,
                         &IID_IShellWindows, (void **)&windows) == S_OK &&
            windows,
        "activate the shell window list");
  IDispatch *desktop = 0;
  LONG hwnd = 0;
  VARIANT empty;
  memset(&empty, 0, sizeof(empty));
  empty.vt = VT_EMPTY;
  check(windows && windows->lpVtbl->FindWindowSW(windows, &empty, &empty,
                                                SWC_DESKTOP, &hwnd,
                                                SWFO_NEEDDISPATCH,
                                                &desktop) == S_OK &&
            desktop && hwnd,
        "find the desktop shell window");
  IServiceProvider *provider = 0;
  IShellBrowser *browser = 0;
  if (desktop)
    check(((IUnknown *)desktop)
                  ->lpVtbl->QueryInterface((IUnknown *)desktop,
                                           &IID_IServiceProvider,
                                           (void **)&provider) == S_OK &&
              provider,
          "desktop window is a service provider");
  if (provider)
    check(provider->lpVtbl->QueryService(provider, &SID_STopLevelBrowser,
                                         &IID_IShellBrowser,
                                         (void **)&browser) == S_OK &&
              browser,
          "desktop browser service");
  IShellView *view = 0;
  if (browser)
    check(browser->lpVtbl->QueryActiveShellView(browser, &view) == S_OK && view,
          "desktop active shell view");
  IShellFolderViewDual *automation = 0;
  if (view)
    check(view->lpVtbl->GetItemObject(view, SVGIO_BACKGROUND,
                                      &IID_IShellFolderViewDual,
                                      (void **)&automation) == S_OK &&
              automation,
          "desktop background hands out its automation view with an owner");
  IDispatch *application = 0, *desktop_folder = 0, *desktop_parent = 0;
  if (automation) {
    check(automation->lpVtbl->get_Application(automation, &application) == S_OK &&
              application,
          "desktop automation view finds Shell.Application");
    check(automation->lpVtbl->get_Folder(automation, &desktop_folder) == S_OK &&
              desktop_folder,
          "desktop automation view returns Folder cross-process");
    if (desktop_folder) {
      LPOLESTR title_name = L"Title";
      DISPID title_id = DISPID_UNKNOWN;
      check(desktop_folder->lpVtbl->GetIDsOfNames(desktop_folder, &IID_NULL, &title_name, 1, 0, &title_id) == S_OK &&
                title_id != DISPID_UNKNOWN,
            "desktop Folder resolves Title DISPID cross-process");
      DISPPARAMS dp = {0};
      VARIANT vt;
      memset(&vt, 0, sizeof(vt));
      check(desktop_folder->lpVtbl->Invoke(desktop_folder, title_id, &IID_NULL, 0, DISPATCH_PROPERTYGET, &dp, &vt, 0, 0) == S_OK &&
                vt.vt == VT_BSTR && vt.bstrVal && vt.bstrVal[0],
            "desktop Folder Title property returns non-empty BSTR cross-process");
      VariantClear(&vt);
      desktop_folder->lpVtbl->Release(desktop_folder);
    }
    check(automation->lpVtbl->get_Parent(automation, &desktop_parent) == E_NOTIMPL && !desktop_parent,
          "desktop automation view get_Parent returns E_NOTIMPL with null out");
    automation->lpVtbl->Release(automation);
  }
  if (application)
    ((IUnknown *)application)->lpVtbl->Release((IUnknown *)application);
  if (view)
    view->lpVtbl->Release(view);
  if (browser)
    browser->lpVtbl->Release(browser);
  if (provider)
    provider->lpVtbl->Release(provider);
  if (desktop)
    ((IUnknown *)desktop)->lpVtbl->Release((IUnknown *)desktop);
  if (windows)
    windows->lpVtbl->Release(windows);
}
void mainCRTStartup(void) {
  check(CoInitializeEx(0, COINIT_APARTMENTTHREADED) == S_OK, "initialize apartment");
  FOLDER folder = {&folder_vt, 1};
  OWNER owner = {&owner_vt, 1, &folder};
  IDispatch *view = 0;
  check(CoCreateInstance(&CLSID_ShellFolderView, 0, CLSCTX_INPROC_SERVER, &IID_IDispatch,
                         (void **)&view) == S_OK &&
            view,
        "activate ShellFolderView");
  SERVICE *service = 0;
  check(view && ((IUnknown *)view)->lpVtbl->QueryInterface((IUnknown *)view, &service_iid, (void **)&service) == S_OK &&
            service,
        "view exposes IShellService");
  if (service)
    check(service->vt->SetOwner(service, (IUnknown *)&owner) == S_OK, "set the shell owner");
  IDispatch *from = 0, *application = 0;
  check(view && ((IShellFolderViewDual *)view)->lpVtbl->get_Folder((IShellFolderViewDual *)view, &from) == S_OK &&
            from == (IDispatch *)&folder,
        "get_Folder asks the owner folder view");
  check(folder.refs == 2, "returned folder carries its own reference");
  check(view && ((IShellFolderViewDual *)view)->lpVtbl->get_Application(
                     (IShellFolderViewDual *)view, &application) == S_OK &&
            application,
        "get_Application returns Shell.Application");
  check(owner.refs == 2, "service holds the owner it was given");
  if (service)
    check(service->vt->SetOwner(service, 0) == S_OK && owner.refs == 1,
          "clearing the owner releases it");
  if (from)
    ((IUnknown *)from)->lpVtbl->Release((IUnknown *)from);
  if (application)
    ((IUnknown *)application)->lpVtbl->Release((IUnknown *)application);
  if (service)
    service->vt->Release(service);
  if (view)
    ((IUnknown *)view)->lpVtbl->Release((IUnknown *)view);
  check(folder.refs == 1, "all folder references released");
  check(owner.refs == 1, "all owner references released");
  desktop_view();
  CoUninitialize();
  check(!failures, "BATCH9D AUTOMATION VIEW REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
