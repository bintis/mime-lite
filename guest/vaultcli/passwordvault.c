#include "vaultcli_private.h"
#include <mime/win32/dpapi.h>
#include <mime/ntrtlsec.h>

MIME_DEFINE_GUID(IID_IPasswordVault, 0x61FD2C0B, 0xC8D4, 0x48C1, 0xA5, 0x4F, 0xBC, 0x5A, 0x64, 0x20, 0x5A, 0xF2);
MIME_DEFINE_GUID(IID_IVectorView_PasswordCredential, 0x4E6185AD, 0xA6DF, 0x5428, 0xAF, 0xF5, 0x17, 0xE4, 0x5F, 0x3F,
                 0x47, 0x6F);
MIME_DEFINE_GUID(IID_IIterable_PasswordCredential, 0x0D224A66, 0xBAD5, 0x5AD5, 0x9A, 0xDE, 0x1E, 0x9F, 0x5A, 0x60, 0xFE,
                 0x73);
MIME_DEFINE_GUID(IID_IIterator_PasswordCredential, 0xB01093D8, 0x4F52, 0x50F0, 0x9A, 0xA4, 0xE2, 0x26, 0x39, 0x11, 0x11,
                 0x62);

/*
 * A local PasswordVault for the self-contained vaultcli.dll.  The security
 * authority is not present in this build, so the vault is a DPAPI-protected
 * file under the user's local application data.  It has the same observable
 * item rules as the web-password vault used by Windows: resource and user
 * select an item, and the password is returned only when one was stored.
 */
#define VAULT_FILE_MAGIC 0x3154564D /* "MVT1" */
#define VAULT_FILE_VERSION 3
#define VAULT_FILE_VERSION_APP 2
#define VAULT_FILE_VERSION_LEGACY 1
#define VAULT_FILE_LIMIT 0x100000
#define VAULT_SEAL_OVERHEAD 0x1000
#define VAULT_ITEM_LIMIT 1024
#define VAULT_LIMIT_REACHED 1381
#define LOCAL_HIDDEN 0x800

typedef struct LOCAL_ITEM {
    DWORD Flags;
    GUID ApplicationId;
    WCHAR *Application, *PackageSid, *Resource, *UserName, *Password;
} LOCAL_ITEM;

typedef struct LOCAL_STORE {
    DWORD Count, Capacity;
    LOCAL_ITEM *Items;
} LOCAL_STORE;

typedef struct VAULT_VIEW {
    WRT_AGILE Object;
    UINT32 Count;
    IInspectable **Items;
} VAULT_VIEW;

typedef struct VAULT_ITERATOR {
    WRT_AGILE Object;
    VAULT_VIEW *View;
    UINT32 At;
} VAULT_ITERATOR;

static void release(void *object)
{
    if (object)
        ((IUnknown *)object)->lpVtbl->Release(object);
}

static HRESULT fail(UINT message)
{
    VaultOriginate(E_INVALIDARG, message);
    return E_INVALIDARG;
}

static BOOL same(const WCHAR *a, const WCHAR *b)
{
    return a && b && !_wcsicmp(a, b);
}

static WCHAR *duplicate(const WCHAR *text)
{
    if (!text)
        return nullptr;
    SIZE_T size = (wcslen(text) + 1) * sizeof(WCHAR);
    WCHAR *copy = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
    if (copy)
        memcpy(copy, text, size);
    return copy;
}

typedef struct TOKEN_APPCONTAINER_INFORMATION_ {
    PSID TokenAppContainer;
} TOKEN_APPCONTAINER_INFORMATION_;

WINBASEAPI BOOL WINAPI OpenProcessToken(HANDLE process, DWORD access, PHANDLE token);
WINBASEAPI BOOL WINAPI OpenThreadToken(HANDLE thread, DWORD access, BOOL as_self, PHANDLE token);
WINBASEAPI BOOL WINAPI GetTokenInformation(HANDLE token, DWORD klass, LPVOID info, DWORD length, PDWORD returned);
WINBASEAPI BOOL WINAPI ConvertSidToStringSidW(PSID sid, LPWSTR *text);

static BOOL current_package(WCHAR *out, DWORD capacity)
{
    out[0] = 0;
    HANDLE token = nullptr;
    if (!OpenThreadToken(GetCurrentThread(), 0x0008, TRUE, &token) &&
        !OpenProcessToken(GetCurrentProcess(), 0x0008, &token))
        return FALSE;
    DWORD container = 0, length = 0;
    BYTE info[64] = {};
    BOOL is_container = GetTokenInformation(token, 29, &container, sizeof(container), &length) && container;
    BOOL app_container = is_container && GetTokenInformation(token, 31, info, sizeof(info), &length) &&
                         ((TOKEN_APPCONTAINER_INFORMATION_ *)info)->TokenAppContainer;
    DWORD package_error = GetLastError();
    CloseHandle(token);
    if (!app_container) {
        char message[96];
        _snprintf(message, sizeof(message), "vault: current_package container=%lu sid=%d error=%lu\n", container,
                  is_container, package_error);
        OutputDebugStringA(message);
        return FALSE;
    }
    WCHAR *text = nullptr;
    BOOL ok = ConvertSidToStringSidW(((TOKEN_APPCONTAINER_INFORMATION_ *)info)->TokenAppContainer, &text) && text &&
              wcslen(text) < capacity;
    if (ok)
        wcscpy(out, text);
    if (text)
        LocalFree(text);
    if (!ok)
        OutputDebugStringA("vault: current_package sid conversion failed\n");
    return ok;
}

static BOOL package_visible(const LOCAL_ITEM *item)
{
    WCHAR current[128];
    BOOL container = current_package(current, RTL_NUMBER_OF(current));
    if (!container)
        return TRUE;
    return item->PackageSid && !_wcsicmp(item->PackageSid, current);
}

static void item_free(LOCAL_ITEM *item)
{
    if (item->Password)
        SecureZeroMemory(item->Password, wcslen(item->Password) * sizeof(WCHAR));
    HeapFree(GetProcessHeap(), 0, item->Resource);
    HeapFree(GetProcessHeap(), 0, item->UserName);
    HeapFree(GetProcessHeap(), 0, item->Password);
    HeapFree(GetProcessHeap(), 0, item->Application);
    HeapFree(GetProcessHeap(), 0, item->PackageSid);
    memset(item, 0, sizeof(*item));
}

static void store_free(LOCAL_STORE *store)
{
    for (DWORD i = 0; i < store->Count; i++)
        item_free(&store->Items[i]);
    HeapFree(GetProcessHeap(), 0, store->Items);
    memset(store, 0, sizeof(*store));
}

