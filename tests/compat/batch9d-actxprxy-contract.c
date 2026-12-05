#include <mime/win32/rpcproxy.h>
#include <mime/win32/shobjidl.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

static const CLSID proxy_clsid = {0xc90250f3,0x4d7d,0x4991,{0x9b,0x69,0xa5,0xc5,0xbc,0x1c,0x2a,0xe6}};
static const WCHAR proxy_key[] = L"CLSID\\{C90250F3-4D7D-4991-9B69-A5C5BC1C2AE6}\\InprocServer32";
static unsigned failures;
static DWORD owner_thread;

static void check(BOOL ok, const char *label)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, label, lstrlenA(label), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static BOOL uses_proxy_dll(HMODULE module)
{
    WCHAR registered[MAX_PATH], actual[MAX_PATH];
    DWORD size = sizeof(registered);
    HKEY key;
    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, proxy_key, 0, KEY_QUERY_VALUE, &key))
        return FALSE;
    LONG result = RegQueryValueExW(key, nullptr, nullptr, nullptr, (BYTE *)registered, &size);
    RegCloseKey(key);
    return !result && GetModuleFileNameW(module, actual, ARRAYSIZE(actual)) &&
           !lstrcmpiW(registered, actual);
}

static ULONG STDMETHODCALLTYPE sink_add_ref(IFileDialogControlEvents *self) { return 2; }
static ULONG STDMETHODCALLTYPE sink_release(IFileDialogControlEvents *self) { return 1; }
static HRESULT STDMETHODCALLTYPE sink_query(IFileDialogControlEvents *self, REFIID iid, void **out)
{
    *out = nullptr;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IFileDialogControlEvents))
        return E_NOINTERFACE;
    *out = self;
    sink_add_ref(self);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE sink_item(IFileDialogControlEvents *self, IFileDialogCustomize *sender,
                                            DWORD id, DWORD item)
{
    return GetCurrentThreadId() == owner_thread && id == 0x293 && item == 0xf1234567 ? S_OK : E_FAIL;
}

static HRESULT STDMETHODCALLTYPE sink_button(IFileDialogControlEvents *self, IFileDialogCustomize *sender, DWORD id)
{
    return GetCurrentThreadId() == owner_thread && id == 0x12349 ? S_OK : E_FAIL;
}

static HRESULT STDMETHODCALLTYPE sink_toggle(IFileDialogControlEvents *self, IFileDialogCustomize *sender,
                                              DWORD id, BOOL checked)
{
    return GetCurrentThreadId() == owner_thread && id == 43 && checked ? S_OK : E_FAIL;
}

static const IFileDialogControlEventsVtbl sink_vtbl = {
    sink_query, sink_add_ref, sink_release, sink_item, sink_button, sink_toggle, sink_button
};
static IFileDialogControlEvents sink = { &sink_vtbl };

static HRESULT start_marshal(REFIID iid, IUnknown *object, IStream **out)
{
    HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, out);
    if (FAILED(hr))
        return hr;
    hr = CoMarshalInterface(*out, iid, object, MSHCTX_LOCAL, nullptr, MSHLFLAGS_NORMAL);
    if (SUCCEEDED(hr)) {
        LARGE_INTEGER zero = {};
        hr = (*out)->lpVtbl->Seek(*out, zero, STREAM_SEEK_SET, nullptr);
    }
    if (FAILED(hr)) {
        (*out)->lpVtbl->Release(*out);
        *out = nullptr;
    }
    return hr;
}

typedef struct CROSS_CALL {
    IStream *Dialog;
    IStream *Events;
    HRESULT CancelLabel;
    HRESULT NavigationRoot;
    HRESULT Item;
    HRESULT Button;
    HRESULT Toggle;
    HRESULT Activating;
} CROSS_CALL;

