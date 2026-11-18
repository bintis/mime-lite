#include <mime/win32/winbase.h>
#include <mime/win32/objbase.h>
#include <mime/win32/wbemcli.h>
#include <mime/win32/dcomp.h>
#include <mime/win32/d3d11.h>
#include <mime/win32/d3d11video.h>
#include <mime/ntapi.h>

static unsigned failures;

#undef memset
void *memset(void *p, int c, SIZE_T n)
{
    volatile unsigned char *b = p;
    for (SIZE_T i = 0; i < n; i++)
        b[i] = (unsigned char)c;
    return p;
}

#undef memcpy
void *memcpy(void *dst, const void *src, SIZE_T n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;
    for (SIZE_T i = 0; i < n; i++)
        d[i] = s[i];
    return dst;
}

static void report(BOOL ok, const char *s)
{
    DWORD w, n = 0;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &w, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &w, nullptr);
    failures += !ok;
}

/* 1. Threadpool TimerEx & WaitEx */
typedef PVOID(WINAPI *FN_CreateThreadpoolTimer)(PVOID, PVOID, PVOID);
typedef BOOL(WINAPI *FN_SetThreadpoolTimerEx)(PVOID, const FILETIME *, DWORD, DWORD);
typedef void(WINAPI *FN_WaitForThreadpoolTimerCallbacks)(PVOID, BOOL);
typedef void(WINAPI *FN_CloseThreadpoolTimer)(PVOID);

typedef PVOID(WINAPI *FN_CreateThreadpoolWait)(PVOID, PVOID, PVOID);
typedef BOOL(WINAPI *FN_SetThreadpoolWaitEx)(PVOID, HANDLE, const FILETIME *, PVOID);
typedef void(WINAPI *FN_WaitForThreadpoolWaitCallbacks)(PVOID, BOOL);
typedef void(WINAPI *FN_CloseThreadpoolWait)(PVOID);

static void CALLBACK timer_cb(PVOID instance, PVOID context, PVOID timer)
{
    (void)instance;
    (void)timer;
    SetEvent((HANDLE)context);
}

static void CALLBACK wait_cb(PVOID instance, PVOID context, PVOID wait, DWORD result)
{
    (void)instance;
    (void)wait;
    (void)result;
    SetEvent((HANDLE)context);
}

