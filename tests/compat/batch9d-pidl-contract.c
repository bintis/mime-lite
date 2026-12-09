#include <mime/win32/shobjidl.h>
#include <mime/win32/winbase.h>

typedef struct BIND_DATA {
    IFileSystemBindData Interface;
    LONG References;
    WIN32_FIND_DATAW Data;
} BIND_DATA;
static unsigned failures;

static void check(BOOL ok, const char *label)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, label, lstrlenA(label), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static ULONG STDMETHODCALLTYPE bind_add_ref(IFileSystemBindData *self)
{
    return InterlockedIncrement(&((BIND_DATA *)self)->References);
}

static ULONG STDMETHODCALLTYPE bind_release(IFileSystemBindData *self)
{
    return InterlockedDecrement(&((BIND_DATA *)self)->References);
}

static HRESULT STDMETHODCALLTYPE bind_query(IFileSystemBindData *self, REFIID iid, void **out)
{
    *out = nullptr;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IFileSystemBindData))
        return E_NOINTERFACE;
    *out = self;
    bind_add_ref(self);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE bind_set(IFileSystemBindData *self, const WIN32_FIND_DATAW *find)
{
    ((BIND_DATA *)self)->Data = *find;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE bind_get(IFileSystemBindData *self, WIN32_FIND_DATAW *find)
{
    *find = ((BIND_DATA *)self)->Data;
    return S_OK;
}

static const IFileSystemBindDataVtbl bind_vtbl = {bind_query, bind_add_ref, bind_release, bind_set, bind_get};

static void attributes(IShellItem *item, const WCHAR *path, BOOL folder)
{
    const SFGAOF common = SFGAO_FILESYSTEM | SFGAO_CANCOPY | SFGAO_CANLINK | SFGAO_DROPTARGET |
                          SFGAO_HASPROPSHEET | SFGAO_READONLY | SFGAO_HIDDEN;
    const SFGAOF expected = common | (folder ? SFGAO_FOLDER | SFGAO_STORAGE | SFGAO_FILESYSANCESTOR |
                                                SFGAO_STORAGEANCESTOR : SFGAO_STREAM);
    const SFGAOF opposite = folder ? SFGAO_STREAM : SFGAO_FOLDER;
    SFGAOF got = 0;
    check(item->lpVtbl->GetAttributes(item, expected, &got) == S_OK && got == expected,
          "missing item reports retained type, readonly and hidden bits");
    got = 0;
    check(item->lpVtbl->GetAttributes(item, expected | opposite, &got) == S_FALSE && got == expected,
          "missing item does not indicate the opposite type");
    check(item->lpVtbl->GetAttributes(item, SFGAO_VALIDATE | expected, &got) == E_FAIL && got == expected,
          "validation reports the filesystem object still does not exist");
    WCHAR *item_path = nullptr;
    check(item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &item_path) == S_OK &&
          item_path && !lstrcmpiW(item_path, path), "missing item preserves filesystem path");
    CoTaskMemFree(item_path);
}

static void described_item(const WCHAR *path, BOOL directory)
{
    IBindCtx *context = nullptr;
    BIND_DATA bind = {.Interface = {&bind_vtbl}, .References = 1};
    bind.Data.dwFileAttributes = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN |
                                 (directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE);
    check(CreateBindCtx(0, &context) == S_OK && context, "create bind context");
    if (!context)
        return;
    check(context->lpVtbl->RegisterObjectParam(context, (WCHAR *)STR_FILE_SYS_BIND_DATA,
                                               (IUnknown *)&bind) == S_OK, "register real IFileSystemBindData");
    PIDLIST_ABSOLUTE pidl = nullptr;
    check(SHParseDisplayName(path, context, &pidl, 0, nullptr) == S_OK && pidl, "parse missing item into a PIDL");
    context->lpVtbl->Release(context);
    check(bind.References == 1, "PIDL works after releasing bind data");
    if (!pidl)
        return;
    bind.Data.dwFileAttributes = 0;
    IShellItem *item = nullptr;
    check(SHCreateItemFromIDList(pidl, &IID_IShellItem, (void **)&item) == S_OK && item, "create item from saved PIDL");
    if (item) {
        attributes(item, path, directory);
        item->lpVtbl->Release(item);
    }
    PCIDLIST_ABSOLUTE lists[] = {pidl};
    IShellItemArray *array = nullptr;
    check(SHCreateShellItemArrayFromIDLists(1, lists, &array) == S_OK && array, "construct array from frozen PIDL");
    CoTaskMemFree(pidl);
    if (!array)
        return;
    item = nullptr;
    check(array->lpVtbl->GetItemAt(array, 0, &item) == S_OK && item, "array returns a usable clone");
    if (item) {
        attributes(item, path, directory);
        item->lpVtbl->Release(item);
    }
    IShellItem *marker = (IShellItem *)(UINT_PTR)1;
    check(array->lpVtbl->GetItemAt(array, 1, &marker) == E_FAIL && marker == (IShellItem *)(UINT_PTR)1,
          "out-of-range lookup returns E_FAIL and keeps output untouched");
    array->lpVtbl->Release(array);
}

void mainCRTStartup(void)
{
    check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED) == S_OK, "initialize COM");
    WCHAR directory[MAX_PATH], path[MAX_PATH];
    BOOL disposable = GetTempPathW(ARRAYSIZE(directory), directory) &&
                      GetTempFileNameW(directory, L"MP9", 0, path) && DeleteFileW(path);
    check(disposable, "unique missing path in isolated guest");
    if (disposable) {
        IShellItem *item = nullptr;
        check(FAILED(SHCreateItemFromParsingName(path, nullptr, &IID_IShellItem, (void **)&item)) && !item,
              "plain parsing refuses a missing path");
        described_item(path, FALSE);
        described_item(path, TRUE);
        IBindCtx *context = nullptr;
        check(CreateBindCtx(0, &context) == S_OK && context, "create STGM_CREATE context");
        if (context) {
            BIND_OPTS options = {.cbStruct = sizeof(options), .grfMode = STGM_CREATE};
            check(context->lpVtbl->SetBindOptions(context, &options) == S_OK &&
                  SHCreateItemFromParsingName(path, context, &IID_IShellItem, (void **)&item) == S_OK && item,
                  "STGM_CREATE describes a missing normal file");
            if (item) {
                SFGAOF flags = 0;
                check(item->lpVtbl->GetAttributes(item, SFGAO_STREAM | SFGAO_HIDDEN | SFGAO_READONLY, &flags) == S_FALSE &&
                      flags == SFGAO_STREAM, "STGM_CREATE file does not inherit hidden or readonly flags");
                item->lpVtbl->Release(item);
            }
            context->lpVtbl->Release(context);
        }
        check(GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES, "all tests leave the path nonexistent");
    }
    CoUninitialize();
    check(!failures, "BATCH9D PIDL REGRESSION PASS");
    ExitProcess(failures != 0);
}
