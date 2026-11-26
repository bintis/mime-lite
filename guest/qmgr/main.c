/* A process-local BITS download queue, using WinHTTP and temporary files on the destination volume. */
#include <mime/win32/bits.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winhttp.h>
#include <limits.h>

#define BG_E_NOT_FOUND ((HRESULT)0x80200001)
#define BG_E_INVALID_STATE ((HRESULT)0x80200002)
#define BG_E_EMPTY ((HRESULT)0x80200003)
#define BG_E_ERROR_INFORMATION_UNAVAILABLE ((HRESULT)0x8020000f)
#define BG_E_INSUFFICIENT_RANGE_SUPPORT ((HRESULT)0x80200013)
#define BG_E_INVALID_SERVER_RESPONSE ((HRESULT)0x8020001b)
#define BG_E_INVALID_RANGE ((HRESULT)0x8020002b)
#define BG_E_OVERLAPPING_RANGES ((HRESULT)0x8020002c)
#define BG_E_TOO_MANY_RANGES_IN_FILE ((HRESULT)0x80200052)
#define BG_S_PARTIAL_COMPLETE ((HRESULT)0x00200017)
#define BG_ERROR_CONTEXT_LOCAL_FILE 4
#define BG_ERROR_CONTEXT_REMOTE_FILE 5
#define BG_ERROR_CONTEXT_GENERAL_TRANSPORT 6
#define JOB_LIMIT 300

typedef struct BITS_FILE BITS_FILE;
struct BITS_FILE {
    IBackgroundCopyFile iface;
    LONG refs;
    SRWLOCK lock;
    BITS_FILE *next;
    WCHAR *remote, *local;
    WCHAR temp[MAX_PATH];
    BG_FILE_PROGRESS progress;
    BG_FILE_RANGE *ranges;
    DWORD range_count;
};

typedef struct BITS_JOB BITS_JOB;
struct BITS_JOB {
    IBackgroundCopyJob iface;
    LONG refs;
    SRWLOCK lock;
    BITS_JOB *next;
    GUID id;
    WCHAR *name, *description, *proxy, *bypass;
    BITS_FILE *files, *tail, *failed_file;
    IBackgroundCopyCallback *callback;
    BG_JOB_STATE state;
    BG_JOB_PRIORITY priority;
    BG_JOB_PROXY_USAGE proxy_usage;
    BG_JOB_TIMES times;
    ULONG file_count, notify, minimum_retry, timeout, errors;
    ULONG maximum_time;
    DWORD cache_flags;
    ULONGLONG deadline;
    DWORD error_context;
    HRESULT error;
    BOOL worker;
};

typedef struct {
    IBackgroundCopyError iface;
    LONG refs;
    HRESULT hr;
    DWORD context;
    BITS_FILE *file;
} BITS_ERROR;

static SRWLOCK g_queue_lock;
static BITS_JOB *g_queue;
static ULONG g_job_count;

static void *allocate(SIZE_T bytes)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes);
}

static void release(void *object)
{
    if (object)
        HeapFree(GetProcessHeap(), 0, object);
}

static WCHAR *duplicate(const WCHAR *value, SIZE_T length)
{
    WCHAR *copy = allocate((length + 1) * sizeof(WCHAR));
    if (copy && length)
        memcpy(copy, value, length * sizeof(WCHAR));
    return copy;
}

static HRESULT export_string(const WCHAR *value, LPWSTR *out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!value)
        return S_OK;
    SIZE_T bytes = (wcslen(value) + 1) * sizeof(WCHAR);
    *out = CoTaskMemAlloc(bytes);
    if (!*out)
        return E_OUTOFMEMORY;
    memcpy(*out, value, bytes);
    return S_OK;
}

static HRESULT last_error(void)
{
    DWORD error = GetLastError();
    return error ? HRESULT_FROM_WIN32(error) : E_FAIL;
}

static HRESULT STDMETHODCALLTYPE file_query(IBackgroundCopyFile *iface, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualGUID(iid, &IID_IUnknown) && !IsEqualGUID(iid, &IID_IBackgroundCopyFile))
        return E_NOINTERFACE;
    *out = iface;
    iface->lpVtbl->AddRef(iface);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE file_addref(IBackgroundCopyFile *iface)
{
    return InterlockedIncrement(&((BITS_FILE *)iface)->refs);
}

static void discard_temp(BITS_FILE *file)
{
    if (file->temp[0]) {
        DeleteFileW(file->temp);
        file->temp[0] = 0;
    }
}

static ULONG STDMETHODCALLTYPE file_release(IBackgroundCopyFile *iface)
{
    BITS_FILE *file = (BITS_FILE *)iface;
    ULONG count = InterlockedDecrement(&file->refs);
    if (!count) {
        discard_temp(file);
        release(file->remote);
        release(file->local);
        release(file->ranges);
        release(file);
    }
    return count;
}

static HRESULT STDMETHODCALLTYPE file_remote(IBackgroundCopyFile *iface, LPWSTR *out)
{
    return export_string(((BITS_FILE *)iface)->remote, out);
}

static HRESULT STDMETHODCALLTYPE file_local(IBackgroundCopyFile *iface, LPWSTR *out)
{
    return export_string(((BITS_FILE *)iface)->local, out);
}

static HRESULT STDMETHODCALLTYPE file_progress(IBackgroundCopyFile *iface, BG_FILE_PROGRESS *out)
{
    if (!out)
        return E_POINTER;
    BITS_FILE *file = (BITS_FILE *)iface;
    AcquireSRWLockShared(&file->lock);
    *out = file->progress;
    ReleaseSRWLockShared(&file->lock);
    return S_OK;
}

static const IBackgroundCopyFileVtbl file_vtbl = {
    file_query, file_addref, file_release, file_remote, file_local, file_progress
};

static HRESULT STDMETHODCALLTYPE error_query(IBackgroundCopyError *iface, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualGUID(iid, &IID_IUnknown) && !IsEqualGUID(iid, &IID_IBackgroundCopyError))
        return E_NOINTERFACE;
    *out = iface;
    iface->lpVtbl->AddRef(iface);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE error_addref(IBackgroundCopyError *iface)
{
    return InterlockedIncrement(&((BITS_ERROR *)iface)->refs);
}

static ULONG STDMETHODCALLTYPE error_release(IBackgroundCopyError *iface)
{
    BITS_ERROR *error = (BITS_ERROR *)iface;
    ULONG count = InterlockedDecrement(&error->refs);
    if (!count) {
        if (error->file)
            file_release(&error->file->iface);
        release(error);
    }
    return count;
}