static void test_threadpool_ex(void)
{
    HMODULE kb = GetModuleHandleW(L"kernelbase.dll");
    if (!kb)
        kb = GetModuleHandleW(L"kernel32.dll");
    FN_CreateThreadpoolTimer create_timer = (FN_CreateThreadpoolTimer)(void *)GetProcAddress(kb, "CreateThreadpoolTimer");
    FN_SetThreadpoolTimerEx set_timer_ex = (FN_SetThreadpoolTimerEx)(void *)GetProcAddress(kb, "SetThreadpoolTimerEx");
    FN_WaitForThreadpoolTimerCallbacks wait_timer =
        (FN_WaitForThreadpoolTimerCallbacks)(void *)GetProcAddress(kb, "WaitForThreadpoolTimerCallbacks");
    FN_CloseThreadpoolTimer close_timer = (FN_CloseThreadpoolTimer)(void *)GetProcAddress(kb, "CloseThreadpoolTimer");

    FN_CreateThreadpoolWait create_wait = (FN_CreateThreadpoolWait)(void *)GetProcAddress(kb, "CreateThreadpoolWait");
    FN_SetThreadpoolWaitEx set_wait_ex = (FN_SetThreadpoolWaitEx)(void *)GetProcAddress(kb, "SetThreadpoolWaitEx");
    FN_WaitForThreadpoolWaitCallbacks wait_wait =
        (FN_WaitForThreadpoolWaitCallbacks)(void *)GetProcAddress(kb, "WaitForThreadpoolWaitCallbacks");
    FN_CloseThreadpoolWait close_wait = (FN_CloseThreadpoolWait)(void *)GetProcAddress(kb, "CloseThreadpoolWait");

    report(create_timer && set_timer_ex && wait_timer && close_timer && create_wait && set_wait_ex && wait_wait &&
               close_wait,
           "Threadpool TimerEx/WaitEx exports present");
    if (!create_timer || !set_timer_ex || !create_wait || !set_wait_ex)
        return;

    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    PVOID t = create_timer((PVOID)timer_cb, ev, nullptr);
    report(t != nullptr, "CreateThreadpoolTimer");
    report(set_timer_ex(t, nullptr, 0, 0) == FALSE, "SetThreadpoolTimerEx returns FALSE when never armed");

    LONGLONG rel_5s = -50000000LL;
    FILETIME ft_5s = {(DWORD)rel_5s, (DWORD)((ULONGLONG)rel_5s >> 32)};
    report(set_timer_ex(t, &ft_5s, 0, 0) == FALSE, "SetThreadpoolTimerEx returns FALSE on initial arm");
    report(set_timer_ex(t, &ft_5s, 0, 0) == TRUE, "SetThreadpoolTimerEx returns TRUE when re-arming pending timer");
    report(set_timer_ex(t, nullptr, 0, 0) == TRUE, "SetThreadpoolTimerEx returns TRUE when canceling pending timer");
    report(set_timer_ex(t, nullptr, 0, 0) == FALSE, "SetThreadpoolTimerEx returns FALSE on second cancel");

    LONGLONG rel_10ms = -100000LL;
    FILETIME ft_10ms = {(DWORD)rel_10ms, (DWORD)((ULONGLONG)rel_10ms >> 32)};
    report(set_timer_ex(t, &ft_10ms, 0, 0) == FALSE, "SetThreadpoolTimerEx re-arm from disarmed returns FALSE");
    report(WaitForSingleObject(ev, 2000) == WAIT_OBJECT_0, "One-shot threadpool timer fired");
    wait_timer(t, FALSE);
    report(set_timer_ex(t, nullptr, 0, 0) == FALSE,
           "SetThreadpoolTimerEx returns FALSE after one-shot timer already expired");
    close_timer(t);

    HANDLE trig = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    PVOID w = create_wait((PVOID)wait_cb, done, nullptr);
    report(w != nullptr, "CreateThreadpoolWait");
    report(set_wait_ex(w, nullptr, nullptr, nullptr) == FALSE, "SetThreadpoolWaitEx returns FALSE when disarmed");
    report(set_wait_ex(w, trig, nullptr, nullptr) == FALSE, "SetThreadpoolWaitEx returns FALSE on initial arm");
    report(set_wait_ex(w, nullptr, nullptr, nullptr) == TRUE,
           "SetThreadpoolWaitEx returns TRUE when canceling pending wait");
    report(set_wait_ex(w, nullptr, nullptr, nullptr) == FALSE, "SetThreadpoolWaitEx returns FALSE on second cancel");
    report(set_wait_ex(w, trig, nullptr, nullptr) == FALSE, "SetThreadpoolWaitEx re-arm returns FALSE");
    SetEvent(trig);
    report(WaitForSingleObject(done, 2000) == WAIT_OBJECT_0, "Threadpool wait fired");
    wait_wait(w, FALSE);
    report(set_wait_ex(w, nullptr, nullptr, nullptr) == FALSE,
           "SetThreadpoolWaitEx returns FALSE after wait already satisfied");
    close_wait(w);

    CloseHandle(done);
    CloseHandle(trig);
    CloseHandle(ev);
}

/* 2. PROCESS_EXTENDED_BASIC_INFORMATION */
typedef struct {
    SIZE_T Size;
    PROCESS_BASIC_INFORMATION BasicInfo;
    ULONG Flags;
} TEST_PROCESS_EXTENDED_BASIC_INFO;