static BOOL make_directories(const WCHAR *path)
{
    WCHAR partial[MAX_PATH];
    SIZE_T length = wcslen(path);
    if (!length || length >= RTL_NUMBER_OF(partial))
        return FALSE;
    memcpy(partial, path, (length + 1) * sizeof(WCHAR));
    for (SIZE_T i = 3; i <= length; i++) {
        if (partial[i] != L'\\' && partial[i])
            continue;
        partial[i] = 0;
        if (!CreateDirectoryW(partial, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
            return FALSE;
        partial[i] = path[i];
    }
    return TRUE;
}

static BOOL grant_packages(const WCHAR *path, BOOL directory)
{
    static const BYTE system_sid[] = {1, 1, 0, 0, 0, 0, 0, 5, 18, 0, 0, 0};
    static const BYTE administrators_sid[] = {1, 2, 0, 0, 0, 0, 0, 5, 32, 0, 0, 0, 0x20, 0x02, 0, 0};
    static const BYTE everyone_sid[] = {1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0};
    static const BYTE all_app_packages_sid[] = {1, 2, 0, 0, 0, 0, 0, 15, 2, 0, 0, 0, 1, 0, 0, 0};
    HANDLE token = nullptr;
    BYTE user[128];
    DWORD used = 0;
    if (!OpenProcessToken(GetCurrentProcess(), 0x0008, &token) ||
        !GetTokenInformation(token, 1, user, sizeof(user), &used)) {
        if (token)
            CloseHandle(token);
        return FALSE;
    }
    CloseHandle(token);
    const BYTE *user_sid = *(const BYTE **)user;
    const BYTE *sids[] = {system_sid, administrators_sid, everyone_sid, all_app_packages_sid, user_sid};
    DWORD lengths[5];
    DWORD acl_size = sizeof(ACL);
    for (DWORD i = 0; i < 5; i++) {
        lengths[i] = 8 + 4 * sids[i][1];
        acl_size += 8 + lengths[i];
    }
    BYTE buffer[sizeof(SECURITY_DESCRIPTOR_RELATIVE) + sizeof(ACL) + 5 * (8 + 68)];
    if (sizeof(buffer) < sizeof(SECURITY_DESCRIPTOR_RELATIVE) + acl_size)
        return FALSE;
    memset(buffer, 0, sizeof(buffer));
    PISECURITY_DESCRIPTOR_RELATIVE descriptor = (PISECURITY_DESCRIPTOR_RELATIVE)buffer;
    descriptor->Revision = SECURITY_DESCRIPTOR_REVISION;
    descriptor->Control = SE_SELF_RELATIVE | SE_DACL_PRESENT | SE_DACL_PROTECTED;
    descriptor->Dacl = sizeof(*descriptor);
    PACL acl = (PACL)(buffer + sizeof(*descriptor));
    acl->AclRevision = ACL_REVISION;
    acl->AclSize = (USHORT)acl_size;
    acl->AceCount = 5;
    BYTE *p = (BYTE *)acl + sizeof(*acl);
    for (DWORD i = 0; i < 5; i++) {
        PACCESS_ALLOWED_ACE ace = (PACCESS_ALLOWED_ACE)p;
        ace->Header.AceType = ACCESS_ALLOWED_ACE_TYPE;
        ace->Header.AceFlags = directory ? (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE) : 0;
        ace->Header.AceSize = (USHORT)(8 + lengths[i]);
        ace->Mask = FILE_ALL_ACCESS;
        memcpy(&ace->SidStart, sids[i], lengths[i]);
        p += 8 + lengths[i];
    }
    HANDLE object = CreateFileW(path, WRITE_DAC | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, directory ? FILE_FLAG_BACKUP_SEMANTICS : 0, nullptr);
    if (object == INVALID_HANDLE_VALUE)
    {
        char text[96];
        _snprintf(text, sizeof(text), "vault acl open failed %lu\n", GetLastError());
        OutputDebugStringA(text);
        return FALSE;
    }
    NTSTATUS status = NtSetSecurityObject(object, DACL_SECURITY_INFORMATION, buffer);
    CloseHandle(object);
    if (!NT_SUCCESS(status)) {
        char text[96];
        _snprintf(text, sizeof(text), "vault acl set failed %08lx\n", (unsigned long)status);
        OutputDebugStringA(text);
    }
    return NT_SUCCESS(status);
}

static BOOL vault_path(WCHAR *path, DWORD capacity)
{
    WCHAR root[MAX_PATH], directory[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", root, RTL_NUMBER_OF(root));
    if (!n || n >= RTL_NUMBER_OF(root))
        n = GetEnvironmentVariableW(L"APPDATA", root, RTL_NUMBER_OF(root));
    if (!n || n >= RTL_NUMBER_OF(root))
        return FALSE;
    if (_snwprintf(directory, RTL_NUMBER_OF(directory), L"%ls\\Microsoft\\Vault", root) < 0)
        return FALSE;
    directory[RTL_NUMBER_OF(directory) - 1] = 0;
    if (!make_directories(directory))
        return FALSE;
    grant_packages(directory, TRUE);
    return _snwprintf(path, capacity, L"%ls\\Vault.bin", directory) >= 0;
}

static BOOL read_file(const WCHAR *path, BYTE **data, DWORD *size)
{
    *data = nullptr;
    *size = 0;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        char text[96];
        _snprintf(text, sizeof(text), "vault read_file open failed %lu\n", GetLastError());
        OutputDebugStringA(text);
        return GetLastError() == ERROR_FILE_NOT_FOUND;
    }
    LARGE_INTEGER length;
    if (!GetFileSizeEx(file, &length) || length.QuadPart < 0 || length.QuadPart > VAULT_FILE_LIMIT) {
        CloseHandle(file);
        return FALSE;
    }
    DWORD count = (DWORD)length.QuadPart;
    BYTE *buffer = count ? HeapAlloc(GetProcessHeap(), 0, count) : nullptr;
    BOOL ok = !count || buffer;
    DWORD got = 0;
    while (ok && got < count) {
        DWORD part = 0;
        ok = ReadFile(file, buffer + got, count - got, &part, nullptr) && part;
        got += part;
    }
    CloseHandle(file);
    if (!ok) {
        HeapFree(GetProcessHeap(), 0, buffer);
        return FALSE;
    }
    *data = buffer;
    *size = count;
    return TRUE;
}

static BOOL write_file(const WCHAR *path, const BYTE *data, DWORD size)
{
    WCHAR temporary[MAX_PATH];
    if (_snwprintf(temporary, RTL_NUMBER_OF(temporary), L"%ls.%lu", path, GetCurrentProcessId()) < 0)
        return FALSE;
    HANDLE file = CreateFileW(temporary, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return FALSE;
    DWORD written = 0;
    BOOL ok = WriteFile(file, data, size, &written, nullptr) && written == size;
    if (ok)
        ok = FlushFileBuffers(file);
    CloseHandle(file);
    if (ok)
        ok = MoveFileExW(temporary, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok)
        DeleteFileW(temporary);
    return ok;
}

static BOOL lock_vault(HANDLE *mutex)
{
    *mutex = CreateMutexW(nullptr, FALSE, L"Local\\MimePasswordVault");
    if (!*mutex)
        return FALSE;
    DWORD wait = WaitForSingleObject(*mutex, 10000);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        SetLastError(wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ERROR_INVALID_HANDLE);
        CloseHandle(*mutex);
        *mutex = nullptr;
        return FALSE;
    }
    return TRUE;
}

static void unlock_vault(HANDLE mutex)
{
    if (mutex) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
    }
}

static HRESULT load_store(LOCAL_STORE *store)
{
    memset(store, 0, sizeof(*store));
    WCHAR path[MAX_PATH];
    if (!vault_path(path, RTL_NUMBER_OF(path)))
        return HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_PATH_NOT_FOUND);
    BYTE *sealed = nullptr;
    DWORD sealed_size = 0;
    if (!read_file(path, &sealed, &sealed_size))
        return HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_READ_FAULT);
    if (!sealed_size)
        return S_OK;
    DATA_BLOB in = {sealed_size, sealed}, plain = {};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain)) {
        HeapFree(GetProcessHeap(), 0, sealed);
        return HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_INVALID_DATA);
    }
    HeapFree(GetProcessHeap(), 0, sealed);
    HRESULT hr = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    const BYTE *p = plain.pbData, *end = plain.pbData + plain.cbData;
    DWORD magic = 0, version = 0, count = 0;
    if (end - p >= 12) {
        memcpy(&magic, p, 4);
        memcpy(&version, p + 4, 4);
        memcpy(&count, p + 8, 4);
        p += 12;
    }
    if (magic == VAULT_FILE_MAGIC &&
        (version == VAULT_FILE_VERSION || version == VAULT_FILE_VERSION_APP || version == VAULT_FILE_VERSION_LEGACY) &&
        count <= VAULT_ITEM_LIMIT) {
        LOCAL_ITEM *items = count ? HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, count * sizeof(*items)) : nullptr;
        if (!count || items) {
            hr = S_OK;
            for (DWORD i = 0; i < count && SUCCEEDED(hr); i++) {
                DWORD flags = 0, r = 0, u = 0, w = 0, a = 0, pkg = 0;
                GUID application_id = {};
                DWORD header = version == VAULT_FILE_VERSION ? 40 : version == VAULT_FILE_VERSION_APP ? 36 : 16;
                if ((SIZE_T)(end - p) < header) {
                    hr = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
                    break;
                }
                memcpy(&flags, p, 4);
                if (version >= VAULT_FILE_VERSION_APP) {
                    memcpy(&application_id, p + 4, sizeof(GUID));
                    memcpy(&r, p + 20, 4);
                    memcpy(&u, p + 24, 4);
                    memcpy(&w, p + 28, 4);
                    memcpy(&a, p + 32, 4);
                    if (version == VAULT_FILE_VERSION)
                        memcpy(&pkg, p + 36, 4);
                } else {
                    memcpy(&r, p + 4, 4);
                    memcpy(&u, p + 8, 4);
                    memcpy(&w, p + 12, 4);
                }
                p += header;
                SIZE_T total = (SIZE_T)r + u + w + a + pkg;
                if (!r || !u || !w || total > (SIZE_T)(end - p) || r % sizeof(WCHAR) || u % sizeof(WCHAR) ||
                    w % sizeof(WCHAR) || a % sizeof(WCHAR) || pkg % sizeof(WCHAR)) {
                    hr = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
                    break;
                }
                LOCAL_ITEM *item = &items[i];
                item->Flags = flags;
                item->ApplicationId = application_id;
                item->Resource = HeapAlloc(GetProcessHeap(), 0, r);
                item->UserName = HeapAlloc(GetProcessHeap(), 0, u);
                item->Password = HeapAlloc(GetProcessHeap(), 0, w);
                item->Application = a ? HeapAlloc(GetProcessHeap(), 0, a) : nullptr;
                item->PackageSid = pkg ? HeapAlloc(GetProcessHeap(), 0, pkg) : nullptr;
                if (!item->Resource || !item->UserName || !item->Password || (a && !item->Application) ||
                    (pkg && !item->PackageSid)) {
                    hr = E_OUTOFMEMORY;
                    break;
                }
                memcpy(item->Resource, p, r);
                memcpy(item->UserName, p + r, u);
                memcpy(item->Password, p + r + u, w);
                if (a)
                    memcpy(item->Application, p + r + u + w, a);
                if (pkg)
                    memcpy(item->PackageSid, p + r + u + w + a, pkg);
                item->Resource[r / sizeof(WCHAR) - 1] = 0;
                item->UserName[u / sizeof(WCHAR) - 1] = 0;
                item->Password[w / sizeof(WCHAR) - 1] = 0;
                if (a)
                    item->Application[a / sizeof(WCHAR) - 1] = 0;
                if (pkg)
                    item->PackageSid[pkg / sizeof(WCHAR) - 1] = 0;
                p += total;
                store->Count++;
            }
            if (SUCCEEDED(hr)) {
                store->Items = items;
                store->Capacity = count;
            } else {
                store->Items = items;
                store_free(store);
            }
        } else {
            hr = E_OUTOFMEMORY;
        }
    }
    SecureZeroMemory(plain.pbData, plain.cbData);
    LocalFree(plain.pbData);
    return hr;
}