static DWORD WINAPI invoke_other_apartment(void *argument)
{
    CROSS_CALL *call = argument;
    HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(init))
        return 1;
    IFileDialog2 *dialog = nullptr;
    if (call->Dialog && SUCCEEDED(CoUnmarshalInterface(call->Dialog, &IID_IFileDialog2, (void **)&dialog))) {
        call->CancelLabel = dialog->lpVtbl->SetCancelButtonLabel(dialog, L"Close proxy test");
        IShellItem *root = nullptr;
        call->NavigationRoot = SHCreateItemFromParsingName(L"C:\\Windows", nullptr, &IID_IShellItem, (void **)&root);
        if (SUCCEEDED(call->NavigationRoot))
            call->NavigationRoot = dialog->lpVtbl->SetNavigationRoot(dialog, root);
        if (root)
            root->lpVtbl->Release(root);
        dialog->lpVtbl->Base.Release((IFileDialog *)dialog);
    }
    IFileDialogControlEvents *events = nullptr;
    if (call->Events && SUCCEEDED(CoUnmarshalInterface(call->Events, &IID_IFileDialogControlEvents, (void **)&events))) {
        call->Item = events->lpVtbl->OnItemSelected(events, nullptr, 0x293, 0xf1234567);
        call->Button = events->lpVtbl->OnButtonClicked(events, nullptr, 0x12349);
        call->Toggle = events->lpVtbl->OnCheckButtonToggled(events, nullptr, 43, TRUE);
        call->Activating = events->lpVtbl->OnControlActivating(events, nullptr, 0x12349);
        events->lpVtbl->Release(events);
    }
    CoUninitialize();
    return 0;
}

static void wait_for_calls(HANDLE thread)
{
    ULONGLONG end = GetTickCount64() + 10000;
    while (GetTickCount64() < end) {
        DWORD wait = MsgWaitForMultipleObjects(1, &thread, FALSE, 50, QS_ALLINPUT);
        if (wait == WAIT_OBJECT_0)
            return;
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            DispatchMessageW(&msg);
    }
    check(FALSE, "proxy calls finish while STA dispatches");
    ExitProcess(1);
}

void mainCRTStartup(void)
{
    owner_thread = GetCurrentThreadId();
    check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED) == S_OK, "create owner STA");
    HMODULE module = LoadLibraryW(L"actxprxy.dll");
    typedef HRESULT (WINAPI *REGISTER_PROXY)(void);
    REGISTER_PROXY register_proxy = module ? (REGISTER_PROXY)GetProcAddress(module, "DllRegisterServer") : nullptr;
    check(register_proxy && register_proxy() == S_OK, "self proxy registration");
    if (module)
        check(uses_proxy_dll(module), "proxy CLSID registration identifies ActXPrxy DLL");
    CLSID clsid;
    check(CoGetPSClsid(&IID_IFileDialog2, &clsid) == S_OK && IsEqualCLSID(&clsid, &proxy_clsid),
          "IFileDialog2 proxy/stub class");
    check(CoGetPSClsid(&IID_IFileDialogControlEvents, &clsid) == S_OK && IsEqualCLSID(&clsid, &proxy_clsid),
          "IFileDialogControlEvents proxy/stub class");

    IFileDialog2 *dialog = nullptr;
    CROSS_CALL call = {.CancelLabel = E_FAIL, .NavigationRoot = E_FAIL, .Item = E_FAIL,
                       .Button = E_FAIL, .Toggle = E_FAIL, .Activating = E_FAIL};
    check(CoCreateInstance(&CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, &IID_IFileDialog2,
                           (void **)&dialog) == S_OK && dialog, "create apartment-bound IFileDialog2");
    if (dialog)
        check(start_marshal(&IID_IFileDialog2, (IUnknown *)dialog, &call.Dialog) == S_OK, "marshal dialog interface");
    check(start_marshal(&IID_IFileDialogControlEvents, (IUnknown *)&sink, &call.Events) == S_OK,
          "marshal callback interface");
    if (call.Dialog && call.Events) {
        HANDLE thread = CreateThread(nullptr, 0, invoke_other_apartment, &call, 0, nullptr);
        check(thread != nullptr, "start MTA caller");
        if (thread) {
            wait_for_calls(thread);
            CloseHandle(thread);
        }
        check(call.CancelLabel == S_OK, "proxy transfers cancel label to dialog STA");
        check(call.NavigationRoot == S_OK, "proxy transfers actual shell item to dialog STA");
        check(call.Item == S_OK && call.Button == S_OK && call.Toggle == S_OK && call.Activating == S_OK,
              "all control-event methods preserve arguments and dispatch on owner STA");
    }
    if (dialog)
        dialog->lpVtbl->Base.Release((IFileDialog *)dialog);
    if (call.Dialog)
        call.Dialog->lpVtbl->Release(call.Dialog);
    if (call.Events)
        call.Events->lpVtbl->Release(call.Events);
    CoUninitialize();
    check(!failures, "BATCH9D ACTXPRXY REGRESSION PASS");
    ExitProcess(failures != 0);
}
