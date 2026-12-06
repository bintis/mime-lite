/*
 * Contract test for 9A a90a44b4:
 * - IAsyncOperationWithProgress<UInt64, UInt64> (HttpStringContent::BufferAllAsync):
 *   8-byte result write with surrounding 64-bit canary guards, repeat GetResults,
 *   nullptr -> E_POINTER, Close -> E_ILLEGAL_METHOD_CALL + zeroed 8-byte out.
 * - IAsyncOperationWithProgress<HSTRING, UInt64> (HttpStringContent::ReadAsStringAsync):
 *   repeat GetResults returning independent duplicated HSTRING handles, deleting one
 *   or releasing the operation preserves the other, Close -> E_ILLEGAL_METHOD_CALL,
 *   nullptr -> E_POINTER.
 * - WRT_SLOTS_INSPECTABLE array vtable ABI (GetIids, GetRuntimeClassName, GetTrustLevel)
 *   on both x64 and x86.
 */
#include <mime/win32/roapi.h>
#include <mime/win32/wgc.h>
#include <mime/win32/winbase.h>

static unsigned failures;
static void check(BOOL ok, const char *s)
{
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(h, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(h, s, lstrlenA(s), nullptr, nullptr);
    WriteFile(h, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

#define SLOT(p, i) ((*(void ***)(p))[i])

static HSTRING hstr(const WCHAR *s)
{
    HSTRING h = nullptr;
    WindowsCreateString(s, (UINT32)lstrlenW(s), &h);
    return h;
}

static const GUID IID_IHttpStringContentFactory = {
    0x46649D5B, 0x2E93, 0x48EB, {0x8E, 0x61, 0x19, 0x67, 0x78, 0x78, 0xE5, 0x7F}};
static const GUID IID_IHttpContent = {
    0x6B14A441, 0xFBA7, 0x4BD2, {0xAF, 0x0A, 0x83, 0x9D, 0xE7, 0xC2, 0x95, 0xDA}};
static const GUID IID_IAsyncOperationWithProgress_U64_U64 = {
    0xB56084D0, 0x5659, 0x506D, {0x95, 0x96, 0xB9, 0x7D, 0xA8, 0x62, 0xA8, 0x73}};
static const GUID IID_IAsyncOperationWithProgress_Str_U64 = {
    0x5A2C6F8C, 0x7B59, 0x5B35, {0xAF, 0x75, 0x8F, 0xAF, 0x70, 0x47, 0x0A, 0xF5}};

static const GUID IID_IAsyncInfo = {
    0x00000036, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
enum { AS_STARTED = 0, AS_COMPLETED = 1, AS_CANCELED = 2, AS_ERROR = 3 };

static BOOL wait_async(IInspectable *op, INT32 *out_st)
{
    IInspectable *info = nullptr;
    if (FAILED(op->lpVtbl->QueryInterface(op, &IID_IAsyncInfo, (void **)&info)) || !info)
        return FALSE;
    typedef HRESULT(STDMETHODCALLTYPE * GET_ST)(void *, INT32 *);
    INT32 st = AS_STARTED;
    for (int i = 0; i < 200; i++) {
        ((GET_ST)SLOT(info, 7))(info, &st);
        if (st != AS_STARTED)
            break;
        Sleep(10);
    }
    info->lpVtbl->Release(info);
    if (out_st)
        *out_st = st;
    return st != AS_STARTED;
}

static HRESULT close_async(IInspectable *op)
{
    IInspectable *info = nullptr;
    HRESULT hr = op->lpVtbl->QueryInterface(op, &IID_IAsyncInfo, (void **)&info);
    if (FAILED(hr) || !info)
        return hr;
    typedef HRESULT(STDMETHODCALLTYPE * CLOSE_FN)(void *);
    hr = ((CLOSE_FN)SLOT(info, 10))(info);
    info->lpVtbl->Release(info);
    return hr;
}

void mainCRTStartup(void)
{
    check(SUCCEEDED(RoInitialize(RO_INIT_MULTITHREADED)), "RoInitialize MTA");

    HSTRING cls = hstr(L"Windows.Web.Http.HttpStringContent");
    IInspectable *factory = nullptr;
    check(RoGetActivationFactory(cls, &IID_IHttpStringContentFactory, (void **)&factory) == S_OK && factory,
          "get HttpStringContent factory");
    WindowsDeleteString(cls);

    const WCHAR *payload = L"MimeBatch9A-AsyncUInt64-And-HSTRING-Payload-1234567890";
    UINT64 expected_bytes = (UINT64)lstrlenW(payload); /* ASCII UTF-8 == char count */
    HSTRING body = hstr(payload);
    IInspectable *content = nullptr;
    if (factory) {
        typedef HRESULT(STDMETHODCALLTYPE * CREATE_STR)(void *, HSTRING, IInspectable **);
        check(((CREATE_STR)SLOT(factory, 6))(factory, body, &content) == S_OK && content,
              "create HttpStringContent");
        factory->lpVtbl->Release(factory);
    }
    WindowsDeleteString(body);

    /* Verify WRT_SLOTS_INSPECTABLE array vtable ABI on content */
    if (content) {
        ULONG iid_count = 0;
        IID *iids = nullptr;
        HSTRING rcn = nullptr;
        TrustLevel tl = (TrustLevel)99;
        check(content->lpVtbl->GetIids(content, &iid_count, &iids) == S_OK && iid_count >= 3 && iids,
              "WrtSlotGetIids succeeds on HttpStringContent");
        if (iids)
            CoTaskMemFree(iids);
        check(content->lpVtbl->GetRuntimeClassName(content, &rcn) == S_OK && rcn &&
                  !lstrcmpW(WindowsGetStringRawBuffer(rcn, nullptr), L"Windows.Web.Http.HttpStringContent"),
              "WrtSlotGetRuntimeClassName returns HttpStringContent");
        WindowsDeleteString(rcn);
        check(content->lpVtbl->GetTrustLevel(content, &tl) == S_OK && tl == BaseTrust,
              "WrtSlotGetTrustLevel returns BaseTrust");
    }

    /* 1. Async UInt64: IHttpContent::BufferAllAsync (slot 7) */
    IInspectable *u64_op = nullptr;
    if (content) {
        typedef HRESULT(STDMETHODCALLTYPE * BUFFER_ALL)(void *, IInspectable **);
        check(((BUFFER_ALL)SLOT(content, 7))(content, &u64_op) == S_OK && u64_op, "BufferAllAsync returns op");
    }
    if (u64_op) {
        INT32 st = AS_STARTED;
        check(wait_async(u64_op, &st) && st == AS_COMPLETED, "BufferAllAsync reaches Completed");

        /* Check GetRuntimeClassName via WrtSlot */
        HSTRING op_name = nullptr;
        check(u64_op->lpVtbl->GetRuntimeClassName(u64_op, &op_name) == S_OK && op_name &&
                  wcsstr(WindowsGetStringRawBuffer(op_name, nullptr), L"UInt64") != nullptr,
              "BufferAllAsync runtime class name mentions UInt64");
        WindowsDeleteString(op_name);

        typedef HRESULT(STDMETHODCALLTYPE * GET_U64)(void *, UINT64 *);
        GET_U64 get_res = (GET_U64)SLOT(u64_op, 10);

        /* nullptr rejected */
        check(get_res(u64_op, nullptr) == E_POINTER, "UInt64 GetResults(nullptr) -> E_POINTER");

        /* 8-byte output with surrounding 64-bit canary guards */
        struct {
            UINT64 before;
            UINT64 value;
            UINT64 after;
        } guard = {0xDEADBEEFCAFEBABEULL, 0xAAAAAAAAAAAAAAAAULL, 0x1122334455667788ULL};
        check(get_res(u64_op, &guard.value) == S_OK, "UInt64 GetResults #1 succeeds");
        check(guard.value == expected_bytes, "UInt64 GetResults #1 exact byte count");
        check(guard.before == 0xDEADBEEFCAFEBABEULL && guard.after == 0x1122334455667788ULL,
              "UInt64 GetResults writes exact 8 bytes without overflowing guards");

        /* Repeat GetResults */
        UINT64 second = 0xFFFFFFFFFFFFFFFFULL;
        check(get_res(u64_op, &second) == S_OK && second == expected_bytes,
              "UInt64 repeat GetResults returns identical 64-bit value");

        /* Close -> E_ILLEGAL_METHOD_CALL and zeroes all 8 bytes */
        check(close_async(u64_op) == S_OK, "BufferAllAsync Close succeeds");
        guard.value = 0xFEDCBA9876543210ULL;
        check(get_res(u64_op, &guard.value) == E_ILLEGAL_METHOD_CALL && guard.value == 0ULL &&
                  guard.before == 0xDEADBEEFCAFEBABEULL && guard.after == 0x1122334455667788ULL,
              "UInt64 GetResults after Close fails and zeroes all 8 bytes safely");
        u64_op->lpVtbl->Release(u64_op);
    }

    /* 2. Async HSTRING: IHttpContent::ReadAsStringAsync (slot 10) */
    IInspectable *str_op = nullptr;
    if (content) {
        typedef HRESULT(STDMETHODCALLTYPE * READ_STR)(void *, IInspectable **);
        check(((READ_STR)SLOT(content, 10))(content, &str_op) == S_OK && str_op, "ReadAsStringAsync returns op");
    }
    if (str_op) {
        INT32 st = AS_STARTED;
        check(wait_async(str_op, &st) && st == AS_COMPLETED, "ReadAsStringAsync reaches Completed");
        typedef HRESULT(STDMETHODCALLTYPE * GET_STR)(void *, HSTRING *);
        GET_STR get_res = (GET_STR)SLOT(str_op, 10);

        check(get_res(str_op, nullptr) == E_POINTER, "HSTRING GetResults(nullptr) -> E_POINTER");

        HSTRING s1 = nullptr, s2 = nullptr;
        check(get_res(str_op, &s1) == S_OK && s1 && !lstrcmpW(WindowsGetStringRawBuffer(s1, nullptr), payload),
              "HSTRING GetResults #1 matches payload");
        check(get_res(str_op, &s2) == S_OK && s2 && !lstrcmpW(WindowsGetStringRawBuffer(s2, nullptr), payload),
              "HSTRING repeat GetResults #2 matches payload");
        /* Deleting s1 does not affect s2 */
        WindowsDeleteString(s1);
        check(!lstrcmpW(WindowsGetStringRawBuffer(s2, nullptr), payload),
              "deleting HSTRING #1 preserves HSTRING #2");

        /* Close -> E_ILLEGAL_METHOD_CALL and sets out=nullptr */
        check(close_async(str_op) == S_OK, "ReadAsStringAsync Close succeeds");
        HSTRING s3 = (HSTRING)(ULONG_PTR)0x1234;
        check(get_res(str_op, &s3) == E_ILLEGAL_METHOD_CALL && s3 == nullptr,
              "HSTRING GetResults after Close fails and zeroes out pointer");

        /* Releasing op preserves s2 */
        str_op->lpVtbl->Release(str_op);
        check(!lstrcmpW(WindowsGetStringRawBuffer(s2, nullptr), payload),
              "releasing async op preserves previously duplicated HSTRING");
        WindowsDeleteString(s2);
    }

    if (content)
        content->lpVtbl->Release(content);

    RoUninitialize();
    check(!failures, "BATCH9A ASYNC64 CONTRACT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