static HRESULT save_store(const LOCAL_STORE *store)
{
    WCHAR path[MAX_PATH];
    if (!vault_path(path, RTL_NUMBER_OF(path)))
        return HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_PATH_NOT_FOUND);
    SIZE_T size = 12;
    for (DWORD i = 0; i < store->Count; i++) {
        size += 40;
        size += (wcslen(store->Items[i].Resource) + 1) * sizeof(WCHAR);
        size += (wcslen(store->Items[i].UserName) + 1) * sizeof(WCHAR);
        size += (wcslen(store->Items[i].Password) + 1) * sizeof(WCHAR);
        size += (store->Items[i].Application ? wcslen(store->Items[i].Application) + 1 : 0) * sizeof(WCHAR);
        size += (store->Items[i].PackageSid ? wcslen(store->Items[i].PackageSid) + 1 : 0) * sizeof(WCHAR);
        if (size > VAULT_FILE_LIMIT - VAULT_SEAL_OVERHEAD)
            return HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
    }
    BYTE *plain = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
    if (!plain)
        return E_OUTOFMEMORY;
    BYTE *p = plain;
    DWORD magic = VAULT_FILE_MAGIC, version = VAULT_FILE_VERSION;
    memcpy(p, &magic, 4);
    memcpy(p + 4, &version, 4);
    memcpy(p + 8, &store->Count, 4);
    p += 12;
    for (DWORD i = 0; i < store->Count; i++) {
        DWORD r = (DWORD)(wcslen(store->Items[i].Resource) + 1) * sizeof(WCHAR);
        DWORD u = (DWORD)(wcslen(store->Items[i].UserName) + 1) * sizeof(WCHAR);
        DWORD w = (DWORD)(wcslen(store->Items[i].Password) + 1) * sizeof(WCHAR);
        DWORD a = store->Items[i].Application
                      ? (DWORD)(wcslen(store->Items[i].Application) + 1) * sizeof(WCHAR)
                      : 0;
        DWORD pkg = store->Items[i].PackageSid
                        ? (DWORD)(wcslen(store->Items[i].PackageSid) + 1) * sizeof(WCHAR)
                        : 0;
        memcpy(p, &store->Items[i].Flags, 4);
        memcpy(p + 4, &store->Items[i].ApplicationId, sizeof(GUID));
        memcpy(p + 20, &r, 4);
        memcpy(p + 24, &u, 4);
        memcpy(p + 28, &w, 4);
        memcpy(p + 32, &a, 4);
        memcpy(p + 36, &pkg, 4);
        p += 40;
        memcpy(p, store->Items[i].Resource, r);
        memcpy(p + r, store->Items[i].UserName, u);
        memcpy(p + r + u, store->Items[i].Password, w);
        if (a)
            memcpy(p + r + u + w, store->Items[i].Application, a);
        if (pkg)
            memcpy(p + r + u + w + a, store->Items[i].PackageSid, pkg);
        p += r + u + w + a + pkg;
    }
    DATA_BLOB in = {(DWORD)size, plain}, sealed = {};
    BOOL ok = CryptProtectData(&in, L"Mime PasswordVault", nullptr, nullptr, nullptr,
                               CRYPTPROTECT_UI_FORBIDDEN | CRYPTPROTECT_LOCAL_MACHINE, &sealed);
    SecureZeroMemory(plain, size);
    HeapFree(GetProcessHeap(), 0, plain);
    if (!ok)
        return HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_WRITE_FAULT);
    if (sealed.cbData > VAULT_FILE_LIMIT) {
        ok = FALSE;
        SetLastError(ERROR_FILE_TOO_LARGE);
    } else {
        ok = write_file(path, sealed.pbData, sealed.cbData);
        if (!ok) {
            char text[96];
            _snprintf(text, sizeof(text), "vault write_file failed win32=%lu\n", GetLastError());
            OutputDebugStringA(text);
        } else {
            grant_packages(path, FALSE);
        }
    }
    SecureZeroMemory(sealed.pbData, sealed.cbData);
    LocalFree(sealed.pbData);
    return ok ? S_OK : HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_WRITE_FAULT);
}

static HRESULT store_add(HSTRING resource, HSTRING user, HSTRING password, const WCHAR *application,
                         const GUID *application_id, BOOLEAN hidden, const WCHAR *package_override)
{
    const WCHAR *r = WindowsGetStringRawBuffer(resource, nullptr);
    const WCHAR *u = WindowsGetStringRawBuffer(user, nullptr);
    const WCHAR *w = WindowsGetStringRawBuffer(password, nullptr);
    if (!r || !*r)
        return fail(VAULT_INVALID_RESOURCE);
    if (!u || !*u)
        return fail(VAULT_INVALID_USERNAME);
    if (!w)
        return fail(VAULT_INVALID_PASSWORD);
    HANDLE mutex = nullptr;
    if (!lock_vault(&mutex))
        return HRESULT_FROM_WIN32(GetLastError());
    WCHAR package[128];
    BOOL packaged = current_package(package, RTL_NUMBER_OF(package));
    LOCAL_STORE store = {};
    HRESULT hr = load_store(&store);
    if (SUCCEEDED(hr)) {
        DWORD at = store.Count;
        for (DWORD i = 0; i < store.Count; i++)
            if (same(store.Items[i].Resource, r) && same(store.Items[i].UserName, u) && package_visible(&store.Items[i])) {
                at = i;
                break;
            }
        if (at == store.Count) {
            if (store.Count >= VAULT_ITEM_LIMIT) {
                hr = HRESULT_FROM_WIN32(VAULT_LIMIT_REACHED);
            } else {
                LOCAL_ITEM *grown = store.Items
                                        ? HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, store.Items,
                                                      (store.Count + 1) * sizeof(*store.Items))
                                        : HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*store.Items));
                if (!grown)
                    hr = E_OUTOFMEMORY;
                else {
                    store.Items = grown;
                    store.Capacity = store.Count + 1;
                    store.Count++;
                }
            }
        }
        if (SUCCEEDED(hr)) {
            LOCAL_ITEM *item = &store.Items[at];
            WCHAR *cr = duplicate(r), *cu = duplicate(u), *cw = duplicate(w);
            WCHAR *ca = duplicate(application);
            WCHAR *cp = duplicate(package_override ? package_override : packaged ? package : nullptr);
            if (!cr || !cu || !cw || (application && !ca) ||
                ((package_override || packaged) && !cp)) {
                HeapFree(GetProcessHeap(), 0, cr);
                HeapFree(GetProcessHeap(), 0, cu);
                HeapFree(GetProcessHeap(), 0, cw);
                HeapFree(GetProcessHeap(), 0, ca);
                HeapFree(GetProcessHeap(), 0, cp);
                hr = E_OUTOFMEMORY;
            } else {
                item_free(item);
                item->Flags = hidden ? LOCAL_HIDDEN : 0;
                if (application_id)
                    item->ApplicationId = *application_id;
                item->Resource = cr;
                item->UserName = cu;
                item->Password = cw;
                item->Application = ca;
                item->PackageSid = cp;
                hr = save_store(&store);
            }
        }
    }
    store_free(&store);
    unlock_vault(mutex);
    if (FAILED(hr)) {
        char text[96];
        _snprintf(text, sizeof(text), "vault store_add hr=%08lx win32=%lu\n", (unsigned long)hr, GetLastError());
        OutputDebugStringA(text);
    }
    return hr;
}

