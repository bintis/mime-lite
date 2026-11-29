/* WinRT namespace discovery. The CLR reads the returned WinMD files itself. */
#include "combase_private.h"

#define RO_E_METADATA_NAME_NOT_FOUND ((HRESULT)0x8000000f)

struct names {
    DWORD count, capacity;
    HSTRING *values;
};

static BOOL equal_prefix(PCWSTR a, PCWSTR b, UINT32 len)
{
    return !len || CompareStringOrdinal(a, len, b, len, TRUE) == CSTR_EQUAL;
}

static HRESULT append(struct names *list, PCWSTR name, UINT32 len, BOOL unique)
{
    if (unique) {
        for (DWORD i = 0; i < list->count; i++) {
            UINT32 n;
            PCWSTR existing = WindowsGetStringRawBuffer(list->values[i], &n);
            if (n == len && equal_prefix(existing, name, n))
                return S_OK;
        }
    }
    if (list->count == list->capacity) {
        if (list->capacity > 0x7fffffff / sizeof(HSTRING))
            return E_OUTOFMEMORY;
        DWORD capacity = list->capacity ? list->capacity * 2 : 8;
        HSTRING *values = CbAlloc(capacity * sizeof(*values));
        if (!values)
            return E_OUTOFMEMORY;
        if (list->count)
            memcpy(values, list->values, list->count * sizeof(*values));
        CbFree(list->values);
        list->values = values;
        list->capacity = capacity;
    }
    HRESULT hr = WindowsCreateString(name, len, &list->values[list->count]);
    if (SUCCEEDED(hr))
        list->count++;
    return hr;
}

static void dispose(struct names *list)
{
    for (DWORD i = 0; i < list->count; i++)
        WindowsDeleteString(list->values[i]);
    CbFree(list->values);
}