static void test_process_extended_basic_info(void)
{
    PROCESS_BASIC_INFORMATION basic = {};
    ULONG ret = 0;
    NTSTATUS st = NtQueryInformationProcess(GetCurrentProcess(), ProcessBasicInformation, &basic, sizeof(basic), &ret);
    report(st == 0 && ret == sizeof(basic) && basic.UniqueProcessId == GetCurrentProcessId() &&
               basic.PebBaseAddress != nullptr,
           "Plain ProcessBasicInformation layout");

    TEST_PROCESS_EXTENDED_BASIC_INFO ext;
    memset(&ext, 0xCC, sizeof(ext));
    ret = 0;
    st = NtQueryInformationProcess(GetCurrentProcess(), ProcessBasicInformation, &ext, sizeof(ext), &ret);
    BOOL expected_wow64 = (sizeof(void *) == 4);
    report(st == 0 && ret == sizeof(ext) && ext.Size == sizeof(ext) &&
               ext.BasicInfo.UniqueProcessId == GetCurrentProcessId() &&
               ext.BasicInfo.PebBaseAddress == basic.PebBaseAddress &&
               (((ext.Flags & 0x2u) != 0) == expected_wow64),
           "64B/32B PROCESS_EXTENDED_BASIC_INFORMATION aligned fields and IsWow64Process flag");

    UCHAR odd_buf[sizeof(ext) + 8];
    st = NtQueryInformationProcess(GetCurrentProcess(), ProcessBasicInformation, odd_buf, sizeof(basic) + 4, &ret);
    report(st == (NTSTATUS)0xC0000004, "Bogus intermediate length rejected with STATUS_INFO_LENGTH_MISMATCH");
    st = NtQueryInformationProcess(GetCurrentProcess(), ProcessBasicInformation, odd_buf, sizeof(ext) + 8, &ret);
    report(st == (NTSTATUS)0xC0000004, "Oversized length rejected with STATUS_INFO_LENGTH_MISMATCH");
}

/* 3. VEH self-removal and neighbor-removal under active dispatch */
#define TEST_EXC_CODE 0xE055AA11u
static PVOID g_veh1, g_veh2, g_veh3, g_vch1;
static volatile LONG g_veh1_hits, g_veh2_hits, g_veh3_hits, g_vch1_hits;

static LONG WINAPI veh1_self_and_next_remover(PEXCEPTION_POINTERS info)
{
    if (info->ExceptionRecord->ExceptionCode != TEST_EXC_CODE)
        return 0;
    InterlockedIncrement(&g_veh1_hits);
    if (g_veh1) {
        RemoveVectoredExceptionHandler(g_veh1);
        g_veh1 = nullptr;
    }
    if (g_veh2) {
        RemoveVectoredExceptionHandler(g_veh2);
        g_veh2 = nullptr;
    }
    return 0; /* EXCEPTION_CONTINUE_SEARCH */
}

static LONG WINAPI veh2_should_be_skipped(PEXCEPTION_POINTERS info)
{
    if (info->ExceptionRecord->ExceptionCode == TEST_EXC_CODE)
        InterlockedIncrement(&g_veh2_hits);
    return 0;
}

static LONG WINAPI veh3_catcher(PEXCEPTION_POINTERS info)
{
    if (info->ExceptionRecord->ExceptionCode != TEST_EXC_CODE)
        return 0;
    InterlockedIncrement(&g_veh3_hits);
    return -1; /* EXCEPTION_CONTINUE_EXECUTION */
}

static LONG WINAPI vch1_self_remover(PEXCEPTION_POINTERS info)
{
    if (info->ExceptionRecord->ExceptionCode == TEST_EXC_CODE) {
        InterlockedIncrement(&g_vch1_hits);
        if (g_vch1) {
            RemoveVectoredContinueHandler(g_vch1);
            g_vch1 = nullptr;
        }
    }
    return 0;
}