static HRESULT store_remove(HSTRING resource, HSTRING user, const WCHAR *package)
{
    const WCHAR *r = WindowsGetStringRawBuffer(resource, nullptr);
    const WCHAR *u = WindowsGetStringRawBuffer(user, nullptr);
    if (!r || !*r)
        return fail(VAULT_INVALID_RESOURCE);
    if (!u || !*u)
        return fail(VAULT_INVALID_USERNAME);
    HANDLE mutex = nullptr;
    if (!lock_vault(&mutex))
        return HRESULT_FROM_WIN32(GetLastError());
    LOCAL_STORE store = {};
    HRESULT hr = load_store(&store);
    if (SUCCEEDED(hr)) {
        DWORD at = store.Count;
        for (DWORD i = 0; i < store.Count; i++)
            if (same(store.Items[i].Resource, r) && same(store.Items[i].UserName, u) &&
                (package ? same(store.Items[i].PackageSid, package) : package_visible(&store.Items[i]))) {
                at = i;
                break;
            }
        if (at == store.Count) {
            hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        } else {
            item_free(&store.Items[at]);
            for (DWORD i = at + 1; i < store.Count; i++)
                store.Items[i - 1] = store.Items[i];
            store.Count--;
            hr = save_store(&store);
        }
    }
    store_free(&store);
    unlock_vault(mutex);
    return hr;
}

static HRESULT item_to_credential(const LOCAL_ITEM *item, void **out)
{
    HSTRING r = nullptr, u = nullptr, w = nullptr;
    HRESULT hr = WindowsCreateString(item->Resource, (UINT32)wcslen(item->Resource), &r);
    if (SUCCEEDED(hr))
        hr = WindowsCreateString(item->UserName, (UINT32)wcslen(item->UserName), &u);
    if (SUCCEEDED(hr))
        hr = WindowsCreateString(item->Password, (UINT32)wcslen(item->Password), &w);
    if (SUCCEEDED(hr))
        hr = CredentialCreate(r, u, w, item->Application, &item->ApplicationId,
                              (item->Flags & LOCAL_HIDDEN) != 0, out);
    WindowsDeleteString(r);
    WindowsDeleteString(u);
    WindowsDeleteString(w);
    return hr;
}

