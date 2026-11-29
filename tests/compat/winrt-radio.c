#include <mime/win32/winrt_async.h>

/* Expected Windows ABI, independent of combase's Radio declarations. */
MIME_DEFINE_GUID(IID_RadioStaticsABI, 0x5FB6A12E, 0x67CB, 0x46AE, 0xAA, 0xE9, 0x65, 0x91, 0x9F, 0x86, 0xEF, 0xF4);
MIME_DEFINE_GUID(IID_RadioAsyncABI, 0x040B54A1, 0x203E, 0x58F5, 0x94, 0x3F, 0xC1, 0xCC, 0xA8, 0x6B, 0xD5, 0x32);
MIME_DEFINE_GUID(IID_RadioViewABI, 0x65066C36, 0x090B, 0x5466, 0xB8, 0xE5, 0xE7, 0x56, 0x5D, 0xC3, 0x41, 0x75);
MIME_DEFINE_GUID(IID_RadioIterableABI, 0xE82500AF, 0x1F53, 0x504E, 0xB8, 0xBE, 0xDA, 0xC4, 0xFB, 0xB6, 0x90, 0x84);
MIME_DEFINE_GUID(IID_RadioIteratorABI, 0xCF37EDE7, 0xEAEC, 0x5B8F, 0xAD, 0x31, 0x4D, 0x51, 0xAB, 0xD9, 0xDB, 0x05);
MIME_DEFINE_GUID(IID_RadioCompletedABI, 0xD30691E6, 0x60A0, 0x59C9, 0x89, 0x65, 0x5B, 0xBE, 0x28, 0x2E, 0x82, 0x08);

/* Use the same method order as Windows.Devices.Radios.IRadioStatics (slots 6–9). */
typedef struct IRadioProbe IRadioProbe;
#define IRadioProbe_METHODS(T)                                                                                         \
    MIME_INSPECTABLE_METHODS(T)                                                                                        \
    HRESULT(STDMETHODCALLTYPE *GetRadiosAsync)(T *This, IAsyncOperation **operation);                                   \
    HRESULT(STDMETHODCALLTYPE *GetDeviceSelector)(T *This, HSTRING *selector);                                          \
    HRESULT(STDMETHODCALLTYPE *FromIdAsync)(T *This, HSTRING id, IAsyncOperation **operation);                          \
    HRESULT(STDMETHODCALLTYPE *RequestAccessAsync)(T *This, IAsyncOperation **operation);
MIME_COM_INTERFACE(IRadioProbe)

static unsigned failures;
static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static ULONG refs = 1, calls;
static IInspectable *completed_operation;
static AsyncStatus completed_status;

static ULONG STDMETHODCALLTYPE handler_addref(IAsyncCompletedHandler *This) { return ++refs; }
static ULONG STDMETHODCALLTYPE handler_release(IAsyncCompletedHandler *This) { return --refs; }

static HRESULT STDMETHODCALLTYPE handler_query(IAsyncCompletedHandler *This, REFIID iid, void **out)
{
    *out = nullptr;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_RadioCompletedABI))
        return E_NOINTERFACE;
    *out = This;
    handler_addref(This);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE handler_invoke(IAsyncCompletedHandler *This, IInspectable *operation, AsyncStatus status)
{
    calls++;
    completed_operation = operation;
    completed_status = status;
    return S_OK;
}

static const IAsyncCompletedHandlerVtbl handler_vtbl = {handler_query, handler_addref, handler_release, handler_invoke};
static IAsyncCompletedHandler handler = {&handler_vtbl};

static void test_view(IVectorViewPtr *view)
{
    UINT32 count = 1, index = 1;
    BOOLEAN found = TRUE;
    void *item = (void *)1, *items[1] = {nullptr};
    check(view->lpVtbl->get_Size(view, &count) == S_OK && count == 0, "no guest radio is exposed");
    check(view->lpVtbl->GetAt(view, 0, &item) == E_BOUNDS && !item, "empty view GetAt is out of bounds");
    check(view->lpVtbl->IndexOf(view, nullptr, &index, &found) == S_OK && !found && !index, "empty view IndexOf not found");
    check(view->lpVtbl->GetMany(view, 0, 1, items, &count) == S_OK && !count && !items[0], "empty view GetMany at end");
    check(view->lpVtbl->GetMany(view, 1, 1, items, &count) == E_BOUNDS, "empty view GetMany past end");

    IIterableAny *iterable = nullptr;
    HRESULT hr = view->lpVtbl->QueryInterface(view, &IID_RadioIterableABI, (void **)&iterable);
    check(hr == S_OK && iterable, "exact IIterable<Radio> IID");
    if (!iterable)
        return;
    IIteratorAny *iterator = nullptr, *typed = nullptr;
    hr = iterable->lpVtbl->First(iterable, &iterator);
    check(hr == S_OK && iterator, "empty iterable still returns an iterator");
    iterable->lpVtbl->Release(iterable);
    if (!iterator)
        return;
    hr = iterator->lpVtbl->QueryInterface(iterator, &IID_RadioIteratorABI, (void **)&typed);
    check(hr == S_OK && typed, "exact IIterator<Radio> IID");
    if (typed)
        typed->lpVtbl->Release(typed);
    check(iterator->lpVtbl->get_HasCurrent(iterator, &found) == S_OK && !found, "iterator starts at end");
    item = (void *)1;
    check(iterator->lpVtbl->get_Current(iterator, &item) == E_BOUNDS && !item, "empty iterator has no current item");
    check(iterator->lpVtbl->MoveNext(iterator, &found) == S_OK && !found, "empty iterator cannot advance");
    count = 1;
    check(iterator->lpVtbl->GetMany(iterator, 1, items, &count) == S_OK && !count && !items[0], "empty iterator GetMany");
    iterator->lpVtbl->Release(iterator);
}