static HRESULT scan(PCWSTR directory, PCWSTR name, UINT32 len, struct names *paths, struct names *children)
{
    WCHAR path[MAX_PATH];
    DWORD prefix = GetFullPathNameW(directory, RTL_NUMBER_OF(path), path, nullptr);
    if (!prefix)
        return HRESULT_FROM_WIN32(GetLastError());
    if (prefix + RTL_NUMBER_OF(L"\\*.winmd") > RTL_NUMBER_OF(path))
        return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
    if (path[prefix - 1] != L'\\')
        path[prefix++] = L'\\';
    wcscpy(path + prefix, L"*.winmd");
    WIN32_FIND_DATAW find;
    HANDLE enum_files = FindFirstFileW(path, &find);
    if (enum_files == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? S_OK : HRESULT_FROM_WIN32(error);
    }
    HRESULT hr = S_OK;
    do {
        PCWSTR file = find.cFileName;
        UINT32 total = (UINT32)wcslen(file);
        if ((find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || total <= 6 ||
            !equal_prefix(file + total - 6, L".winmd", 6))
            continue;
        UINT32 stem = total - 6;
        /* For example Windows.UI.winmd is a candidate for Windows.UI.Notifications. */
        if (paths && stem <= len && (stem == len || name[stem] == L'.') && equal_prefix(file, name, stem) &&
            prefix + total < RTL_NUMBER_OF(path)) {
            wcscpy(path + prefix, file);
            hr = append(paths, path, prefix + total, TRUE);
        } else if (children && len < stem && (!len || (file[len] == L'.' && equal_prefix(file, name, len)))) {
            /* Child namespace hints are derived from file names, not from metadata type tables. */
            UINT32 end = len ? len + 1 : 0;
            while (end < stem && file[end] != L'.')
                end++;
            if (end > (len ? len + 1 : 0))
                hr = append(children, file, end, TRUE);
        }
    } while (SUCCEEDED(hr) && FindNextFileW(enum_files, &find));
    if (SUCCEEDED(hr) && GetLastError() != ERROR_NO_MORE_FILES)
        hr = HRESULT_FROM_WIN32(GetLastError());
    FindClose(enum_files);
    return hr;
}

ROAPI HRESULT WINAPI RoResolveNamespace(HSTRING name, HSTRING windows_metadata_dir, DWORD package_count,
                                       const HSTRING *package_dirs, DWORD *path_count, HSTRING **path_values,
                                       DWORD *child_count, HSTRING **child_values)
{
    if (path_count)
        *path_count = 0;
    if (path_values)
        *path_values = nullptr;
    if (child_count)
        *child_count = 0;
    if (child_values)
        *child_values = nullptr;
    UINT32 len;
    PCWSTR ns = WindowsGetStringRawBuffer(name, &len);
    BOOL has_null;
    if ((!path_values && !child_values) || (!!path_count != !!path_values) || (!!child_count != !!child_values) ||
        (!len && path_values) || FAILED(WindowsStringHasEmbeddedNull(name, &has_null)) || has_null)
        return E_INVALIDARG;

    WCHAR system[MAX_PATH];
    PCWSTR directory = WindowsGetStringRawBuffer(windows_metadata_dir, nullptr);
    if (*directory) {
        if (FAILED(WindowsStringHasEmbeddedNull(windows_metadata_dir, &has_null)) || has_null)
            return E_INVALIDARG;
    } else {
        PCWSTR suffix = L"\\System32\\WinMetadata";
#ifdef __i386__
        BOOL wow;
        if (IsWow64Process(GetCurrentProcess(), &wow) && wow)
            suffix = L"\\Sysnative\\WinMetadata";
#endif
        UINT n = GetWindowsDirectoryW(system, RTL_NUMBER_OF(system));
        if (!n || n >= RTL_NUMBER_OF(system) || n + wcslen(suffix) >= RTL_NUMBER_OF(system))
            return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
        wcscpy(system + n, suffix);
        directory = system;
    }

    struct names paths = {}, children = {};
    struct names *p = path_values ? &paths : nullptr, *c = child_values ? &children : nullptr;
    HRESULT hr = scan(directory, ns, len, p, c);
    for (DWORD i = 0; SUCCEEDED(hr) && package_dirs && i < package_count; i++) {
        HSTRING dir = package_dirs[i];
        if (FAILED(WindowsStringHasEmbeddedNull(dir, &has_null)) || has_null) {
            hr = E_INVALIDARG;
            break;
        }
        if (!WindowsIsStringEmpty(dir))
            hr = scan(WindowsGetStringRawBuffer(dir, nullptr), ns, len, p, c);
    }
    if (FAILED(hr) || (!paths.count && !children.count)) {
        dispose(&paths);
        dispose(&children);
        return FAILED(hr) ? hr : RO_E_METADATA_NAME_NOT_FOUND;
    }
    /* Mime's CoTaskMemFree uses the same process heap as CbAlloc. */
    if (p) {
        *path_count = paths.count;
        *path_values = paths.values;
    }
    if (c) {
        *child_count = children.count;
        *child_values = children.values;
    }
    return S_OK;
}

#define RO_E_METADATA_INVALID_TYPE_FORMAT ((HRESULT)0x80000011)

static BOOL space(WCHAR ch)
{
    return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
}

static HRESULT parse_type(PCWSTR *cursor, struct names *parts, UINT32 depth)
{
    PCWSTR p = *cursor;
    while (space(*p))
        p++;
    PCWSTR start = p;
    while (*p && *p != L'`' && *p != L',' && *p != L'<' && *p != L'>')
        p++;
    PCWSTR end = p;
    while (end > start && space(end[-1]))
        end--;
    if (end == start || *p == L'<' || depth == 64)
        return RO_E_METADATA_INVALID_TYPE_FORMAT;
    UINT32 arity = 0;
    BOOL generic = *p == L'`';
    if (generic) {
        if (end != p)
            return RO_E_METADATA_INVALID_TYPE_FORMAT;
        p++;
        while (*p >= L'0' && *p <= L'9') {
            unsigned digit = *p++ - L'0';
            if (arity > (0xffffffffU - digit) / 10)
                return RO_E_METADATA_INVALID_TYPE_FORMAT;
            arity = arity * 10 + digit;
        }
        end = p;
        if (!arity || *p++ != L'<')
            return RO_E_METADATA_INVALID_TYPE_FORMAT;
    }
    HRESULT hr = append(parts, start, (UINT32)(end - start), FALSE);
    if (FAILED(hr))
        return hr;
    for (UINT32 i = 0; i < arity; i++) {
        hr = parse_type(&p, parts, depth + 1);
        if (FAILED(hr))
            return hr;
        if (*p++ != (i + 1 == arity ? L'>' : L','))
            return RO_E_METADATA_INVALID_TYPE_FORMAT;
    }
    while (space(*p))
        p++;
    *cursor = p;
    return S_OK;
}

ROAPI HRESULT WINAPI RoParseTypeName(HSTRING name, DWORD *part_count, HSTRING **parts)
{
    if (part_count)
        *part_count = 0;
    if (parts)
        *parts = nullptr;
    BOOL has_null;
    if (!part_count || !parts || WindowsIsStringEmpty(name) ||
        FAILED(WindowsStringHasEmbeddedNull(name, &has_null)) || has_null)
        return E_INVALIDARG;
    PCWSTR cursor = WindowsGetStringRawBuffer(name, nullptr);
    struct names list = {};
    HRESULT hr = parse_type(&cursor, &list, 0);
    if (SUCCEEDED(hr) && *cursor)
        hr = RO_E_METADATA_INVALID_TYPE_FORMAT;
    if (FAILED(hr)) {
        dispose(&list);
        return hr;
    }
    *part_count = list.count;
    *parts = list.values;
    return S_OK;
}
