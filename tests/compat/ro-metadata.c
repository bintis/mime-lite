#include <mime/win32/roapi.h>

static unsigned failures;
static void check(BOOL ok, const char *name)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, name, lstrlenA(name), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static HSTRING string(PCWSTR raw)
{
    HSTRING result = nullptr;
    if (FAILED(WindowsCreateString(raw, lstrlenW(raw), &result)))
        ExitProcess(2);
    return result;
}

static void dispose(DWORD count, HSTRING *values)
{
    for (DWORD i = 0; i < count; ++i)
        WindowsDeleteString(values[i]);
    CoTaskMemFree(values);
}

void mainCRTStartup(void)
{
    HMODULE api = LoadLibraryW(L"api-ms-win-ro-typeresolution-l1-1-0.dll");
    typeof(RoResolveNamespace) *resolve = api ? (void *)GetProcAddress(api, "RoResolveNamespace") : nullptr;
    check(resolve != nullptr, "API set resolves RoResolveNamespace");
    if (!resolve)
        ExitProcess(1);

    WCHAR base[MAX_PATH], dir[MAX_PATH], file[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, base, MAX_PATH);
    if (!n || n >= MAX_PATH - 32)
        ExitProcess(2);
    while (n && base[n - 1] != L'\\')
        n--;
    base[n] = 0;
    if (!GetTempFileNameW(base, L"wmd", 0, dir) || !DeleteFileW(dir) || !CreateDirectoryW(dir, nullptr))
        ExitProcess(2);
    lstrcpyW(file, dir);
    lstrcatW(file, L"\\Example.UI.winmd");
    HANDLE f = CreateFileW(file, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        RemoveDirectoryW(dir);
        ExitProcess(2);
    }
    CloseHandle(f);

    HSTRING directory = string(dir), ns = string(L"Example.UI.Notifications");
    DWORD count;
    HSTRING *values;
    HRESULT hr = resolve(ns, directory, 1, &directory, &count, &values, nullptr, nullptr);
    check(hr == S_OK && count == 1 && !lstrcmpiW(WindowsGetStringRawBuffer(values[0], nullptr), file),
          "find ancestor metadata file once; return full path");
    dispose(count, values);
    WindowsDeleteString(ns);

    ns = string(L"Example");
    hr = resolve(ns, directory, 0, nullptr, nullptr, nullptr, &count, &values);
    check(hr == S_OK && count == 1 && !lstrcmpiW(WindowsGetStringRawBuffer(values[0], nullptr), L"Example.UI"),
          "derive direct child hint from file name");
    dispose(count, values);
    WindowsDeleteString(ns);

    ns = string(L"Example.UIOther");
    hr = resolve(ns, directory, 0, nullptr, &count, &values, nullptr, nullptr);
    check(hr == (HRESULT)0x8000000f && !count && !values, "require a namespace component boundary");
    WindowsDeleteString(ns);
    check(resolve(nullptr, directory, 0, nullptr, &count, &values, nullptr, nullptr) == E_INVALIDARG &&
              !count && !values, "reject a file request with an empty namespace");
    WindowsDeleteString(directory);
    check(DeleteFileW(file) && RemoveDirectoryW(dir), "fixture cleanup");

    HMODULE types = LoadLibraryExW(L"WinTypes.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    typeof(RoParseTypeName) *parse = api ? (void *)GetProcAddress(api, "RoParseTypeName") : nullptr;
    check(types && (void *)GetProcAddress(types, "RoResolveNamespace") == (void *)resolve,
          "named WinTypes DLL shares the resolver used by the API set");
    check(parse != nullptr, "API set resolves RoParseTypeName");
    if (parse) {
        HSTRING text = string(L"Example.IMap`2<Example.IVector`1<String>, String>");
        hr = parse(text, &count, &values);
        check(hr == S_OK && count == 4 &&
              !lstrcmpW(WindowsGetStringRawBuffer(values[0], nullptr), L"Example.IMap`2") &&
              !lstrcmpW(WindowsGetStringRawBuffer(values[1], nullptr), L"Example.IVector`1") &&
              !lstrcmpW(WindowsGetStringRawBuffer(values[2], nullptr), L"String") &&
              !lstrcmpW(WindowsGetStringRawBuffer(values[3], nullptr), L"String"),
              "flatten nested type names in preorder without deduplicating their arguments");
        dispose(count, values);
        WindowsDeleteString(text);
        text = string(L"Example.IMap`2<String>");
        check(parse(text, &count, &values) == (HRESULT)0x80000011 && !count && !values,
              "reject type argument count mismatch");
        WindowsDeleteString(text);
    }
    check(!failures, "RO METADATA REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