static void test_operation(IAsyncOperation *op)
{
    IAsyncOperation *typed = nullptr;
    IAsyncInfo *info = nullptr;
    HRESULT hr = op->lpVtbl->QueryInterface(op, &IID_RadioAsyncABI, (void **)&typed);
    check(hr == S_OK && typed, "exact IAsyncOperation<IVectorView<Radio>> IID");
    if (typed)
        typed->lpVtbl->Release(typed);
    hr = op->lpVtbl->QueryInterface(op, &IID_IAsyncInfo, (void **)&info);
    check(hr == S_OK && info, "IAsyncInfo is available");
    if (info) {
        AsyncStatus status = AsyncStatus_Started;
        HRESULT error = E_FAIL;
        check(info->lpVtbl->get_Status(info, &status) == S_OK && status == AsyncStatus_Completed &&
              info->lpVtbl->get_ErrorCode(info, &error) == S_OK && error == S_OK, "enumeration completed without error");
        info->lpVtbl->Release(info);
    }
    check(op->lpVtbl->put_Completed(op, &handler) == S_OK && calls == 1 && completed_status == AsyncStatus_Completed &&
          completed_operation == (IInspectable *)op, "late completion handler is called once with the operation and status");

    IVectorViewPtr *view = nullptr;
    hr = op->lpVtbl->GetResults(op, &view);
    check(hr == S_OK && view, "GetResults returns a non-null vector view");
    op->lpVtbl->Release(op);
    check(refs == 1, "operation releases completion handler");
    if (view) {
        IVectorViewPtr *typed_view = nullptr;
        hr = view->lpVtbl->QueryInterface(view, &IID_RadioViewABI, (void **)&typed_view);
        check(hr == S_OK && typed_view, "exact IVectorView<Radio> IID");
        if (typed_view)
            typed_view->lpVtbl->Release(typed_view);
        test_view(view);
        view->lpVtbl->Release(view);
    }
}

void mainCRTStartup(void)
{
    static const WCHAR name[] = L"Windows.Devices.Radios.Radio";
    HSTRING cls = nullptr;
    if (FAILED(WindowsCreateString(name, RTL_NUMBER_OF(name) - 1, &cls)))
        ExitProcess(2);
    IRadioProbe *statics = nullptr;
    HRESULT hr = RoGetActivationFactory(cls, &IID_RadioStaticsABI, (void **)&statics);
    check(hr == S_OK && statics, "activate exact IRadioStatics IID");
    if (statics) {
        IUnknown *agile = nullptr;
        hr = statics->lpVtbl->QueryInterface(statics, &IID_IAgileObject, (void **)&agile);
        check(hr == S_OK && agile, "factory is agile");
        if (agile)
            agile->lpVtbl->Release(agile);

        check(statics->lpVtbl->GetRadiosAsync(statics, nullptr) == E_POINTER, "null operation output is rejected");
        IAsyncOperation *op = nullptr;
        hr = statics->lpVtbl->GetRadiosAsync(statics, &op);
        check(hr == S_OK && op, "GetRadiosAsync returns an operation");
        if (op)
            test_operation(op);

        HSTRING selector = (HSTRING)1;
        check(statics->lpVtbl->GetDeviceSelector(statics, &selector) == E_NOTIMPL && !selector, "no fake selector");
        op = (IAsyncOperation *)1;
        check(statics->lpVtbl->FromIdAsync(statics, cls, &op) == E_NOTIMPL && !op, "lookup cannot invent a radio");
        op = (IAsyncOperation *)1;
        check(statics->lpVtbl->RequestAccessAsync(statics, &op) == E_NOTIMPL && !op, "no consent broker or access grant");
        statics->lpVtbl->Release(statics);
    }
    IInspectable *instance = (IInspectable *)1;
    check(RoActivateInstance(cls, &instance) == E_NOTIMPL && !instance, "no default Radio instance");
    WindowsDeleteString(cls);
    if (!failures)
        check(TRUE, "WINRT RADIO REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