static void test_veh_self_removal(void)
{
    g_veh1_hits = g_veh2_hits = g_veh3_hits = g_vch1_hits = 0;
    for (int i = 0; i < 64; i++) {
        g_veh3 = AddVectoredExceptionHandler(0, veh3_catcher);
        g_veh2 = AddVectoredExceptionHandler(1, veh2_should_be_skipped);
        g_veh1 = AddVectoredExceptionHandler(1, veh1_self_and_next_remover);
        g_vch1 = AddVectoredContinueHandler(1, vch1_self_remover);
        RaiseException(TEST_EXC_CODE, 0, 0, nullptr);
        if (g_veh3) {
            RemoveVectoredExceptionHandler(g_veh3);
            g_veh3 = nullptr;
        }
    }
    report(g_veh1_hits == 64 && g_veh2_hits == 0 && g_veh3_hits == 64 && g_vch1_hits == 64,
           "VEH/VCH self-removal and neighbor-removal 64x stress without UAF");
}

/* 4. DirectComposition IID acceptance, D3D11 shared texture preservation, GetSharedResourceAdapterLuid & Video */
typedef HRESULT(WINAPI *FN_DCompositionCreateDevice2)(IUnknown *, REFIID, void **);
typedef HRESULT(WINAPI *FN_DCompositionCreateDevice3)(IUnknown *, REFIID, void **);
typedef HRESULT(WINAPI *FN_CreateDXGIFactory1)(REFIID, void **);