static HRESULT STDMETHODCALLTYPE error_code(IBackgroundCopyError *iface, DWORD *context, HRESULT *code)
{
    if (!context || !code)
        return E_POINTER;
    BITS_ERROR *error = (BITS_ERROR *)iface;
    *context = error->context;
    *code = error->hr;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE error_file(IBackgroundCopyError *iface, IBackgroundCopyFile **out)
{
    if (!out)
        return E_POINTER;
    BITS_FILE *file = ((BITS_ERROR *)iface)->file;
    *out = file ? &file->iface : nullptr;
    if (!file)
        return BG_E_ERROR_INFORMATION_UNAVAILABLE;
    file_addref(*out);
    return S_OK;
}

static HRESULT describe_error(HRESULT hr, DWORD language, LPWSTR *out)
{
    WCHAR text[512];
    DWORD id = HRESULT_FACILITY(hr) == FACILITY_WIN32 ? HRESULT_CODE(hr) : (DWORD)hr;
    DWORD length = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                  nullptr, id, language, text, ARRAYSIZE(text), nullptr);
    return export_string(length ? text : L"The background file transfer failed.", out);
}

static HRESULT STDMETHODCALLTYPE error_description(IBackgroundCopyError *iface, DWORD language, LPWSTR *out)
{
    return describe_error(((BITS_ERROR *)iface)->hr, language, out);
}

static HRESULT STDMETHODCALLTYPE error_context(IBackgroundCopyError *iface, DWORD language, LPWSTR *out)
{
    DWORD context = ((BITS_ERROR *)iface)->context;
    return export_string(context == BG_ERROR_CONTEXT_LOCAL_FILE ? L"Local file" : L"HTTP transfer", out);
}

static HRESULT STDMETHODCALLTYPE error_protocol(IBackgroundCopyError *iface, LPWSTR *out)
{
    BITS_FILE *file = ((BITS_ERROR *)iface)->file;
    BOOL encrypted = file && wcslen(file->remote) >= 8 &&
                     CompareStringOrdinal(file->remote, 8, L"https://", 8, TRUE) == CSTR_EQUAL;
    return export_string(encrypted ? L"HTTPS" : L"HTTP", out);
}

static const IBackgroundCopyErrorVtbl error_vtbl = {
    error_query, error_addref, error_release, error_code, error_file, error_description, error_context, error_protocol
};

/* Both enumerators have the same ABI. They keep a snapshot of the objects alive. */
typedef struct BITS_ENUM BITS_ENUM;
typedef struct {
    HRESULT (STDMETHODCALLTYPE *query)(BITS_ENUM *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *addref)(BITS_ENUM *);
    ULONG (STDMETHODCALLTYPE *release)(BITS_ENUM *);
    HRESULT (STDMETHODCALLTYPE *next)(BITS_ENUM *, ULONG, IUnknown **, ULONG *);
    HRESULT (STDMETHODCALLTYPE *skip)(BITS_ENUM *, ULONG);
    HRESULT (STDMETHODCALLTYPE *reset)(BITS_ENUM *);
    HRESULT (STDMETHODCALLTYPE *clone)(BITS_ENUM *, BITS_ENUM **);
    HRESULT (STDMETHODCALLTYPE *count)(BITS_ENUM *, ULONG *);
} BITS_ENUM_VTBL;
struct BITS_ENUM {
    const BITS_ENUM_VTBL *vtbl;
    LONG refs;
    const IID *iid;
    ULONG count, position;
    IUnknown *items[];
};

static BITS_ENUM *new_enum(const IID *iid, ULONG count);