static HRESULT store_retrieve(HSTRING resource, HSTRING user, void **out)
{
    *out = nullptr;
    const WCHAR *r = WindowsGetStringRawBuffer(resource, nullptr);
    const WCHAR *u = WindowsGetStringRawBuffer(user, nullptr);
    if (!r || !*r)
        return fail(VAULT_INVALID_RESOURCE);
    if (!u || !*u)
        return fail(VAULT_INVALID_USERNAME);
    HANDLE mutex = nullptr;
    if (!lock_vault(&mutex))
        return HRESULT_FROM_WIN32(GetLastError());
    LOCAL_STORE store = {};
    HRESULT hr = load_store(&store);
    if (SUCCEEDED(hr)) {
        DWORD at = store.Count;
        for (DWORD i = 0; i < store.Count; i++)
            if (same(store.Items[i].Resource, r) && same(store.Items[i].UserName, u) && package_visible(&store.Items[i])) {
                at = i;
                break;
            }
        hr = at < store.Count ? item_to_credential(&store.Items[at], out)
                              : HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    store_free(&store);
    unlock_vault(mutex);
    return hr;
}

HRESULT PasswordVaultPassword(HSTRING resource, HSTRING user, HSTRING *password)
{
    *password = nullptr;
    const WCHAR *r = WindowsGetStringRawBuffer(resource, nullptr);
    const WCHAR *u = WindowsGetStringRawBuffer(user, nullptr);
    if (!r || !*r)
        return fail(VAULT_INVALID_RESOURCE);
    if (!u || !*u)
        return fail(VAULT_INVALID_USERNAME);
    HANDLE mutex = nullptr;
    if (!lock_vault(&mutex))
        return HRESULT_FROM_WIN32(GetLastError());
    LOCAL_STORE store = {};
    HRESULT hr = load_store(&store);
    if (SUCCEEDED(hr)) {
        DWORD at = store.Count;
        for (DWORD i = 0; i < store.Count; i++)
            if (same(store.Items[i].Resource, r) && same(store.Items[i].UserName, u) && package_visible(&store.Items[i])) {
                at = i;
                break;
            }
        if (at < store.Count)
            hr = WindowsCreateString(store.Items[at].Password,
                                     (UINT32)wcslen(store.Items[at].Password), password);
        else
            hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    }
    store_free(&store);
    unlock_vault(mutex);
    return hr;
}

static BOOL item_matches(const LOCAL_ITEM *item, const WCHAR *text, int field)
{
    return field == 1 ? same(item->Resource, text) : same(item->UserName, text);
}

/* ------------------------------------------------------------------ the credential view */

static VAULT_VIEW *view_of(void *iface)
{
    return (VAULT_VIEW *)((WRT_IFACE *)iface)->Owner;
}

static HRESULT STDMETHODCALLTYPE view_get_at(void *This, UINT32 index, void **out)
{
    VAULT_VIEW *view = view_of(This);
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (index >= view->Count)
        return E_BOUNDS;
    *out = view->Items[index];
    ((IUnknown *)*out)->lpVtbl->AddRef((IUnknown *)*out);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE view_size(void *This, UINT32 *out)
{
    if (!out)
        return E_POINTER;
    *out = view_of(This)->Count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE view_index_of(void *This, void *value, UINT32 *index, BOOLEAN *found)
{
    VAULT_VIEW *view = view_of(This);
    if (!index || !found)
        return E_POINTER;
    *index = 0;
    *found = FALSE;
    for (UINT32 i = 0; i < view->Count; i++)
        if ((void *)view->Items[i] == value) {
            *index = i;
            *found = TRUE;
            break;
        }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE view_get_many(void *This, UINT32 start, UINT32 capacity, void **items,
                                                UINT32 *actual)
{
    VAULT_VIEW *view = view_of(This);
    if (!actual || (capacity && !items))
        return E_POINTER;
    *actual = 0;
    if (start > view->Count)
        return E_BOUNDS;
    for (UINT32 i = start; i < view->Count && *actual < capacity; i++) {
        items[*actual] = view->Items[i];
        ((IUnknown *)items[*actual])->lpVtbl->AddRef((IUnknown *)items[*actual]);
        (*actual)++;
    }
    return S_OK;
}

static VAULT_ITERATOR *iterator_of(void *iface)
{
    return (VAULT_ITERATOR *)((WRT_IFACE *)iface)->Owner;
}

static HRESULT STDMETHODCALLTYPE iterator_current(void *This, void **out)
{
    VAULT_ITERATOR *iterator = iterator_of(This);
    return view_get_at(WrtAgileIface(&iterator->View->Object), iterator->At, out);
}

static HRESULT STDMETHODCALLTYPE iterator_has_current(void *This, BOOLEAN *out)
{
    VAULT_ITERATOR *iterator = iterator_of(This);
    if (!out)
        return E_POINTER;
    *out = iterator->At < iterator->View->Count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE iterator_next(void *This, BOOLEAN *out)
{
    VAULT_ITERATOR *iterator = iterator_of(This);
    if (!out)
        return E_POINTER;
    if (iterator->At < iterator->View->Count)
        iterator->At++;
    *out = iterator->At < iterator->View->Count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE iterator_get_many(void *This, UINT32 capacity, void **items, UINT32 *actual)
{
    VAULT_ITERATOR *iterator = iterator_of(This);
    HRESULT hr = view_get_many(WrtAgileIface(&iterator->View->Object), iterator->At, capacity, items, actual);
    if (SUCCEEDED(hr))
        iterator->At += *actual;
    return hr;
}

static const void *const g_iterator_vtbl[] = {WRT_SLOTS_INSPECTABLE, iterator_current, iterator_has_current,
                                              iterator_next, iterator_get_many};

static void iterator_destroy(WRT_OBJECT *object)
{
    VAULT_ITERATOR *iterator = (VAULT_ITERATOR *)object;
    WrtAgileRelease((WRT_IFACE *)WrtAgileIface(&iterator->View->Object));
    HeapFree(GetProcessHeap(), 0, iterator);
}

static const WRT_CLASS g_iterator_class = {
    L"Windows.Foundation.Collections.IIterator`1<Windows.Security.Credentials.PasswordCredential>",
    1,
    {&IID_IIterator_PasswordCredential},
    0,
    iterator_destroy};

static HRESULT STDMETHODCALLTYPE view_first(void *This, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    VAULT_ITERATOR *iterator = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*iterator));
    if (!iterator)
        return E_OUTOFMEMORY;
    const void *vtables[] = {g_iterator_vtbl};
    WrtAgileInit(&iterator->Object, &g_iterator_class, vtables);
    iterator->View = view_of(This);
    WrtAgileAddRef((WRT_IFACE *)WrtAgileIface(&iterator->View->Object));
    *out = WrtAgileIface(&iterator->Object);
    return S_OK;
}

static const void *const g_view_vtbl[] = {WRT_SLOTS_INSPECTABLE, view_get_at, view_size, view_index_of, view_get_many};
static const void *const g_iterable_vtbl[] = {WRT_SLOTS_INSPECTABLE, view_first};

static void view_destroy(WRT_OBJECT *object)
{
    VAULT_VIEW *view = (VAULT_VIEW *)object;
    for (UINT32 i = 0; i < view->Count; i++)
        release(view->Items[i]);
    HeapFree(GetProcessHeap(), 0, view->Items);
    HeapFree(GetProcessHeap(), 0, view);
}

static const WRT_CLASS g_view_class = {
    L"Windows.Foundation.Collections.IVectorView`1<Windows.Security.Credentials.PasswordCredential>",
    3,
    {&IID_IVectorView_PasswordCredential, &IID_IWeakReferenceSource, &IID_IIterable_PasswordCredential},
    0,
    view_destroy};

static HRESULT view_new(const LOCAL_STORE *store, DWORD count, DWORD *indexes, void **out)
{
    *out = nullptr;
    VAULT_VIEW *view = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*view));
    IInspectable **items = count ? HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, count * sizeof(*items)) : nullptr;
    if (!view || (count && !items)) {
        HeapFree(GetProcessHeap(), 0, view);
        return E_OUTOFMEMORY;
    }
    const void *vtables[] = {g_view_vtbl, &WrtWeakSourceVtbl, g_iterable_vtbl};
    WrtAgileInit(&view->Object, &g_view_class, vtables);
    view->Items = items;
    HRESULT hr = S_OK;
    for (DWORD i = 0; i < count && SUCCEEDED(hr); i++) {
        hr = item_to_credential(&store->Items[indexes[i]], (void **)&items[i]);
        if (SUCCEEDED(hr))
            view->Count++;
    }
    if (FAILED(hr)) {
        WrtAgileRelease((WRT_IFACE *)WrtAgileIface(&view->Object));
        return hr;
    }
    *out = WrtAgileIface(&view->Object);
    return S_OK;
}

static HRESULT store_find(HSTRING text, int field, void **out)
{
    *out = nullptr;
    const WCHAR *wanted = WindowsGetStringRawBuffer(text, nullptr);
    if (!wanted || !*wanted)
        return fail(VAULT_INVALID_ARGUMENT);
    HANDLE mutex = nullptr;
    if (!lock_vault(&mutex))
        return HRESULT_FROM_WIN32(GetLastError());
    LOCAL_STORE store = {};
    HRESULT hr = load_store(&store);
    if (SUCCEEDED(hr)) {
        DWORD count = 0, *indexes = store.Count ? HeapAlloc(GetProcessHeap(), 0, store.Count * sizeof(*indexes)) : nullptr;
        if (store.Count && !indexes)
            hr = E_OUTOFMEMORY;
        for (DWORD i = 0; i < store.Count && SUCCEEDED(hr); i++)
            if (package_visible(&store.Items[i]) && item_matches(&store.Items[i], wanted, field))
                indexes[count++] = i;
        if (SUCCEEDED(hr))
            hr = view_new(&store, count, indexes, out);
        HeapFree(GetProcessHeap(), 0, indexes);
    }
    store_free(&store);
    unlock_vault(mutex);
    return hr;
}

static HRESULT store_enumerate(void **out)
{
    *out = nullptr;
    HANDLE mutex = nullptr;
    if (!lock_vault(&mutex))
        return HRESULT_FROM_WIN32(GetLastError());
    LOCAL_STORE store = {};
    HRESULT hr = load_store(&store);
    if (SUCCEEDED(hr)) {
        DWORD *indexes = store.Count ? HeapAlloc(GetProcessHeap(), 0, store.Count * sizeof(*indexes)) : nullptr;
        if (store.Count && !indexes)
            hr = E_OUTOFMEMORY;
        DWORD visible = 0;
        for (DWORD i = 0; i < store.Count && SUCCEEDED(hr); i++)
            if (package_visible(&store.Items[i]))
                indexes[visible++] = i;
        if (SUCCEEDED(hr))
            hr = view_new(&store, visible, indexes, out);
        HeapFree(GetProcessHeap(), 0, indexes);
    }
    store_free(&store);
    unlock_vault(mutex);
    return hr;
}

/* ------------------------------------------------------------------ the class */

static HRESULT STDMETHODCALLTYPE vault_add(void *This, void *credential)
{
    HSTRING resource = nullptr, user = nullptr, password = nullptr, application = nullptr;
    IInspectable *store = nullptr;
    GUID application_id = {};
    BOOLEAN hidden = FALSE;
    HRESULT hr = CredentialFields(credential, &resource, &user, &password, &store);
    if (FAILED(hr)) {
        char text[96];
        _snprintf(text, sizeof(text), "vault fields hr=%08lx win32=%lu\n", (unsigned long)hr, GetLastError());
        OutputDebugStringA(text);
    }
    if (SUCCEEDED(hr) && store) {
        hr = StoreRead(store, &application, &application_id, &hidden);
        if (FAILED(hr)) {
            char text[96];
            _snprintf(text, sizeof(text), "vault read hr=%08lx win32=%lu\n", (unsigned long)hr, GetLastError());
            OutputDebugStringA(text);
        }
    }
    if (SUCCEEDED(hr))
        hr = store_add(resource, user, password,
                       application ? WindowsGetStringRawBuffer(application, nullptr) : nullptr, &application_id,
                       hidden, nullptr);
    WindowsDeleteString(resource);
    WindowsDeleteString(user);
    WindowsDeleteString(password);
    WindowsDeleteString(application);
    release(store);
    if (FAILED(hr)) {
        char text[96];
        _snprintf(text, sizeof(text), "vault_add hr=%08lx win32=%lu\n", (unsigned long)hr, GetLastError());
        OutputDebugStringA(text);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE vault_remove(void *This, void *credential)
{
    HSTRING resource = nullptr, user = nullptr, password = nullptr;
    IInspectable *store = nullptr;
    HRESULT hr = CredentialFields(credential, &resource, &user, &password, &store);
    if (SUCCEEDED(hr))
        hr = store_remove(resource, user, nullptr);
    WindowsDeleteString(resource);
    WindowsDeleteString(user);
    WindowsDeleteString(password);
    release(store);
    return hr;
}

static HRESULT STDMETHODCALLTYPE vault_retrieve(void *This, HSTRING resource, HSTRING user, void **out)
{
    if (!out)
        return fail(VAULT_INVALID_CREDENTIAL);
    return store_retrieve(resource, user, out);
}

static HRESULT STDMETHODCALLTYPE vault_find_resource(void *This, HSTRING resource, void **out)
{
    if (!out)
        return fail(VAULT_INVALID_CREDENTIAL);
    return store_find(resource, 1, out);
}

static HRESULT STDMETHODCALLTYPE vault_find_user(void *This, HSTRING user, void **out)
{
    if (!out)
        return fail(VAULT_INVALID_CREDENTIAL);
    return store_find(user, 2, out);
}

static HRESULT STDMETHODCALLTYPE vault_retrieve_all(void *This, void **out)
{
    if (!out)
        return fail(VAULT_INVALID_CREDENTIAL);
    return store_enumerate(out);
}

static const void *const g_vault_vtbl[] = {WRT_SLOTS_INSPECTABLE, vault_add, vault_remove, vault_retrieve,
                                           vault_find_resource, vault_find_user, vault_retrieve_all};

static void vault_destroy(WRT_OBJECT *object)
{
    HeapFree(GetProcessHeap(), 0, object);
}

static const WRT_CLASS g_vault_class = {L"Windows.Security.Credentials.PasswordVault",
                                        3,
                                        {&IID_IPasswordVault, &IID_IWeakReferenceSource, &IID_IInspectable},
                                        0,
                                        vault_destroy};

static HRESULT STDMETHODCALLTYPE factory_activate(void *This, IInspectable **out)
{
    if (!out)
        return fail(VAULT_INVALID_ARGUMENT);
    WRT_AGILE *vault = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*vault));
    if (!vault)
        return E_OUTOFMEMORY;
    const void *vtables[] = {g_vault_vtbl, &WrtWeakSourceVtbl, g_vault_vtbl};
    WrtAgileInit(vault, &g_vault_class, vtables);
    *out = WrtAgileIface(vault);
    return S_OK;
}

static const void *const g_factory_vtbl[] = {VAULT_FACTORY_SLOTS, factory_activate};
static const WRT_CLASS g_factory_class = {nullptr, 1, {&IID_IActivationFactory}, 0, VaultFactoryDestroy};

HRESULT PasswordVaultFactory(IActivationFactory **out)
{
    const void *vtables[] = {g_factory_vtbl};
    return VaultFactoryNew(&g_factory_class, vtables, out);
}

/* ------------------------------------------------------------------ the public Vault API */

#define MIME_VAULT_BUILD 1
#include <mime/win32/vault.h>

static const GUID g_web_vault = {0x4BF4C442, 0x9B8A, 0x41A0, {0xB3, 0x80, 0xDD, 0x4A, 0x70, 0x4D, 0xDB, 0x28}};
static const GUID g_web_schema = {0x3CCD5499, 0x87A8, 0x4B10, {0xA2, 0x15, 0x60, 0x88, 0x88, 0xDD, 0x3B, 0x55}};

typedef struct PUBLIC_VAULT {
    DWORD Magic;
    GUID Id;
} PUBLIC_VAULT;

#define PUBLIC_VAULT_MAGIC 0x50564155
#define VAULT_ALLOC_MAGIC 0x4D56414C

enum {
    VAULT_ALLOC_STRING,
    VAULT_ALLOC_ELEMENT,
    VAULT_ALLOC_ELEMENT_ARRAY,
    VAULT_ALLOC_ITEM,
    VAULT_ALLOC_SCHEMA,
    VAULT_ALLOC_ITEM_ARRAY,
    VAULT_ALLOC_GUID_ARRAY,
    VAULT_ALLOC_SETTING_UNITS,
    VAULT_ALLOC_SCHEMA_ELEMENTS
};

typedef struct VAULT_ALLOC_HEAD {
    DWORD Magic;
    DWORD Kind;
    SIZE_T Count;
    SIZE_T Size;
} VAULT_ALLOC_HEAD;

static void vault_release(void *memory);

static void *vault_alloc(DWORD kind, SIZE_T count, SIZE_T size)
{
    if (size > (SIZE_T)-1 - sizeof(VAULT_ALLOC_HEAD))
        return nullptr;
    VAULT_ALLOC_HEAD *head = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*head) + size);
    if (!head)
        return nullptr;
    head->Magic = VAULT_ALLOC_MAGIC;
    head->Kind = kind;
    head->Count = count;
    head->Size = size;
    return head + 1;
}