static const GUID IID_IUnknown_ = {0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID IID_IDCompositionDevice2_ = {
    0x75F6468D, 0x1B8E, 0x447C, {0x9B, 0xC6, 0x75, 0xFE, 0xA8, 0x0B, 0x5B, 0x25}};
static const GUID IID_IDCompositionDevice3_ = {
    0x0987CB06, 0xF916, 0x48BF, {0x8D, 0x35, 0xCE, 0x76, 0x41, 0x78, 0x1B, 0xD9}};
static const GUID IID_IDXGIFactory2_ = {
    0x50C83A1C, 0xE072, 0x4C48, {0x87, 0xB0, 0x36, 0x30, 0xFA, 0x36, 0xA6, 0xD0}};
static const GUID IID_IDXGIResource_ = {
    0x035F3AB4, 0x482E, 0x4E50, {0xB4, 0x1F, 0x8A, 0x7F, 0x8B, 0xD8, 0x96, 0x0B}};
static const GUID IID_ID3D11Texture2D_ = {
    0x6F15AAF2, 0xD208, 0x4E89, {0x9A, 0xB4, 0x48, 0x95, 0x35, 0xD3, 0x4F, 0x9C}};
static const GUID IID_ID3D11VideoDevice_ = {
    0x10EC4D5B, 0x975A, 0x4689, {0xB9, 0xE4, 0xD0, 0xAA, 0xC3, 0x0F, 0xE3, 0x33}};
static const GUID IID_ID3D11VideoContext1_ = {
    0xA7F026DA, 0xA5F8, 0x4487, {0xA5, 0x64, 0x15, 0xE3, 0x43, 0x57, 0x65, 0x1E}};

static void test_dcomp_d3d11_shared_and_mf(void)
{
    HMODULE dcomp = LoadLibraryW(L"dcomp.dll");
    FN_DCompositionCreateDevice2 create2 =
        dcomp ? (FN_DCompositionCreateDevice2)(void *)GetProcAddress(dcomp, "DCompositionCreateDevice2") : nullptr;
    FN_DCompositionCreateDevice3 create3 =
        dcomp ? (FN_DCompositionCreateDevice3)(void *)GetProcAddress(dcomp, "DCompositionCreateDevice3") : nullptr;
    report(create2 && create3, "dcomp exports present");
    if (create2 && create3) {
        IUnknown *dev2 = nullptr, *unk = nullptr, *dev3 = nullptr;
        HRESULT hr2 = create2(nullptr, &IID_IDCompositionDevice2_, (void **)&dev2);
        HRESULT hru = create2(nullptr, &IID_IUnknown_, (void **)&unk);
        HRESULT hr3 = create3(nullptr, &IID_IDCompositionDevice3_, (void **)&dev3);
        report(hr2 == S_OK && dev2 != nullptr, "DCompositionCreateDevice2 accepts IID_IDCompositionDevice2");
        report(hru == S_OK && unk != nullptr, "DCompositionCreateDevice2 accepts IID_IUnknown");
        report(hr3 == S_OK && dev3 != nullptr, "DCompositionCreateDevice3 accepts IID_IDCompositionDevice3");
        if (dev2)
            dev2->lpVtbl->Release(dev2);
        if (unk)
            unk->lpVtbl->Release(unk);
        if (dev3)
            dev3->lpVtbl->Release(dev3);
    }

    HMODULE mfrw = LoadLibraryW(L"mfreadwrite.dll");
    report(mfrw && GetProcAddress(mfrw, "MFCreateSourceReaderFromURL") &&
               GetProcAddress(mfrw, "MFCreateSourceReaderFromByteStream"),
           "mfreadwrite URL and ByteStream reader exports present");

    HMODULE d3d11 = LoadLibraryW(L"d3d11.dll");
    HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
    PFN_D3D11_CREATE_DEVICE create_d3d =
        d3d11 ? (PFN_D3D11_CREATE_DEVICE)(void *)GetProcAddress(d3d11, "D3D11CreateDevice") : nullptr;
    FN_CreateDXGIFactory1 create_fac =
        dxgi ? (FN_CreateDXGIFactory1)(void *)GetProcAddress(dxgi, "CreateDXGIFactory1") : nullptr;
    if (create_d3d && create_fac) {
        ID3D11Device *devA = nullptr, *devB = nullptr;
        ID3D11DeviceContext *ctxA = nullptr, *ctxB = nullptr;
        if (SUCCEEDED(create_d3d(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr,
                                 0, D3D11_SDK_VERSION, &devA, nullptr, &ctxA)) &&
            SUCCEEDED(create_d3d(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr,
                                 0, D3D11_SDK_VERSION, &devB, nullptr, &ctxB))) {
            ID3D11VideoDevice *vdev = nullptr;
            ID3D11VideoContext1 *vctx1 = nullptr;
            HRESULT hr_vd = devA->lpVtbl->QueryInterface(devA, &IID_ID3D11VideoDevice_, (void **)&vdev);
            HRESULT hr_vc = ctxA->lpVtbl->QueryInterface(ctxA, &IID_ID3D11VideoContext1_, (void **)&vctx1);
            report(hr_vd == S_OK && vdev != nullptr && hr_vc == S_OK && vctx1 != nullptr,
                   "ID3D11VideoDevice and ID3D11VideoContext1 available");
            if (vctx1) {
                HRESULT hr_sub1 = vctx1->lpVtbl->SubmitDecoderBuffers1(vctx1, nullptr, 0, nullptr);
                report(hr_sub1 == E_INVALIDARG, "SubmitDecoderBuffers1 wired (not E_NOTIMPL)");
                vctx1->lpVtbl->Release(vctx1);
            }
            if (vdev)
                vdev->lpVtbl->Release(vdev);

            D3D11_TEXTURE2D_DESC td = {};
            td.Width = 32;
            td.Height = 32;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;

            ID3D11Texture2D *texA = nullptr;
            if (SUCCEEDED(devA->lpVtbl->CreateTexture2D(devA, &td, nullptr, &texA))) {
                ID3D11RenderTargetView *rtv = nullptr;
                if (SUCCEEDED(devA->lpVtbl->CreateRenderTargetView(devA, (ID3D11Resource *)texA, nullptr, &rtv))) {
                    const float color[4] = {0.75f, 0.5f, 0.25f, 1.0f};
                    ctxA->lpVtbl->ClearRenderTargetView(ctxA, rtv, color);
                    ctxA->lpVtbl->Flush(ctxA);
                    /* Ensure GPU work finishes before cross-device open without keyed mutex */
                    D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0};
                    ID3D11Query *q = nullptr;
                    if (SUCCEEDED(devA->lpVtbl->CreateQuery(devA, &qd, &q))) {
                        ctxA->lpVtbl->End(ctxA, (ID3D11Asynchronous *)q);
                        BOOL done_q = FALSE;
                        while (ctxA->lpVtbl->GetData(ctxA, (ID3D11Asynchronous *)q, &done_q, sizeof(done_q), 0) == S_FALSE)
                            Sleep(1);
                        q->lpVtbl->Release(q);
                    }
                    rtv->lpVtbl->Release(rtv);
                }

                IDXGIResource *dxgiRes = nullptr;
                HANDLE sharedHandle = nullptr;
                if (SUCCEEDED(texA->lpVtbl->QueryInterface(texA, &IID_IDXGIResource_, (void **)&dxgiRes))) {
                    dxgiRes->lpVtbl->GetSharedHandle(dxgiRes, &sharedHandle);
                    dxgiRes->lpVtbl->Release(dxgiRes);
                }
                report(sharedHandle != nullptr, "Shared texture handle obtained");

                IDXGIFactory2 *fac2 = nullptr;
                if (sharedHandle && SUCCEEDED(create_fac(&IID_IDXGIFactory2_, (void **)&fac2))) {
                    LUID sharedLuid = {};
                    HRESULT hr_luid = fac2->lpVtbl->GetSharedResourceAdapterLuid(fac2, sharedHandle, &sharedLuid);
                    IDXGIAdapter *adap = nullptr;
                    DXGI_ADAPTER_DESC adesc = {};
                    if (SUCCEEDED(fac2->lpVtbl->EnumAdapters(fac2, 0, &adap))) {
                        adap->lpVtbl->GetDesc(adap, &adesc);
                        adap->lpVtbl->Release(adap);
                    }
                    report(hr_luid == S_OK && sharedLuid.LowPart == adesc.AdapterLuid.LowPart &&
                               sharedLuid.HighPart == adesc.AdapterLuid.HighPart,
                           "IDXGIFactory2::GetSharedResourceAdapterLuid returns matching adapter LUID");
                    fac2->lpVtbl->Release(fac2);
                }

                ID3D11Texture2D *texB = nullptr;
                if (sharedHandle &&
                    SUCCEEDED(devB->lpVtbl->OpenSharedResource(devB, sharedHandle, &IID_ID3D11Texture2D_,
                                                               (void **)&texB))) {
                    D3D11_TEXTURE2D_DESC sd = td;
                    sd.Usage = D3D11_USAGE_STAGING;
                    sd.BindFlags = 0;
                    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    sd.MiscFlags = 0;
                    ID3D11Texture2D *stage = nullptr;
                    if (SUCCEEDED(devB->lpVtbl->CreateTexture2D(devB, &sd, nullptr, &stage))) {
                        ctxB->lpVtbl->CopyResource(ctxB, (ID3D11Resource *)stage, (ID3D11Resource *)texB);
                        D3D11_MAPPED_SUBRESOURCE map = {};
                        if (SUCCEEDED(ctxB->lpVtbl->Map(ctxB, (ID3D11Resource *)stage, 0, D3D11_MAP_READ, 0, &map))) {
                            UINT32 px = *(const UINT32 *)map.pData;
                            UINT32 b = px & 0xFFu, g = (px >> 8) & 0xFFu, r = (px >> 16) & 0xFFu, a = (px >> 24) & 0xFFu;
                            report(b >= 60 && b <= 68 && g >= 124 && g <= 132 && r >= 188 && r <= 196 && a == 255,
                                   "Imported shared texture preserves rendered pixels across D3D11 devices");
                            ctxB->lpVtbl->Unmap(ctxB, (ID3D11Resource *)stage, 0);
                        } else {
                            report(FALSE, "Map staging texture");
                        }
                        stage->lpVtbl->Release(stage);
                    }
                    texB->lpVtbl->Release(texB);
                } else {
                    report(FALSE, "OpenSharedResource on second D3D11 device");
                }
                texA->lpVtbl->Release(texA);
            }
        }
        if (ctxA)
            ctxA->lpVtbl->Release(ctxA);
        if (devA)
            devA->lpVtbl->Release(devA);
        if (ctxB)
            ctxB->lpVtbl->Release(ctxB);
        if (devB)
            devB->lpVtbl->Release(devB);
    }
}