static HRESULT STDMETHODCALLTYPE enum_query(BITS_ENUM *enumerator, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualGUID(iid, &IID_IUnknown) && !IsEqualGUID(iid, enumerator->iid))
        return E_NOINTERFACE;
    *out = enumerator;
    InterlockedIncrement(&enumerator->refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE enum_addref(BITS_ENUM *enumerator)
{
    return InterlockedIncrement(&enumerator->refs);
}

static ULONG STDMETHODCALLTYPE enum_release(BITS_ENUM *enumerator)
{
    ULONG count = InterlockedDecrement(&enumerator->refs);
    if (!count) {
        for (ULONG i = 0; i < enumerator->count; i++)
            enumerator->items[i]->lpVtbl->Release(enumerator->items[i]);
        release(enumerator);
    }
    return count;
}

static HRESULT STDMETHODCALLTYPE enum_next(BITS_ENUM *enumerator, ULONG count, IUnknown **out, ULONG *fetched)
{
    if (fetched)
        *fetched = 0;
    if (!out || (!fetched && count != 1))
        return E_INVALIDARG;
    ULONG returned = min(count, enumerator->count - enumerator->position);
    for (ULONG i = 0; i < returned; i++) {
        IUnknown *item = enumerator->items[enumerator->position++];
        item->lpVtbl->AddRef(item);
        out[i] = item;
    }
    if (fetched)
        *fetched = returned;
    return returned == count ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE enum_skip(BITS_ENUM *enumerator, ULONG count)
{
    ULONG skipped = min(count, enumerator->count - enumerator->position);
    enumerator->position += skipped;
    return skipped == count ? S_OK : S_FALSE;
}

static HRESULT STDMETHODCALLTYPE enum_reset(BITS_ENUM *enumerator)
{
    enumerator->position = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_clone(BITS_ENUM *enumerator, BITS_ENUM **out)
{
    if (!out)
        return E_POINTER;
    BITS_ENUM *copy = new_enum(enumerator->iid, enumerator->count);
    *out = copy;
    if (!copy)
        return E_OUTOFMEMORY;
    copy->position = enumerator->position;
    for (ULONG i = 0; i < copy->count; i++) {
        copy->items[i] = enumerator->items[i];
        copy->items[i]->lpVtbl->AddRef(copy->items[i]);
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE enum_count(BITS_ENUM *enumerator, ULONG *out)
{
    if (!out)
        return E_POINTER;
    *out = enumerator->count;
    return S_OK;
}

static const BITS_ENUM_VTBL enum_vtbl = {
    enum_query, enum_addref, enum_release, enum_next, enum_skip, enum_reset, enum_clone, enum_count
};

static BITS_ENUM *new_enum(const IID *iid, ULONG count)
{
#ifdef __i386__
    if (count > (ULONG)(((SIZE_T)-1 - sizeof(BITS_ENUM)) / sizeof(IUnknown *)))
        return nullptr;
#endif
    BITS_ENUM *enumerator = allocate(sizeof(*enumerator) + count * sizeof(IUnknown *));
    if (enumerator) {
        enumerator->vtbl = &enum_vtbl;
        enumerator->iid = iid;
        enumerator->count = count;
        enumerator->refs = 1;
    }
    return enumerator;
}

static HRESULT STDMETHODCALLTYPE job_query(IBackgroundCopyJob *iface, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualGUID(iid, &IID_IUnknown) && !IsEqualGUID(iid, &IID_IBackgroundCopyJob) &&
        !IsEqualGUID(iid, &IID_IBackgroundCopyJob2) && !IsEqualGUID(iid, &IID_IBackgroundCopyJob3) &&
        !IsEqualGUID(iid, &IID_IBackgroundCopyJob4)) {
        DbgPrint("qmgr: unsupported job interface %08x-%04x-%04x\n", iid->Data1, iid->Data2, iid->Data3);
        return E_NOINTERFACE;
    }
    *out = iface;
    iface->lpVtbl->AddRef(iface);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE job_addref(IBackgroundCopyJob *iface)
{
    return InterlockedIncrement(&((BITS_JOB *)iface)->refs);
}

static ULONG STDMETHODCALLTYPE job_release(IBackgroundCopyJob *iface)
{
    BITS_JOB *job = (BITS_JOB *)iface;
    ULONG count = InterlockedDecrement(&job->refs);
    if (!count) {
        for (BITS_FILE *file = job->files; file;) {
            BITS_FILE *next = file->next;
            file_release(&file->iface);
            file = next;
        }
        if (job->callback)
            job->callback->lpVtbl->Release(job->callback);
        release(job->name);
        release(job->description);
        release(job->proxy);
        release(job->bypass);
        release(job);
    }
    return count;
}

static void remove_job(BITS_JOB *job)
{
    AcquireSRWLockExclusive(&g_queue_lock);
    BITS_JOB **link = &g_queue;
    while (*link && *link != job)
        link = &(*link)->next;
    BOOL found = *link != nullptr;
    if (found) {
        *link = job->next;
        g_job_count--;
    }
    ReleaseSRWLockExclusive(&g_queue_lock);
    if (found)
        job_release(&job->iface);
}

static void set_state(BITS_JOB *job, BG_JOB_STATE state)
{
    job->state = state;
    GetSystemTimeAsFileTime(&job->times.ModificationTime);
    if (state == BG_JOB_STATE_TRANSFERRED)
        job->times.TransferCompletionTime = job->times.ModificationTime;
}

static HRESULT validate_file(LPCWSTR remote, LPCWSTR local)
{
    if (!remote || !local || !*remote || !*local)
        return E_INVALIDARG;
    URL_COMPONENTS url = {.dwStructSize = sizeof(url), .dwHostNameLength = (DWORD)-1};
    if (!WinHttpCrackUrl(remote, 0, 0, &url) || !url.dwHostNameLength ||
        (url.nScheme != INTERNET_SCHEME_HTTP && url.nScheme != INTERNET_SCHEME_HTTPS))
        return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    WCHAR absolute[MAX_PATH];
    WCHAR *leaf = nullptr;
    DWORD size = GetFullPathNameW(local, ARRAYSIZE(absolute), absolute, &leaf);
    if (!size || size >= ARRAYSIZE(absolute) || !leaf || !*leaf ||
        (RtlDetermineDosPathNameType_U(local) != RtlPathTypeDriveAbsolute &&
         RtlDetermineDosPathNameType_U(local) != RtlPathTypeUncAbsolute))
        return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    return S_OK;
}

static HRESULT add_files(IBackgroundCopyJob *iface, ULONG count, BG_FILE_INFO *inputs,
                         DWORD range_count, const BG_FILE_RANGE *ranges)
{
    if (!count || !inputs)
        return E_INVALIDARG;
    BITS_JOB *job = (BITS_JOB *)iface;
    BITS_FILE *head = nullptr, *tail = nullptr;
    HRESULT hr = S_OK;
    for (ULONG i = 0; i < count; i++) {
        LPCWSTR remote = inputs[i].RemoteName, local = inputs[i].LocalName;
        hr = validate_file(remote, local);
        if (FAILED(hr))
            break;
        BITS_FILE *file = allocate(sizeof(*file));
        if (!file) {
            hr = E_OUTOFMEMORY;
            break;
        }
        file->iface.lpVtbl = &file_vtbl;
        file->refs = 1;
        file->progress.BytesTotal = BG_SIZE_UNKNOWN;
        file->remote = duplicate(remote, wcslen(remote));
        file->local = duplicate(local, wcslen(local));
        if (range_count) {
            file->ranges = allocate(range_count * sizeof(*ranges));
            if (file->ranges) {
                memcpy(file->ranges, ranges, range_count * sizeof(*ranges));
                file->range_count = range_count;
            }
        }
        if (!file->remote || !file->local || (range_count && !file->ranges)) {
            file_release(&file->iface);
            hr = E_OUTOFMEMORY;
            break;
        }
        if (tail)
            tail->next = file;
        else
            head = file;
        tail = file;
    }
    if (SUCCEEDED(hr)) {
        AcquireSRWLockExclusive(&job->lock);
        if (job->worker || job->state != BG_JOB_STATE_SUSPENDED || count > ULONG_MAX - job->file_count) {
            hr = BG_E_INVALID_STATE;
        } else {
            if (job->tail)
                job->tail->next = head;
            else
                job->files = head;
            job->tail = tail;
            job->file_count += count;
            GetSystemTimeAsFileTime(&job->times.ModificationTime);
            head = nullptr;
        }
        ReleaseSRWLockExclusive(&job->lock);
    }
    while (head) {
        BITS_FILE *next = head->next;
        file_release(&head->iface);
        head = next;
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE job_add_files(IBackgroundCopyJob *iface, ULONG count, BG_FILE_INFO *inputs)
{
    return add_files(iface, count, inputs, 0, nullptr);
}

static HRESULT STDMETHODCALLTYPE job_add_file(IBackgroundCopyJob *iface, LPCWSTR remote, LPCWSTR local)
{
    BG_FILE_INFO item = {(LPWSTR)remote, (LPWSTR)local};
    return add_files(iface, 1, &item, 0, nullptr);
}

static HRESULT STDMETHODCALLTYPE job_add_ranges(IBackgroundCopyJob *iface, LPCWSTR remote, LPCWSTR local,
                                               DWORD count, BG_FILE_RANGE *ranges)
{
    if (!count || !ranges)
        return E_INVALIDARG;
    if (count > 500)
        return BG_E_TOO_MANY_RANGES_IN_FILE;
    for (DWORD i = 0; i < count; i++) {
        ULONGLONG start = ranges[i].InitialOffset, length = ranges[i].Length;
        if (start == BG_LENGTH_TO_EOF || !length || (length != BG_LENGTH_TO_EOF && length > BG_LENGTH_TO_EOF - start))
            return BG_E_INVALID_RANGE;
        ULONGLONG end = length == BG_LENGTH_TO_EOF ? BG_LENGTH_TO_EOF : start + length;
        for (DWORD j = 0; j < i; j++) {
            ULONGLONG other_start = ranges[j].InitialOffset, other_length = ranges[j].Length;
            ULONGLONG other_end = other_length == BG_LENGTH_TO_EOF ? BG_LENGTH_TO_EOF : other_start + other_length;
            if (start < other_end && other_start < end)
                return BG_E_OVERLAPPING_RANGES;
        }
    }
    if (count == 1 && !ranges[0].InitialOffset && ranges[0].Length == BG_LENGTH_TO_EOF)
        return job_add_file(iface, remote, local);
    BG_FILE_INFO item = {(LPWSTR)remote, (LPWSTR)local};
    return add_files(iface, 1, &item, count, ranges);
}

static HRESULT STDMETHODCALLTYPE job_enum(IBackgroundCopyJob *iface, IEnumBackgroundCopyFiles **out)
{
    if (!out)
        return E_POINTER;
    BITS_JOB *job = (BITS_JOB *)iface;
    AcquireSRWLockShared(&job->lock);
    BITS_ENUM *enumerator = new_enum(&IID_IEnumBackgroundCopyFiles, job->file_count);
    if (enumerator) {
        ULONG i = 0;
        for (BITS_FILE *file = job->files; file; file = file->next) {
            file_addref(&file->iface);
            enumerator->items[i++] = (IUnknown *)&file->iface;
        }
    }
    ReleaseSRWLockShared(&job->lock);
    *out = (IEnumBackgroundCopyFiles *)enumerator;
    return enumerator ? S_OK : E_OUTOFMEMORY;
}

static HRESULT advance_transfer(BITS_JOB *job, BG_JOB_STATE state)
{
    AcquireSRWLockExclusive(&job->lock);
    HRESULT hr = S_OK;
    if (job->state == BG_JOB_STATE_CANCELLED || job->state == BG_JOB_STATE_SUSPENDED)
        hr = E_ABORT;
    else if (job->deadline && GetTickCount64() >= job->deadline)
        hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    else if (job->state != state)
        set_state(job, state);
    ReleaseSRWLockExclusive(&job->lock);
    return hr;
}

static HRESULT stage_file(BITS_FILE *file, HANDLE *output)
{
    WCHAR location[MAX_PATH], *leaf = nullptr;
    DWORD size = GetFullPathNameW(file->local, ARRAYSIZE(location), location, &leaf);
    if (!size || size >= ARRAYSIZE(location) || !leaf)
        return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    *leaf = 0;
    if (!GetTempFileNameW(location, L"BIT", 0, file->temp)) {
        file->temp[0] = 0;
        return last_error();
    }
    *output = CreateFileW(file->temp, GENERIC_WRITE, FILE_SHARE_READ, nullptr, TRUNCATE_EXISTING,
                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    return *output == INVALID_HANDLE_VALUE ? last_error() : S_OK;
}

static BOOL parse_unsigned(const WCHAR **text, ULONGLONG *value)
{
    const WCHAR *cursor = *text;
    ULONGLONG number = 0;
    if (*cursor < '0' || *cursor > '9')
        return FALSE;
    while (*cursor >= '0' && *cursor <= '9') {
        UINT digit = *cursor++ - '0';
        if (number > 1844674407370955161ULL ||
            (number == 1844674407370955161ULL && digit > 5))
            return FALSE;
        number = number * 10 + digit;
    }
    *text = cursor;
    *value = number;
    return TRUE;
}

static HRESULT response_length(HINTERNET request, const BG_FILE_RANGE *range, ULONGLONG *length,
                               ULONGLONG *remote_size, DWORD *context)
{
    *length = BG_SIZE_UNKNOWN;
    DWORD status, size = sizeof(status);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             nullptr, &status, &size, nullptr))
        return last_error();
    if (status != (range ? 206 : 200)) {
        *context = BG_ERROR_CONTEXT_REMOTE_FILE;
        if (range && status == 200)
            return BG_E_INSUFFICIENT_RANGE_SUPPORT;
        if (range && status == 416)
            return BG_E_INVALID_RANGE;
        return (HRESULT)(0x80190000u | (status & 0xffff));
    }
    size = sizeof(*length);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER64,
                        nullptr, length, &size, nullptr);
    if (!range)
        return S_OK;
    WCHAR content_range[120];
    size = sizeof(content_range);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_RANGE, nullptr, content_range, &size, nullptr) ||
        wcsncmp(content_range, L"bytes ", 6))
        return BG_E_INVALID_SERVER_RESPONSE;
    const WCHAR *text = content_range + 6;
    ULONGLONG start, end, total;
    if (!parse_unsigned(&text, &start) || *text++ != '-' || !parse_unsigned(&text, &end) || *text++ != '/' ||
        !parse_unsigned(&text, &total) || *text || start != range->InitialOffset || end < start || end >= total ||
        (*remote_size != BG_SIZE_UNKNOWN && *remote_size != total))
        return BG_E_INVALID_SERVER_RESPONSE;
    ULONGLONG expected = end - start + 1;
    if (range->Length != BG_LENGTH_TO_EOF ? expected != range->Length : end != total - 1)
        return BG_E_INVALID_SERVER_RESPONSE;
    if (*length != BG_SIZE_UNKNOWN && *length != expected)
        return BG_E_INVALID_SERVER_RESPONSE;
    *remote_size = total;
    *length = expected;
    return S_OK;
}

static HRESULT stream_response(BITS_JOB *job, BITS_FILE *file, HINTERNET request, HANDLE output, BYTE *buffer,
                               ULONGLONG length, DWORD *context)
{
    AcquireSRWLockExclusive(&file->lock);
    if (!file->range_count)
        file->progress.BytesTotal = length;
    ULONGLONG previous = file->progress.BytesTransferred;
    ReleaseSRWLockExclusive(&file->lock);
    ULONGLONG transferred = 0;
    for (;;) {
        HRESULT hr = advance_transfer(job, BG_JOB_STATE_TRANSFERRING);
        if (FAILED(hr))
            return hr;
        DWORD read;
        if (!WinHttpReadData(request, buffer, 65536, &read))
            return last_error();
        if (!read)
            break;
        if (length != BG_SIZE_UNKNOWN && read > length - transferred)
            return BG_E_INVALID_SERVER_RESPONSE;
        DWORD written;
        if (!WriteFile(output, buffer, read, &written, nullptr)) {
            *context = BG_ERROR_CONTEXT_LOCAL_FILE;
            return last_error();
        }
        if (written != read) {
            *context = BG_ERROR_CONTEXT_LOCAL_FILE;
            return HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
        }
        transferred += read;
        AcquireSRWLockExclusive(&file->lock);
        file->progress.BytesTransferred = previous + transferred;
        ReleaseSRWLockExclusive(&file->lock);
    }
    return length == BG_SIZE_UNKNOWN || length == transferred ? S_OK : HRESULT_FROM_WIN32(ERROR_HANDLE_EOF);
}

static HRESULT transfer_file(BITS_JOB *job, BITS_FILE *file, HINTERNET session, DWORD *context)
{
    HRESULT hr = advance_transfer(job, BG_JOB_STATE_CONNECTING);
    if (FAILED(hr))
        return hr;
    URL_COMPONENTS parts = {.dwStructSize = sizeof(parts), .dwHostNameLength = (DWORD)-1,
                            .dwUrlPathLength = (DWORD)-1, .dwExtraInfoLength = (DWORD)-1};
    if (!WinHttpCrackUrl(file->remote, 0, 0, &parts))
        return last_error();
    DWORD path_length = parts.dwUrlPathLength + parts.dwExtraInfoLength;
    WCHAR *host = duplicate(parts.lpszHostName, parts.dwHostNameLength);
    WCHAR *path = allocate((path_length + 2) * sizeof(WCHAR));
    if (!host || !path) {
        release(host);
        release(path);
        return E_OUTOFMEMORY;
    }
    WCHAR *cursor = path;
    if (!parts.dwUrlPathLength) {
        *cursor++ = '/';
    } else {
        memcpy(cursor, parts.lpszUrlPath, parts.dwUrlPathLength * sizeof(WCHAR));
        cursor += parts.dwUrlPathLength;
    }
    if (parts.dwExtraInfoLength)
        memcpy(cursor, parts.lpszExtraInfo, parts.dwExtraInfoLength * sizeof(WCHAR));
    HINTERNET connection = WinHttpConnect(session, host, parts.nPort, 0);
    HANDLE output = INVALID_HANDLE_VALUE;
    hr = connection ? stage_file(file, &output) : last_error();
    if (connection && FAILED(hr))
        *context = BG_ERROR_CONTEXT_LOCAL_FILE;
    BYTE *buffer = SUCCEEDED(hr) ? allocate(65536) : nullptr;
    if (SUCCEEDED(hr) && !buffer)
        hr = E_OUTOFMEMORY;
    ULONGLONG remote_size = BG_SIZE_UNKNOWN;
    for (DWORD i = 0; SUCCEEDED(hr) && i < max(1U, file->range_count); i++) {
        const BG_FILE_RANGE *range = file->range_count ? file->ranges + i : nullptr;
        WCHAR header[80];
        LPCWSTR headers = nullptr;
        if (range) {
            if (range->Length == BG_LENGTH_TO_EOF)
                _snwprintf(header, ARRAYSIZE(header), L"Range: bytes=%llu-\r\n", range->InitialOffset);
            else
                _snwprintf(header, ARRAYSIZE(header), L"Range: bytes=%llu-%llu\r\n", range->InitialOffset,
                           range->InitialOffset + range->Length - 1);
            headers = header;
        }
        HINTERNET request = WinHttpOpenRequest(connection, L"GET", path, nullptr, nullptr, nullptr,
                                parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
        if (!request || !WinHttpSendRequest(request, headers, headers ? (DWORD)-1 : 0, nullptr, 0, 0, 0) ||
            !WinHttpReceiveResponse(request, nullptr)) {
            hr = last_error();
        } else {
            ULONGLONG length;
            hr = response_length(request, range, &length, &remote_size, context);
            if (SUCCEEDED(hr))
                hr = stream_response(job, file, request, output, buffer, length, context);
        }
        if (request)
            WinHttpCloseHandle(request);
    }
    release(buffer);
    if (output != INVALID_HANDLE_VALUE)
        CloseHandle(output);
    if (connection)
        WinHttpCloseHandle(connection);
    release(host);
    release(path);
    if (SUCCEEDED(hr)) {
        AcquireSRWLockExclusive(&file->lock);
        file->progress.BytesTotal = file->progress.BytesTransferred;
        file->progress.Completed = TRUE;
        ReleaseSRWLockExclusive(&file->lock);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE job_get_error(IBackgroundCopyJob *iface, IBackgroundCopyError **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    BITS_JOB *job = (BITS_JOB *)iface;
    AcquireSRWLockShared(&job->lock);
    if (job->state != BG_JOB_STATE_ERROR && job->state != BG_JOB_STATE_TRANSIENT_ERROR) {
        ReleaseSRWLockShared(&job->lock);
        return BG_E_ERROR_INFORMATION_UNAVAILABLE;
    }
    BITS_ERROR *error = allocate(sizeof(*error));
    if (error) {
        error->iface.lpVtbl = &error_vtbl;
        error->refs = 1;
        error->hr = job->error;
        error->context = job->error_context;
        error->file = job->failed_file;
        if (error->file)
            file_addref(&error->file->iface);
        *out = &error->iface;
    }
    ReleaseSRWLockShared(&job->lock);
    return error ? S_OK : E_OUTOFMEMORY;
}

static void notify_job(BITS_JOB *job)
{
    AcquireSRWLockShared(&job->lock);
    ULONG mask = job->state == BG_JOB_STATE_TRANSFERRED ? BG_NOTIFY_JOB_TRANSFERRED :
                 job->state == BG_JOB_STATE_ERROR ? BG_NOTIFY_JOB_ERROR : 0;
    IBackgroundCopyCallback *callback = job->callback;
    if (!(job->notify & mask) || (job->notify & BG_NOTIFY_DISABLE))
        callback = nullptr;
    if (callback)
        callback->lpVtbl->AddRef(callback);
    ReleaseSRWLockShared(&job->lock);
    if (!callback)
        return;
    if (mask == BG_NOTIFY_JOB_TRANSFERRED) {
        callback->lpVtbl->JobTransferred(callback, &job->iface);
    } else {
        IBackgroundCopyError *error;
        if (SUCCEEDED(job_get_error(&job->iface, &error))) {
            callback->lpVtbl->JobError(callback, &job->iface, error);
            error->lpVtbl->Release(error);
        }
    }
    callback->lpVtbl->Release(callback);
}

static DWORD WINAPI download_worker(void *argument)
{
    BITS_JOB *job = argument;
    HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    AcquireSRWLockShared(&job->lock);
    DWORD access = WINHTTP_ACCESS_TYPE_DEFAULT_PROXY;
    if (job->proxy_usage == BG_JOB_PROXY_USAGE_NO_PROXY)
        access = WINHTTP_ACCESS_TYPE_NO_PROXY;
    else if (job->proxy_usage == BG_JOB_PROXY_USAGE_OVERRIDE)
        access = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
    else if (job->proxy_usage == BG_JOB_PROXY_USAGE_AUTODETECT)
        access = WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
    HINTERNET session = WinHttpOpen(L"Microsoft BITS", access, job->proxy, job->bypass, 0);
    HRESULT hr = session ? S_OK : last_error();
    ReleaseSRWLockShared(&job->lock);
    DWORD context = BG_ERROR_CONTEXT_GENERAL_TRANSPORT;
    BITS_FILE *failed = nullptr;
    if (session) {
        for (BITS_FILE *file = job->files; file; file = file->next) {
            hr = transfer_file(job, file, session, &context);
            if (FAILED(hr)) {
                failed = file;
                discard_temp(file);
                break;
            }
        }
        WinHttpCloseHandle(session);
    }
    AcquireSRWLockExclusive(&job->lock);
    if (job->state == BG_JOB_STATE_CANCELLED || job->state == BG_JOB_STATE_SUSPENDED) {
        for (BITS_FILE *file = job->files; file; file = file->next)
            discard_temp(file);
    } else if (FAILED(hr)) {
        DbgPrint("qmgr: transfer failed, HRESULT %08x (context %u)\n", (DWORD)hr, context);
        job->error = hr;
        job->error_context = context;
        job->failed_file = failed;
        job->errors++;
        set_state(job, BG_JOB_STATE_ERROR);
    } else {
        set_state(job, BG_JOB_STATE_TRANSFERRED);
    }
    job->worker = FALSE;
    ReleaseSRWLockExclusive(&job->lock);
    if (SUCCEEDED(apartment)) {
        notify_job(job);
        CoUninitialize();
    }
    job_release(&job->iface);
    return 0;
}

static HRESULT STDMETHODCALLTYPE job_suspend(IBackgroundCopyJob *iface)
{
    BITS_JOB *job = (BITS_JOB *)iface;
    AcquireSRWLockExclusive(&job->lock);
    HRESULT hr = job->state >= BG_JOB_STATE_TRANSFERRED ? BG_E_INVALID_STATE : S_OK;
    if (SUCCEEDED(hr))
        set_state(job, BG_JOB_STATE_SUSPENDED);
    ReleaseSRWLockExclusive(&job->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE job_resume(IBackgroundCopyJob *iface)
{
    BITS_JOB *job = (BITS_JOB *)iface;
    AcquireSRWLockExclusive(&job->lock);
    if (job->worker || job->state >= BG_JOB_STATE_TRANSFERRED || !job->files) {
        HRESULT hr = !job->files ? BG_E_EMPTY : BG_E_INVALID_STATE;
        ReleaseSRWLockExclusive(&job->lock);
        return hr;
    }
    for (BITS_FILE *file = job->files; file; file = file->next) {
        discard_temp(file);
        AcquireSRWLockExclusive(&file->lock);
        file->progress = (BG_FILE_PROGRESS){BG_SIZE_UNKNOWN, 0, FALSE};
        ReleaseSRWLockExclusive(&file->lock);
    }
    BG_JOB_STATE old = job->state;
    job->worker = TRUE;
    job->deadline = job->maximum_time ? GetTickCount64() + (ULONGLONG)job->maximum_time * 1000 : 0;
    set_state(job, BG_JOB_STATE_QUEUED);
    job_addref(iface);
    HANDLE thread = CreateThread(nullptr, 0, download_worker, job, 0, nullptr);
    HRESULT hr = thread ? S_OK : last_error();
    if (thread) {
        CloseHandle(thread);
    } else {
        job->worker = FALSE;
        set_state(job, old);
        job_release(iface);
    }
    ReleaseSRWLockExclusive(&job->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE job_cancel(IBackgroundCopyJob *iface)
{
    BITS_JOB *job = (BITS_JOB *)iface;
    AcquireSRWLockExclusive(&job->lock);
    HRESULT hr = job->state >= BG_JOB_STATE_ACKNOWLEDGED ? BG_E_INVALID_STATE : S_OK;
    if (SUCCEEDED(hr)) {
        set_state(job, BG_JOB_STATE_CANCELLED);
        if (!job->worker)
            for (BITS_FILE *file = job->files; file; file = file->next)
                discard_temp(file);
    }
    ReleaseSRWLockExclusive(&job->lock);
    if (SUCCEEDED(hr))
        remove_job(job);
    return hr;
}

static HRESULT STDMETHODCALLTYPE job_complete(IBackgroundCopyJob *iface)
{
    BITS_JOB *job = (BITS_JOB *)iface;
    AcquireSRWLockExclusive(&job->lock);
    if (job->worker || job->state != BG_JOB_STATE_TRANSFERRED) {
        ReleaseSRWLockExclusive(&job->lock);
        return BG_E_INVALID_STATE;
    }
    HRESULT hr = S_OK;
    ULONG moved = 0;
    for (BITS_FILE *file = job->files; file; file = file->next) {
        if (!file->temp[0])
            continue;
        if (!MoveFileExW(file->temp, file->local, MOVEFILE_REPLACE_EXISTING)) {
            hr = last_error();
            break;
        }
        file->temp[0] = 0;
        moved++;
    }
    if (SUCCEEDED(hr)) {
        set_state(job, BG_JOB_STATE_ACKNOWLEDGED);
    } else if (moved) {
        set_state(job, BG_JOB_STATE_ACKNOWLEDGED);
        for (BITS_FILE *file = job->files; file; file = file->next)
            discard_temp(file);
        hr = BG_S_PARTIAL_COMPLETE;
    }
    ReleaseSRWLockExclusive(&job->lock);
    if (SUCCEEDED(hr))
        remove_job(job);
    return hr;
}

static HRESULT STDMETHODCALLTYPE job_id(IBackgroundCopyJob *iface, GUID *out)
{
    if (!out)
        return E_POINTER;
    *out = ((BITS_JOB *)iface)->id;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE job_type(IBackgroundCopyJob *iface, BG_JOB_TYPE *out)
{
    if (!out)
        return E_POINTER;
    *out = BG_JOB_TYPE_DOWNLOAD;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE job_progress(IBackgroundCopyJob *iface, BG_JOB_PROGRESS *out)
{
    if (!out)
        return E_POINTER;
    BITS_JOB *job = (BITS_JOB *)iface;
    BG_JOB_PROGRESS progress = {};
    BOOL unknown = FALSE;
    AcquireSRWLockShared(&job->lock);
    progress.FilesTotal = job->file_count;
    for (BITS_FILE *file = job->files; file; file = file->next) {
        BG_FILE_PROGRESS one;
        file_progress(&file->iface, &one);
        if (one.BytesTotal == BG_SIZE_UNKNOWN)
            unknown = TRUE;
        else
            progress.BytesTotal += one.BytesTotal;
        progress.BytesTransferred += one.BytesTransferred;
        progress.FilesTransferred += one.Completed;
    }
    ReleaseSRWLockShared(&job->lock);
    if (unknown)
        progress.BytesTotal = BG_SIZE_UNKNOWN;
    *out = progress;
    return S_OK;
}

#define JOB_GETTER(name, type, field) \
static HRESULT STDMETHODCALLTYPE name(IBackgroundCopyJob *iface, type *out) \
{ \
    if (!out) \
        return E_POINTER; \
    BITS_JOB *job = (BITS_JOB *)iface; \
    AcquireSRWLockShared(&job->lock); \
    *out = job->field; \
    ReleaseSRWLockShared(&job->lock); \
    return S_OK; \
}

JOB_GETTER(job_state, BG_JOB_STATE, state)
JOB_GETTER(job_times, BG_JOB_TIMES, times)
JOB_GETTER(job_priority, BG_JOB_PRIORITY, priority)
JOB_GETTER(job_notify_flags, ULONG, notify)
JOB_GETTER(job_minimum_retry, ULONG, minimum_retry)
JOB_GETTER(job_timeout, ULONG, timeout)
JOB_GETTER(job_error_count, ULONG, errors)
JOB_GETTER(job_cache_flags, DWORD, cache_flags)
JOB_GETTER(job_maximum_time, ULONG, maximum_time)

#define JOB_SETTER(name, type, field) \
static HRESULT STDMETHODCALLTYPE name(IBackgroundCopyJob *iface, type value) \
{ \
    BITS_JOB *job = (BITS_JOB *)iface; \
    AcquireSRWLockExclusive(&job->lock); \
    job->field = value; \
    ReleaseSRWLockExclusive(&job->lock); \
    return S_OK; \
}

JOB_SETTER(job_set_priority_value, BG_JOB_PRIORITY, priority)
JOB_SETTER(job_set_notify_flags_value, ULONG, notify)
JOB_SETTER(job_set_minimum_retry, ULONG, minimum_retry)
JOB_SETTER(job_set_timeout, ULONG, timeout)
JOB_SETTER(job_set_maximum_time, ULONG, maximum_time)
JOB_SETTER(job_set_cache_flags_value, DWORD, cache_flags)

static HRESULT STDMETHODCALLTYPE job_set_priority(IBackgroundCopyJob *iface, BG_JOB_PRIORITY value)
{
    return (unsigned)value <= BG_JOB_PRIORITY_LOW ? job_set_priority_value(iface, value) : E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE job_set_notify_flags(IBackgroundCopyJob *iface, ULONG value)
{
    ULONG allowed = BG_NOTIFY_JOB_TRANSFERRED | BG_NOTIFY_JOB_ERROR | BG_NOTIFY_DISABLE | BG_NOTIFY_JOB_MODIFICATION;
    return value & ~allowed ? E_INVALIDARG : job_set_notify_flags_value(iface, value);
}

static HRESULT STDMETHODCALLTYPE job_owner(IBackgroundCopyJob *iface, LPWSTR *out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    return E_NOTIMPL;
}

static HRESULT set_job_string(BITS_JOB *job, WCHAR **slot, LPCWSTR value, SIZE_T maximum)
{
    if (!value)
        return E_INVALIDARG;
    SIZE_T length = wcslen(value);
    if (length > maximum)
        return E_INVALIDARG;
    WCHAR *copy = duplicate(value, length);
    if (!copy)
        return E_OUTOFMEMORY;
    AcquireSRWLockExclusive(&job->lock);
    WCHAR *old = *slot;
    *slot = copy;
    ReleaseSRWLockExclusive(&job->lock);
    release(old);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE job_set_name(IBackgroundCopyJob *iface, LPCWSTR value)
{
    BITS_JOB *job = (BITS_JOB *)iface;
    return value && *value ? set_job_string(job, &job->name, value, 256) : E_INVALIDARG;
}

static HRESULT STDMETHODCALLTYPE job_name(IBackgroundCopyJob *iface, LPWSTR *out)
{
    BITS_JOB *job = (BITS_JOB *)iface;
    AcquireSRWLockShared(&job->lock);
    HRESULT hr = export_string(job->name, out);
    ReleaseSRWLockShared(&job->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE job_set_description(IBackgroundCopyJob *iface, LPCWSTR value)
{
    BITS_JOB *job = (BITS_JOB *)iface;
    return set_job_string(job, &job->description, value, 1024);
}

static HRESULT STDMETHODCALLTYPE job_description(IBackgroundCopyJob *iface, LPWSTR *out)
{
    BITS_JOB *job = (BITS_JOB *)iface;
    AcquireSRWLockShared(&job->lock);
    HRESULT hr = export_string(job->description ? job->description : L"", out);
    ReleaseSRWLockShared(&job->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE job_set_callback(IBackgroundCopyJob *iface, IUnknown *input)
{
    IBackgroundCopyCallback *callback = nullptr;
    if (input) {
        HRESULT hr = input->lpVtbl->QueryInterface(input, &IID_IBackgroundCopyCallback, (void **)&callback);
        if (FAILED(hr))
            return hr;
    }
    BITS_JOB *job = (BITS_JOB *)iface;
    AcquireSRWLockExclusive(&job->lock);
    IBackgroundCopyCallback *old = job->callback;
    job->callback = callback;
    ReleaseSRWLockExclusive(&job->lock);
    if (old)
        old->lpVtbl->Release(old);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE job_callback(IBackgroundCopyJob *iface, IUnknown **out)
{
    if (!out)
        return E_POINTER;
    BITS_JOB *job = (BITS_JOB *)iface;
    AcquireSRWLockShared(&job->lock);
    IBackgroundCopyCallback *callback = job->callback;
    if (callback)
        callback->lpVtbl->AddRef(callback);
    ReleaseSRWLockShared(&job->lock);
    *out = nullptr;
    if (!callback)
        return S_OK;
    HRESULT hr = callback->lpVtbl->QueryInterface(callback, &IID_IUnknown, (void **)out);
    callback->lpVtbl->Release(callback);
    return hr;
}

static HRESULT STDMETHODCALLTYPE job_set_proxy(IBackgroundCopyJob *iface, BG_JOB_PROXY_USAGE value,
                                               LPCWSTR proxy, LPCWSTR bypass)
{
    if ((unsigned)value > BG_JOB_PROXY_USAGE_AUTODETECT ||
        (value == BG_JOB_PROXY_USAGE_OVERRIDE && (!proxy || !*proxy)))
        return E_INVALIDARG;
    WCHAR *new_proxy = proxy ? duplicate(proxy, wcslen(proxy)) : nullptr;
    WCHAR *new_bypass = bypass ? duplicate(bypass, wcslen(bypass)) : nullptr;
    if ((proxy && !new_proxy) || (bypass && !new_bypass)) {
        release(new_proxy);
        release(new_bypass);
        return E_OUTOFMEMORY;
    }
    BITS_JOB *job = (BITS_JOB *)iface;
    AcquireSRWLockExclusive(&job->lock);
    WCHAR *old_proxy = job->proxy, *old_bypass = job->bypass;
    job->proxy_usage = value;
    job->proxy = new_proxy;
    job->bypass = new_bypass;
    ReleaseSRWLockExclusive(&job->lock);
    release(old_proxy);
    release(old_bypass);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE job_proxy(IBackgroundCopyJob *iface, BG_JOB_PROXY_USAGE *usage,
                                          LPWSTR *proxy, LPWSTR *bypass)
{
    if (!usage || !proxy || !bypass)
        return E_POINTER;
    *bypass = nullptr;
    BITS_JOB *job = (BITS_JOB *)iface;
    AcquireSRWLockShared(&job->lock);
    HRESULT hr = export_string(job->proxy, proxy);
    if (SUCCEEDED(hr))
        hr = export_string(job->bypass, bypass);
    if (SUCCEEDED(hr))
        *usage = job->proxy_usage;
    else {
        CoTaskMemFree(*proxy);
        *proxy = nullptr;
    }
    ReleaseSRWLockShared(&job->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE job_take_ownership(IBackgroundCopyJob *iface)
{
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE job_set_notify_command(IBackgroundCopyJob *iface, LPCWSTR command, LPCWSTR arguments)
{
    return command || arguments ? E_NOTIMPL : S_OK;
}

static HRESULT STDMETHODCALLTYPE job_notify_command(IBackgroundCopyJob *iface, LPWSTR *command, LPWSTR *arguments)
{
    if (!command || !arguments)
        return E_POINTER;
    *command = nullptr;
    *arguments = nullptr;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE job_reply_progress(IBackgroundCopyJob *iface, void *out) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE job_reply_data(IBackgroundCopyJob *iface, BYTE **out, ULONGLONG *length)
{
    if (out)
        *out = nullptr;
    if (length)
        *length = 0;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE job_set_reply_name(IBackgroundCopyJob *iface, LPCWSTR input) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE job_reply_name(IBackgroundCopyJob *iface, LPWSTR *out)
{
    if (out)
        *out = nullptr;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE job_set_credentials(IBackgroundCopyJob *iface, const void *input) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE job_remove_credentials(IBackgroundCopyJob *iface, DWORD target, DWORD scheme)
{
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE job_replace_prefix(IBackgroundCopyJob *iface, LPCWSTR old, LPCWSTR new_prefix)
{
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE job_set_acl_flags(IBackgroundCopyJob *iface, DWORD flags)
{
    return flags ? E_NOTIMPL : S_OK;
}
static HRESULT STDMETHODCALLTYPE job_acl_flags(IBackgroundCopyJob *iface, DWORD *out)
{
    if (!out)
        return E_POINTER;
    *out = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE job_set_cache_flags(IBackgroundCopyJob *iface, DWORD flags)
{
    return flags & ~4U ? E_NOTIMPL : job_set_cache_flags_value(iface, flags);
}

static HRESULT STDMETHODCALLTYPE job_owner_integrity(IBackgroundCopyJob *iface, ULONG *out) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE job_owner_elevation(IBackgroundCopyJob *iface, BOOL *out) { return E_NOTIMPL; }

static const IBackgroundCopyJob4Vtbl job_vtbl = {
    .inherited = {
        .base = {
            job_query, job_addref, job_release, job_add_files, job_add_file, job_enum,
            job_suspend, job_resume, job_cancel, job_complete, job_id, job_type, job_progress, job_times,
            job_state, job_get_error, job_owner, job_set_name, job_name, job_set_description, job_description,
            job_set_priority, job_priority, job_set_notify_flags, job_notify_flags, job_set_callback, job_callback,
            job_set_minimum_retry, job_minimum_retry, job_set_timeout, job_timeout, job_error_count,
            job_set_proxy, job_proxy, job_take_ownership,
        },
        job_set_notify_command, job_notify_command, job_reply_progress, job_reply_data, job_set_reply_name,
        job_reply_name, job_set_credentials, job_remove_credentials, job_replace_prefix, job_add_ranges,
        job_set_acl_flags, job_acl_flags,
    },
    job_set_cache_flags, job_cache_flags, job_owner_integrity, job_owner_elevation,
    job_set_maximum_time, job_maximum_time,
};

static HRESULT STDMETHODCALLTYPE manager_query(IBackgroundCopyManager *iface, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualGUID(iid, &IID_IUnknown) && !IsEqualGUID(iid, &IID_IBackgroundCopyManager))
        return E_NOINTERFACE;
    *out = iface;
    iface->lpVtbl->AddRef(iface);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE manager_addref(IBackgroundCopyManager *iface) { return 2; }
static ULONG STDMETHODCALLTYPE manager_release(IBackgroundCopyManager *iface) { return 1; }

static HRESULT STDMETHODCALLTYPE manager_create_job(IBackgroundCopyManager *iface, LPCWSTR name, BG_JOB_TYPE type,
                                                    GUID *id, IBackgroundCopyJob **out)
{
    if (!out || !id)
        return E_POINTER;
    *out = nullptr;
    if (!name || !*name || wcslen(name) > 256)
        return E_INVALIDARG;
    if (type != BG_JOB_TYPE_DOWNLOAD)
        return E_NOTIMPL;
    BITS_JOB *job = allocate(sizeof(*job));
    if (!job)
        return E_OUTOFMEMORY;
    job->iface.lpVtbl = &job_vtbl.inherited.base;
    job->refs = 1;
    job->state = BG_JOB_STATE_SUSPENDED;
    job->priority = BG_JOB_PRIORITY_NORMAL;
    job->minimum_retry = 600;
    job->timeout = 1209600;
    job->notify = BG_NOTIFY_JOB_TRANSFERRED | BG_NOTIFY_JOB_ERROR;
    GetSystemTimeAsFileTime(&job->times.CreationTime);
    job->times.ModificationTime = job->times.CreationTime;
    job->name = duplicate(name, wcslen(name));
    HRESULT hr = job->name ? CoCreateGuid(&job->id) : E_OUTOFMEMORY;
    if (SUCCEEDED(hr)) {
        AcquireSRWLockExclusive(&g_queue_lock);
        if (g_job_count < JOB_LIMIT) {
            job_addref(&job->iface);
            job->next = g_queue;
            g_queue = job;
            g_job_count++;
        } else {
            hr = HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_QUOTA);
        }
        ReleaseSRWLockExclusive(&g_queue_lock);
    }
    if (FAILED(hr)) {
        job_release(&job->iface);
        return hr;
    }
    *id = job->id;
    *out = &job->iface;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE manager_get_job(IBackgroundCopyManager *iface, REFGUID id, IBackgroundCopyJob **out)
{
    if (!id || !out)
        return E_POINTER;
    *out = nullptr;
    AcquireSRWLockShared(&g_queue_lock);
    for (BITS_JOB *job = g_queue; job; job = job->next) {
        if (IsEqualGUID(id, &job->id)) {
            *out = &job->iface;
            job_addref(*out);
            break;
        }
    }
    ReleaseSRWLockShared(&g_queue_lock);
    return *out ? S_OK : BG_E_NOT_FOUND;
}

static HRESULT STDMETHODCALLTYPE manager_enum(IBackgroundCopyManager *iface, DWORD flags, IEnumBackgroundCopyJobs **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (flags)
        return E_NOTIMPL;
    AcquireSRWLockShared(&g_queue_lock);
    BITS_ENUM *enumerator = new_enum(&IID_IEnumBackgroundCopyJobs, g_job_count);
    if (enumerator) {
        ULONG i = 0;
        for (BITS_JOB *job = g_queue; job; job = job->next) {
            job_addref(&job->iface);
            enumerator->items[i++] = (IUnknown *)&job->iface;
        }
    }
    ReleaseSRWLockShared(&g_queue_lock);
    *out = (IEnumBackgroundCopyJobs *)enumerator;
    return enumerator ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE manager_error(IBackgroundCopyManager *iface, HRESULT code, DWORD language, LPWSTR *out)
{
    return describe_error(code, language, out);
}

static const IBackgroundCopyManagerVtbl manager_vtbl = {
    manager_query, manager_addref, manager_release, manager_create_job, manager_get_job, manager_enum, manager_error
};
static IBackgroundCopyManager manager = {&manager_vtbl};

static HRESULT STDMETHODCALLTYPE factory_query(IClassFactory *iface, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!IsEqualGUID(iid, &IID_IUnknown) && !IsEqualGUID(iid, &IID_IClassFactory))
        return E_NOINTERFACE;
    *out = iface;
    iface->lpVtbl->AddRef(iface);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE factory_addref(IClassFactory *iface) { return 2; }
static ULONG STDMETHODCALLTYPE factory_release(IClassFactory *iface) { return 1; }

static HRESULT STDMETHODCALLTYPE factory_create(IClassFactory *iface, IUnknown *outer, REFIID iid, void **out)
{
    if (outer) {
        if (out)
            *out = nullptr;
        return CLASS_E_NOAGGREGATION;
    }
    return manager_query(&manager, iid, out);
}

static HRESULT STDMETHODCALLTYPE factory_lock(IClassFactory *iface, BOOL lock) { return S_OK; }
static const IClassFactoryVtbl factory_vtbl = {
    factory_query, factory_addref, factory_release, factory_create, factory_lock
};
static IClassFactory factory = {&factory_vtbl};

DECLSPEC_EXPORT HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    return IsEqualGUID(clsid, &CLSID_BackgroundCopyManager) ? factory_query(&factory, iid, out) :
                                                            CLASS_E_CLASSNOTAVAILABLE;
}

DECLSPEC_EXPORT HRESULT WINAPI DllCanUnloadNow(void)
{
    /* The module owns queued jobs and can still have active worker threads. */
    return S_FALSE;
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(module);
    return TRUE;
}