static VAULT_ALLOC_HEAD *vault_head(void *memory)
{
    if (!memory)
        return nullptr;
    VAULT_ALLOC_HEAD *head = (VAULT_ALLOC_HEAD *)memory - 1;
    return head->Magic == VAULT_ALLOC_MAGIC ? head : nullptr;
}

static void vault_release_shell(void *memory)
{
    if (!memory)
        return;
    VAULT_ALLOC_HEAD *head = vault_head(memory);
    if (!head) {
        HeapFree(GetProcessHeap(), 0, memory);
        return;
    }
    SecureZeroMemory(memory, head->Size);
    HeapFree(GetProcessHeap(), 0, head);
}

static WCHAR *heap_string(const WCHAR *text)
{
    if (!text)
        return nullptr;
    SIZE_T size = (wcslen(text) + 1) * sizeof(WCHAR);
    WCHAR *copy = vault_alloc(VAULT_ALLOC_STRING, 1, size);
    if (copy)
        memcpy(copy, text, size);
    return copy;
}

static const WCHAR *element_string(const VAULT_ITEM_ELEMENT *element)
{
    return element && element->ItemValue.Type == ElementType_String ? element->ItemValue.Value.String : nullptr;
}

static DWORD error_of(HRESULT hr)
{
    return SUCCEEDED(hr) ? ERROR_SUCCESS : (DWORD)HRESULT_CODE(hr);
}

static VAULT_ITEM_ELEMENT *public_element(VAULT_SCHEMA_ELEMENT_ID id, const WCHAR *text)
{
    VAULT_ITEM_ELEMENT *element = vault_alloc(VAULT_ALLOC_ELEMENT, 1, sizeof(*element));
    if (!element)
        return nullptr;
    element->SchemaElementId = id;
    element->ItemValue.Type = ElementType_String;
    element->ItemValue.Value.String = heap_string(text);
    if (!element->ItemValue.Value.String) {
        vault_release(element);
        return nullptr;
    }
    return element;
}

static VAULT_ITEM *public_item(const LOCAL_ITEM *source)
{
    VAULT_ITEM *item = vault_alloc(VAULT_ALLOC_ITEM, 1, sizeof(*item));
    if (!item)
        return nullptr;
    item->SchemaId = g_web_schema;
    item->dwFlags = source->Flags & LOCAL_HIDDEN;
    item->pResourceElement = public_element(ElementId_Resource, source->Resource);
    item->pIdentityElement = public_element(ElementId_Identity, source->UserName);
    item->pAuthenticatorElement = public_element(ElementId_Authenticator, source->Password);
    if (source->PackageSid)
        item->pPackageSid = public_element(ElementId_PackageSid, source->PackageSid);
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    item->LastModified.dwLowDateTime = now.dwLowDateTime;
    item->LastModified.dwHighDateTime = now.dwHighDateTime;
    if (!item->pResourceElement || !item->pIdentityElement || !item->pAuthenticatorElement ||
        (source->PackageSid && !item->pPackageSid)) {
        VaultFree(item);
        return nullptr;
    }
    return item;
}

static void vault_release(void *memory)
{
    if (!memory)
        return;
    VAULT_ALLOC_HEAD *head = vault_head(memory);
    if (!head) {
        HeapFree(GetProcessHeap(), 0, memory);
        return;
    }
    switch (head->Kind) {
    case VAULT_ALLOC_ELEMENT: {
        VAULT_ITEM_ELEMENT *element = memory;
        if (element->ItemValue.Type == ElementType_String)
            vault_release(element->ItemValue.Value.String);
        break;
    }
    case VAULT_ALLOC_ELEMENT_ARRAY: {
        VAULT_ITEM_ELEMENT *elements = memory;
        for (SIZE_T i = 0; i < head->Count; i++) {
            if (elements[i].ItemValue.Type == ElementType_String)
                vault_release(elements[i].ItemValue.Value.String);
        }
        break;
    }
    case VAULT_ALLOC_ITEM: {
        VAULT_ITEM *item = memory;
        vault_release(item->pszCredentialFriendlyName);
        vault_release(item->pResourceElement);
        vault_release(item->pIdentityElement);
        vault_release(item->pAuthenticatorElement);
        vault_release(item->pPackageSid);
        vault_release(item->pPropertyElements);
        break;
    }
    case VAULT_ALLOC_ITEM_ARRAY: {
        VAULT_ITEM *items = memory;
        for (SIZE_T i = 0; i < head->Count; i++) {
            vault_release(items[i].pszCredentialFriendlyName);
            vault_release(items[i].pResourceElement);
            vault_release(items[i].pIdentityElement);
            vault_release(items[i].pAuthenticatorElement);
            vault_release(items[i].pPackageSid);
            vault_release(items[i].pPropertyElements);
        }
        break;
    }
    case VAULT_ALLOC_SCHEMA: {
        VAULT_ITEM_SCHEMA *schema = memory;
        vault_release(schema->pszSchemaFriendlyName);
        vault_release(schema->pResourceElement);
        vault_release(schema->pPropertyElements);
        break;
    }
    case VAULT_ALLOC_SETTING_UNITS: {
        SETTING_UNIT *units = memory;
        for (SIZE_T i = 0; i < head->Count; i++) {
            vault_release(units[i].pwszId);
            vault_release(units[i].settingData.pbData);
        }
        break;
    }
    default:
        break;
    }
    SecureZeroMemory(memory, head->Size);
    HeapFree(GetProcessHeap(), 0, head);
}