/* 5. WMI hardware classes (Win32_BIOS, Win32_BaseBoard, Win32_ComputerSystemProduct, NumberOfProcesses) */
static const GUID CLSID_WbemLocator_ = {
    0x4590F811, 0x1D3A, 0x11D0, {0x89, 0x1F, 0x00, 0xAA, 0x00, 0x4B, 0x2E, 0x24}};
static const GUID IID_IWbemLocator_ = {
    0xDC12A687, 0x737F, 0x11CF, {0x88, 0x4D, 0x00, 0xAA, 0x00, 0x4B, 0x2E, 0x24}};

static BOOL check_wmi_query(IWbemServices *svc, const WCHAR *query, const WCHAR *prop, BOOL want_uint_nonzero)
{
    BSTR lang = SysAllocString(L"WQL");
    BSTR q = SysAllocString(query);
    IEnumWbemClassObject *en = nullptr;
    HRESULT hr = svc->lpVtbl->ExecQuery(svc, lang, q, WBEM_FLAG_FORWARD_ONLY, nullptr, &en);
    SysFreeString(q);
    SysFreeString(lang);
    if (FAILED(hr) || !en)
        return FALSE;
    IWbemClassObject *obj = nullptr;
    ULONG ret = 0;
    hr = en->lpVtbl->Next(en, 5000, 1, &obj, &ret);
    BOOL ok = (hr == S_OK && ret == 1 && obj != nullptr);
    if (ok && prop) {
        VARIANT v;
        VariantInit(&v);
        if (SUCCEEDED(obj->lpVtbl->Get(obj, prop, 0, &v, nullptr, nullptr))) {
            if (want_uint_nonzero)
                ok = (v.vt == VT_I4 && v.lVal > 0) || (v.vt == VT_UI4 && v.ulVal > 0);
            else
                ok = (v.vt == VT_BSTR && v.bstrVal && v.bstrVal[0] != 0);
        } else {
            ok = FALSE;
        }
        VariantClear(&v);
    }
    if (obj)
        obj->lpVtbl->Release(obj);
    en->lpVtbl->Release(en);
    return ok;
}