WINBASEAPI void WINAPI VaultFree(void *memory)
{
    vault_release(memory);
}

static PUBLIC_VAULT *public_vault(VAULT_HANDLE handle)
{
    PUBLIC_VAULT *vault = handle;
    return vault && vault->Magic == PUBLIC_VAULT_MAGIC ? vault : nullptr;
}

WINBASEAPI DWORD WINAPI VaultOpenVault(GUID *VaultId, DWORD Flags, VAULT_HANDLE *Vault)
{
    if (!Vault)
        return ERROR_INVALID_PARAMETER;
    *Vault = nullptr;
    if (VaultId && memcmp(VaultId, &g_web_vault, sizeof(GUID)))
        return ERROR_NOT_FOUND;
    PUBLIC_VAULT *vault = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*vault));
    if (!vault)
        return ERROR_OUTOFMEMORY;
    vault->Magic = PUBLIC_VAULT_MAGIC;
    vault->Id = g_web_vault;
    *Vault = vault;
    return ERROR_SUCCESS;
}

WINBASEAPI DWORD WINAPI VaultCloseVault(VAULT_HANDLE *Vault)
{
    if (!Vault)
        return ERROR_INVALID_PARAMETER;
    PUBLIC_VAULT *vault = public_vault(*Vault);
    if (!vault)
        return ERROR_INVALID_HANDLE;
    vault->Magic = 0;
    HeapFree(GetProcessHeap(), 0, vault);
    *Vault = nullptr;
    return ERROR_SUCCESS;
}

WINBASEAPI DWORD WINAPI VaultAddItem(VAULT_HANDLE Vault, const VAULT_ITEM *Item, void *Reserved, HWND Parent,
                                     DWORD Flags)
{
    if (!public_vault(Vault) || !Item)
        return ERROR_INVALID_PARAMETER;
    if (memcmp(&Item->SchemaId, &g_web_schema, sizeof(GUID)))
        return ERROR_NOT_FOUND;
    const WCHAR *resource = element_string(Item->pResourceElement);
    const WCHAR *identity = element_string(Item->pIdentityElement);
    const WCHAR *authenticator = element_string(Item->pAuthenticatorElement);
    if (!resource || !identity || !authenticator)
        return ERROR_INVALID_PARAMETER;
    HSTRING r = nullptr, u = nullptr, p = nullptr;
    HRESULT hr = WindowsCreateString(resource, (UINT32)wcslen(resource), &r);
    if (SUCCEEDED(hr))
        hr = WindowsCreateString(identity, (UINT32)wcslen(identity), &u);
    if (SUCCEEDED(hr))
        hr = WindowsCreateString(authenticator, (UINT32)wcslen(authenticator), &p);
    DWORD error = SUCCEEDED(hr)
                      ? error_of(store_add(r, u, p, nullptr, nullptr, (Item->dwFlags & LOCAL_HIDDEN) != 0,
                                           element_string(Item->pPackageSid)))
                      : error_of(hr);
    WindowsDeleteString(r);
    WindowsDeleteString(u);
    WindowsDeleteString(p);
    return error;
}

WINBASEAPI DWORD WINAPI VaultRemoveItem(VAULT_HANDLE Vault, const GUID *SchemaId, const VAULT_ITEM_ELEMENT *Resource,
                                        const VAULT_ITEM_ELEMENT *Identity, const VAULT_ITEM_ELEMENT *PackageSid,
                                        DWORD Flags)
{
    if (!public_vault(Vault) || !SchemaId || !Resource || !Identity || memcmp(SchemaId, &g_web_schema, sizeof(GUID)))
        return ERROR_INVALID_PARAMETER;
    const WCHAR *resource = element_string(Resource), *identity = element_string(Identity);
    if (!resource || !identity)
        return ERROR_INVALID_PARAMETER;
    HSTRING r = nullptr, u = nullptr;
    HRESULT hr = WindowsCreateString(resource, (UINT32)wcslen(resource), &r);
    if (SUCCEEDED(hr))
        hr = WindowsCreateString(identity, (UINT32)wcslen(identity), &u);
    DWORD error = SUCCEEDED(hr)
                      ? error_of(store_remove(r, u, element_string(PackageSid)))
                      : error_of(hr);
    WindowsDeleteString(r);
    WindowsDeleteString(u);
    return error;
}

static DWORD find_item(const GUID *SchemaId, const WCHAR *resource, const WCHAR *identity, const WCHAR *package,
                       VAULT_ITEM **out)
{
    *out = nullptr;
    if (!SchemaId || memcmp(SchemaId, &g_web_schema, sizeof(GUID)) || !resource || !identity)
        return ERROR_INVALID_PARAMETER;
    HANDLE mutex = nullptr;
    if (!lock_vault(&mutex))
        return GetLastError();
    LOCAL_STORE store = {};
    HRESULT hr = load_store(&store);
    DWORD error = ERROR_SUCCESS;
    if (FAILED(hr)) {
        error = error_of(hr);
    } else {
        DWORD at = store.Count;
        for (DWORD i = 0; i < store.Count; i++)
            if (same(store.Items[i].Resource, resource) && same(store.Items[i].UserName, identity) &&
                (package ? same(store.Items[i].PackageSid, package) : package_visible(&store.Items[i]))) {
                at = i;
                break;
            }
        if (at == store.Count) {
            error = ERROR_NOT_FOUND;
        } else {
            *out = public_item(&store.Items[at]);
            if (!*out)
                error = ERROR_OUTOFMEMORY;
        }
    }
    store_free(&store);
    unlock_vault(mutex);
    return error;
}

WINBASEAPI DWORD WINAPI VaultGetItem(VAULT_HANDLE Vault, const GUID *SchemaId, const VAULT_ITEM_ELEMENT *Resource,
                                     const VAULT_ITEM_ELEMENT *Identity, const VAULT_ITEM_ELEMENT *PackageSid,
                                     HWND Owner, DWORD Flags, VAULT_ITEM **Item)
{
    if (!public_vault(Vault) || !Item || *Item)
        return ERROR_INVALID_PARAMETER;
    return find_item(SchemaId, element_string(Resource), element_string(Identity), element_string(PackageSid), Item);
}

static DWORD item_array(const GUID *SchemaId, const VAULT_ITEM_ELEMENT *value, BOOL all, DWORD *count,
                        VAULT_ITEM **items)
{
    if (!SchemaId || memcmp(SchemaId, &g_web_schema, sizeof(GUID)) || !count || !items)
        return ERROR_INVALID_PARAMETER;
    *count = 0;
    *items = nullptr;
    const WCHAR *match = element_string(value);
    if (!all && !match)
        return ERROR_INVALID_PARAMETER;
    HANDLE mutex = nullptr;
    if (!lock_vault(&mutex))
        return GetLastError();
    LOCAL_STORE store = {};
    HRESULT hr = load_store(&store);
    DWORD error = ERROR_SUCCESS;
    if (FAILED(hr)) {
        error = error_of(hr);
    } else {
        DWORD matches = 0;
        for (DWORD i = 0; i < store.Count; i++)
            if (package_visible(&store.Items[i]) &&
                (all || (value->SchemaElementId == ElementId_Resource && same(store.Items[i].Resource, match)) ||
                 (value->SchemaElementId == ElementId_Identity && same(store.Items[i].UserName, match))))
                matches++;
        VAULT_ITEM *list = matches ? vault_alloc(VAULT_ALLOC_ITEM_ARRAY, matches, matches * sizeof(*list)) : nullptr;
        if (matches && !list) {
            error = ERROR_OUTOFMEMORY;
        } else {
            DWORD at = 0;
            for (DWORD i = 0; i < store.Count && !error; i++)
                if (package_visible(&store.Items[i]) &&
                    (all || (value->SchemaElementId == ElementId_Resource && same(store.Items[i].Resource, match)) ||
                     (value->SchemaElementId == ElementId_Identity && same(store.Items[i].UserName, match)))) {
                    VAULT_ITEM *item = public_item(&store.Items[i]);
                    if (!item) {
                        error = ERROR_OUTOFMEMORY;
                        break;
                    }
                    list[at++] = *item;
                    vault_release_shell(item);
                }
            if (!error) {
                *count = matches;
                *items = list;
            } else {
                vault_release(list);
            }
        }
    }
    store_free(&store);
    unlock_vault(mutex);
    return error;
}