static void test_wmi_hardware_classes(void)
{
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWbemLocator *loc = nullptr;
    if (SUCCEEDED(CoCreateInstance(&CLSID_WbemLocator_, nullptr, CLSCTX_INPROC_SERVER, &IID_IWbemLocator_,
                                   (void **)&loc))) {
        BSTR ns = SysAllocString(L"ROOT\\CIMV2");
        IWbemServices *svc = nullptr;
        if (SUCCEEDED(loc->lpVtbl->ConnectServer(loc, ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc))) {
            report(check_wmi_query(svc, L"SELECT * FROM Win32_BIOS", L"Manufacturer", FALSE),
                   "WMI Win32_BIOS returns non-empty Manufacturer");
            report(check_wmi_query(svc, L"SELECT * FROM Win32_BaseBoard", L"Product", FALSE),
                   "WMI Win32_BaseBoard returns non-empty Product");
            report(check_wmi_query(svc, L"SELECT * FROM Win32_ComputerSystemProduct", L"UUID", FALSE),
                   "WMI Win32_ComputerSystemProduct returns non-empty UUID");
            report(check_wmi_query(svc, L"SELECT NumberOfProcesses FROM Win32_OperatingSystem", L"NumberOfProcesses",
                                   TRUE),
                   "WMI Win32_OperatingSystem.NumberOfProcesses > 0");
            svc->lpVtbl->Release(svc);
        } else {
            report(FALSE, "WMI ConnectServer ROOT\\CIMV2");
        }
        SysFreeString(ns);
        loc->lpVtbl->Release(loc);
    } else {
        report(FALSE, "CoCreateInstance CLSID_WbemLocator");
    }
    if (SUCCEEDED(hr))
        CoUninitialize();
}

void mainCRTStartup(void)
{
    test_threadpool_ex();
    test_process_extended_basic_info();
    test_veh_self_removal();
    test_dcomp_d3d11_shared_and_mf();
    test_wmi_hardware_classes();
    report(!failures, "BATCH1 COMPAT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