WINBASEAPI DWORD WINAPI VaultFindItems(VAULT_HANDLE Vault, const GUID *SchemaId, const VAULT_ITEM_ELEMENT *Value,
                                       HWND Parent, DWORD Flags, DWORD *Count, VAULT_ITEM **Items)
{
    if (!public_vault(Vault))
        return ERROR_INVALID_PARAMETER;
    return item_array(SchemaId, Value, FALSE, Count, Items);
}

WINBASEAPI DWORD WINAPI VaultEnumerateItems(VAULT_HANDLE Vault, DWORD Flags, DWORD *Count, VAULT_ITEM **Items)
{
    if (!public_vault(Vault))
        return ERROR_INVALID_PARAMETER;
    return item_array(&g_web_schema, nullptr, TRUE, Count, Items);
}

WINBASEAPI DWORD WINAPI VaultEnumerateVaults(DWORD Flags, DWORD *Count, GUID **Vaults)
{
    if (!Count || !Vaults)
        return ERROR_INVALID_PARAMETER;
    *Count = 1;
    *Vaults = vault_alloc(VAULT_ALLOC_GUID_ARRAY, 1, sizeof(GUID));
    if (!*Vaults)
        return ERROR_OUTOFMEMORY;
    **Vaults = g_web_vault;
    return ERROR_SUCCESS;
}

WINBASEAPI DWORD WINAPI VaultGetInformation(VAULT_HANDLE Vault, DWORD Flags, VAULT_INFORMATION *Information)
{
    PUBLIC_VAULT *vault = public_vault(Vault);
    if (!vault || !Information)
        return ERROR_INVALID_PARAMETER;
    memset(Information, 0, sizeof(*Information));
    Information->Type = InfoVaultId;
    Information->Value.VaultId = vault->Id;
    return ERROR_SUCCESS;
}

WINBASEAPI DWORD WINAPI VaultCreateItemType(VAULT_HANDLE Vault, const VAULT_ITEM_SCHEMA *Schema, DWORD Flags)
{
    return public_vault(Vault) && Schema && !memcmp(&Schema->SchemaId, &g_web_schema, sizeof(GUID))
               ? ERROR_SUCCESS
               : ERROR_INVALID_PARAMETER;
}

WINBASEAPI DWORD WINAPI VaultDeleteItemType(VAULT_HANDLE Vault, const GUID *SchemaId, DWORD Flags)
{
    return public_vault(Vault) && SchemaId && !memcmp(SchemaId, &g_web_schema, sizeof(GUID))
               ? ERROR_ACCESS_DENIED
               : ERROR_INVALID_PARAMETER;
}

static VAULT_ITEM_SCHEMA *web_schema(void)
{
    VAULT_ITEM_SCHEMA *schema = vault_alloc(VAULT_ALLOC_SCHEMA, 1, sizeof(*schema));
    if (!schema)
        return nullptr;
    schema->SchemaId = g_web_schema;
    schema->pszSchemaFriendlyName = heap_string(L"Web Password");
    VAULT_SCHEMA_ELEMENT *elements = vault_alloc(VAULT_ALLOC_SCHEMA_ELEMENTS, 3, 3 * sizeof(*elements));
    if (!schema->pszSchemaFriendlyName || !elements) {
        vault_release(schema->pszSchemaFriendlyName);
        schema->pszSchemaFriendlyName = nullptr;
        vault_release(elements);
        vault_release(schema);
        return nullptr;
    }
    elements[0] = (VAULT_SCHEMA_ELEMENT){ElementId_Resource, ElementType_String, SchemaElement_ProtectedAlways, 0};
    elements[1] = (VAULT_SCHEMA_ELEMENT){ElementId_Identity, ElementType_String, SchemaElement_ProtectedAlways, 0};
    elements[2] = (VAULT_SCHEMA_ELEMENT){ElementId_Authenticator, ElementType_String,
                                         SchemaElement_ProtectedAlways, 0};
    schema->pResourceElement = &elements[0];
    schema->pIdentityElement = &elements[1];
    schema->pAuthenticatorElement = &elements[2];
    return schema;
}

WINBASEAPI DWORD WINAPI VaultEnumerateItemTypes(VAULT_HANDLE Vault, DWORD Flags, DWORD *Count,
                                                VAULT_ITEM_SCHEMA **Types)
{
    if (!public_vault(Vault) || !Count || !Types)
        return ERROR_INVALID_PARAMETER;
    *Types = web_schema();
    if (!*Types)
        return ERROR_OUTOFMEMORY;
    *Count = 1;
    return ERROR_SUCCESS;
}

WINBASEAPI DWORD WINAPI VaultGetItemType(VAULT_HANDLE Vault, const GUID *SchemaId, DWORD Flags,
                                         VAULT_ITEM_SCHEMA **Type)
{
    if (!public_vault(Vault) || !SchemaId || !Type || memcmp(SchemaId, &g_web_schema, sizeof(GUID)))
        return ERROR_INVALID_PARAMETER;
    *Type = web_schema();
    return *Type ? ERROR_SUCCESS : ERROR_OUTOFMEMORY;
}

WINBASEAPI DWORD WINAPI GetSettingUnits(PCWSTR SyncContext, ULONG *Count, SETTING_UNIT **Units)
{
    if (SyncContext || !Count || !Units || *Units)
        return ERROR_INVALID_PARAMETER;
    *Count = 0;
    *Units = nullptr;
    return ERROR_SUCCESS;
}

WINBASEAPI DWORD WINAPI GetSettingUnit(PCWSTR SyncContext, PCWSTR Id, SETTING_UNIT **Unit)
{
    if (SyncContext || !Id || !Unit || *Unit)
        return ERROR_INVALID_PARAMETER;
    return ERROR_NOT_FOUND;
}

WINBASEAPI DWORD WINAPI ApplySettingUnit(PCWSTR SyncContext, SETTING_UNIT *Unit)
{
    if (SyncContext || !Unit)
        return ERROR_INVALID_PARAMETER;
    return ERROR_CALL_NOT_IMPLEMENTED;
}

WINBASEAPI DWORD WINAPI RemoveSettingUnit(PCWSTR SyncContext, PCWSTR Id)
{
    if (SyncContext || !Id)
        return ERROR_INVALID_PARAMETER;
    return ERROR_NOT_FOUND;
}

WINBASEAPI DWORD WINAPI TriggerSync(PCWSTR SyncContext)
{
    return SyncContext ? ERROR_INVALID_PARAMETER : ERROR_SUCCESS;
}

WINBASEAPI DWORD WINAPI GetSettingUnitInfo(PCWSTR Id, PWSTR *Account, PWSTR *Provider, PWSTR *Authority,
                                           GUID *ProviderId)
{
    if (!Id || !Account || !Provider || !Authority || !ProviderId)
        return ERROR_INVALID_PARAMETER;
    *Account = *Provider = *Authority = nullptr;
    memset(ProviderId, 0, sizeof(*ProviderId));
    return ERROR_NOT_FOUND;
}

WINBASEAPI void WINAPI FreeSettingUnits(ULONG Count, SETTING_UNIT *Units)
{
    if (!Units)
        return;
    for (ULONG i = 0; i < Count; i++) {
        HeapFree(GetProcessHeap(), 0, Units[i].pwszId);
        HeapFree(GetProcessHeap(), 0, Units[i].settingData.pbData);
    }
    HeapFree(GetProcessHeap(), 0, Units);
}
