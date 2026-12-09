/* Cross-process COM CLSID_StdMarshal, FTM, and ITypeInfo/ITypeInfo2/ITypeLib/ITypeLib2/ITypeComp ORPC regression. */
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/objbase.h>
#include <mime/win32/olectl.h>

WINOLEAPI HRESULT WINAPI CoCreateFreeThreadedMarshaler(IUnknown *outer, IUnknown **result);
WINOLEAPI HRESULT WINAPI CoGetInterfaceAndReleaseStream(IStream *stream, REFIID iid, void **result);

static unsigned failures;

static void out(const char *s)
{
    DWORD n = 0, written;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &written, nullptr);
}

#define CHECK(cond, label)                                                                                             \
    do {                                                                                                               \
        BOOL pass = !!(cond);                                                                                          \
        out(pass ? "PASS " : "FAIL ");                                                                                 \
        out(label);                                                                                                    \
        out("\r\n");                                                                                                   \
        if (!pass)                                                                                                     \
            failures++;                                                                                                \
    } while (0)

static BOOL guid_eq(const GUID *a, const GUID *b)
{
    const BYTE *pa = (const BYTE *)a, *pb = (const BYTE *)b;
    for (size_t i = 0; i < sizeof(GUID); i++)
        if (pa[i] != pb[i])
            return FALSE;
    return TRUE;
}

static BOOL wstr_eq(const WCHAR *a, const WCHAR *b)
{
    if (!a || !b)
        return a == b;
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static WCHAR *wstr_cat(WCHAR *dst, const WCHAR *src)
{
    WCHAR *p = dst;
    while (*p)
        p++;
    while ((*p++ = *src++) != 0)
        ;
    return dst;
}

static void u32_to_wstr(DWORD v, WCHAR *buf)
{
    WCHAR tmp[16];
    int n = 0;
    do {
        tmp[n++] = (WCHAR)(L'0' + (v % 10));
        v /= 10;
    } while (v);
    for (int i = 0; i < n; i++)
        buf[i] = tmp[n - 1 - i];
    buf[n] = 0;
}

static DWORD parse_u32(const WCHAR *s)
{
    DWORD v = 0;
    while (*s >= L'0' && *s <= L'9') {
        v = v * 10 + (DWORD)(*s - L'0');
        s++;
    }
    return v;
}

static const GUID CLSID_StdMarshal_test = {0x00000017, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const GUID IID_IMarshal_test = {0x00000003, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
static const GUID TEST_LIBID = {0x9A8B7C6D, 0x1122, 0x3344, {0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC}};
static const GUID TEST_TIID = {0x9A8B7C6E, 0x1122, 0x3344, {0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC}};
static const GUID TEST_CUSTID = {0x9A8B7C6F, 0x1122, 0x3344, {0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC}};

/* ------------------------------------------------------------------ IMarshal (CLSID_StdMarshal) test object */

typedef struct IMarshalVtbl_test {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *, REFIID, void **);
    ULONG(STDMETHODCALLTYPE *AddRef)(void *);
    ULONG(STDMETHODCALLTYPE *Release)(void *);
    HRESULT(STDMETHODCALLTYPE *GetUnmarshalClass)(void *, REFIID, void *, DWORD, void *, DWORD, CLSID *);
    HRESULT(STDMETHODCALLTYPE *GetMarshalSizeMax)(void *, REFIID, void *, DWORD, void *, DWORD, DWORD *);
    HRESULT(STDMETHODCALLTYPE *MarshalInterface)(void *, IStream *, REFIID, void *, DWORD, void *, DWORD);
    HRESULT(STDMETHODCALLTYPE *UnmarshalInterface)(void *, IStream *, REFIID, void **);
    HRESULT(STDMETHODCALLTYPE *ReleaseMarshalData)(void *, IStream *);
    HRESULT(STDMETHODCALLTYPE *DisconnectObject)(void *, DWORD);
} IMarshalVtbl_test;

typedef struct StdMarshalDisp {
    const IDispatchVtbl *lpVtbl;
    const IMarshalVtbl_test *lpMarshal;
    LONG Refs;
    ITypeInfo *TypeInfo;
    LONG CallCount;
} StdMarshalDisp;

static StdMarshalDisp *from_marshal(void *m)
{
    return (StdMarshalDisp *)((BYTE *)m - __builtin_offsetof(StdMarshalDisp, lpMarshal));
}

static HRESULT STDMETHODCALLTYPE smd_qi(IDispatch *This, REFIID riid, void **out)
{
    StdMarshalDisp *s = (StdMarshalDisp *)This;
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (guid_eq(riid, &IID_IUnknown) || guid_eq(riid, &IID_IDispatch)) {
        *out = s;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    if (guid_eq(riid, &IID_IMarshal_test)) {
        *out = &s->lpMarshal;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE smd_addref(IDispatch *This)
{
    return (ULONG)InterlockedIncrement(&((StdMarshalDisp *)This)->Refs);
}

static ULONG STDMETHODCALLTYPE smd_release(IDispatch *This)
{
    StdMarshalDisp *s = (StdMarshalDisp *)This;
    ULONG r = (ULONG)InterlockedDecrement(&s->Refs);
    if (!r) {
        if (s->TypeInfo)
            s->TypeInfo->lpVtbl->Release(s->TypeInfo);
        HeapFree(GetProcessHeap(), 0, s);
    }
    return r;
}

static HRESULT STDMETHODCALLTYPE smd_get_ti_count(IDispatch *This, UINT *count)
{
    if (!count)
        return E_POINTER;
    *count = 1;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE smd_get_ti(IDispatch *This, UINT idx, LCID lcid, ITypeInfo **info)
{
    (void)lcid;
    StdMarshalDisp *s = (StdMarshalDisp *)This;
    if (!info)
        return E_POINTER;
    *info = nullptr;
    if (idx != 0 || !s->TypeInfo)
        return DISP_E_BADINDEX;
    s->TypeInfo->lpVtbl->AddRef(s->TypeInfo);
    *info = s->TypeInfo;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE smd_get_ids(IDispatch *This, REFIID riid, LPOLESTR *names, UINT count, LCID lcid,
                                             DISPID *ids)
{
    (void)riid;
    (void)lcid;
    StdMarshalDisp *s = (StdMarshalDisp *)This;
    return s->TypeInfo->lpVtbl->GetIDsOfNames(s->TypeInfo, names, count, ids);
}

static HRESULT STDMETHODCALLTYPE smd_invoke(IDispatch *This, DISPID id, REFIID riid, LCID lcid, WORD flags,
                                            DISPPARAMS *params, VARIANT *res, EXCEPINFO *ex, UINT *arg_err)
{
    (void)riid;
    (void)lcid;
    (void)flags;
    (void)ex;
    (void)arg_err;
    StdMarshalDisp *s = (StdMarshalDisp *)This;
    if (id == 42) {
        s->CallCount++;
        if (res) {
            VariantInit(res);
            res->vt = VT_I4;
            LONG v = params && params->cArgs >= 1 ? params->rgvarg[0].lVal : 0;
            res->lVal = v + 100;
        }
        return S_OK;
    }
    return DISP_E_MEMBERNOTFOUND;
}

static const IDispatchVtbl g_smd_vtbl = {smd_qi, smd_addref, smd_release, smd_get_ti_count, smd_get_ti, smd_get_ids,
                                         smd_invoke};

static HRESULT STDMETHODCALLTYPE smm_qi(void *This, REFIID riid, void **out)
{
    return smd_qi((IDispatch *)from_marshal(This), riid, out);
}
static ULONG STDMETHODCALLTYPE smm_addref(void *This) { return smd_addref((IDispatch *)from_marshal(This)); }
static ULONG STDMETHODCALLTYPE smm_release(void *This) { return smd_release((IDispatch *)from_marshal(This)); }
static HRESULT STDMETHODCALLTYPE smm_unmarshal_class(void *This, REFIID iid, void *obj, DWORD ctx, void *res, DWORD fl,
                                                     CLSID *clsid)
{
    (void)This;
    (void)iid;
    (void)obj;
    (void)ctx;
    (void)res;
    (void)fl;
    *clsid = CLSID_StdMarshal_test;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE smm_size_max(void *This, REFIID iid, void *obj, DWORD ctx, void *res, DWORD fl,
                                              DWORD *size)
{
    (void)This;
    (void)iid;
    (void)obj;
    (void)ctx;
    (void)res;
    (void)fl;
    *size = 0;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE smm_marshal(void *This, IStream *st, REFIID iid, void *obj, DWORD ctx, void *res,
                                             DWORD fl)
{
    (void)This;
    (void)st;
    (void)iid;
    (void)obj;
    (void)ctx;
    (void)res;
    (void)fl;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE smm_unmarshal(void *This, IStream *st, REFIID iid, void **out)
{
    (void)This;
    (void)st;
    (void)iid;
    (void)out;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE smm_release_data(void *This, IStream *st)
{
    (void)This;
    (void)st;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE smm_disconnect(void *This, DWORD res)
{
    (void)This;
    (void)res;
    return S_OK;
}

static const IMarshalVtbl_test g_smm_vtbl = {smm_qi,      smm_addref,   smm_release,     smm_unmarshal_class,
                                             smm_size_max, smm_marshal, smm_unmarshal,   smm_release_data,
                                             smm_disconnect};

/* ------------------------------------------------------------------ FTM-aggregating test object */

typedef struct FtmDisp {
    const IDispatchVtbl *lpVtbl;
    LONG Refs;
    IUnknown *Ftm;
} FtmDisp;

static HRESULT STDMETHODCALLTYPE ftmd_qi(IDispatch *This, REFIID riid, void **out)
{
    FtmDisp *f = (FtmDisp *)This;
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (guid_eq(riid, &IID_IUnknown) || guid_eq(riid, &IID_IDispatch)) {
        *out = f;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    if (guid_eq(riid, &IID_IMarshal_test) && f->Ftm)
        return f->Ftm->lpVtbl->QueryInterface(f->Ftm, riid, out);
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE ftmd_addref(IDispatch *This)
{
    return (ULONG)InterlockedIncrement(&((FtmDisp *)This)->Refs);
}

static ULONG STDMETHODCALLTYPE ftmd_release(IDispatch *This)
{
    FtmDisp *f = (FtmDisp *)This;
    ULONG r = (ULONG)InterlockedDecrement(&f->Refs);
    if (!r) {
        if (f->Ftm)
            f->Ftm->lpVtbl->Release(f->Ftm);
        HeapFree(GetProcessHeap(), 0, f);
    }
    return r;
}

static HRESULT STDMETHODCALLTYPE ftmd_get_ti_count(IDispatch *This, UINT *c)
{
    (void)This;
    *c = 0;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE ftmd_get_ti(IDispatch *This, UINT i, LCID l, ITypeInfo **ti)
{
    (void)This;
    (void)i;
    (void)l;
    *ti = nullptr;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE ftmd_get_ids(IDispatch *This, REFIID r, LPOLESTR *n, UINT c, LCID l, DISPID *ids)
{
    (void)This;
    (void)r;
    (void)n;
    (void)c;
    (void)l;
    (void)ids;
    return DISP_E_UNKNOWNNAME;
}
static HRESULT STDMETHODCALLTYPE ftmd_invoke(IDispatch *This, DISPID id, REFIID r, LCID l, WORD fl, DISPPARAMS *p,
                                             VARIANT *res, EXCEPINFO *ex, UINT *ae)
{
    (void)This;
    (void)r;
    (void)l;
    (void)fl;
    (void)p;
    (void)ex;
    (void)ae;
    if (id == 7 && res) {
        VariantInit(res);
        res->vt = VT_I4;
        res->lVal = 777;
        return S_OK;
    }
    return DISP_E_MEMBERNOTFOUND;
}
static const IDispatchVtbl g_ftmd_vtbl = {ftmd_qi,     ftmd_addref, ftmd_release, ftmd_get_ti_count,
                                          ftmd_get_ti, ftmd_get_ids, ftmd_invoke};

/* ------------------------------------------------------------------ build rich ITypeLib2 / ITypeInfo2 */

static HRESULT build_test_typeinfo(const WCHAR *tlb_path, ITypeLib **tl_out, ITypeInfo **ti_out)
{
    ICreateTypeLib2 *ctl = nullptr;
    HRESULT hr = CreateTypeLib2(sizeof(void *) == 8 ? SYS_WIN64 : SYS_WIN32, tlb_path, &ctl);
    if (FAILED(hr))
        return hr;
    ctl->lpVtbl->SetName(ctl, L"MimeTestLib");
    ctl->lpVtbl->SetDocString(ctl, L"Test Library Doc");
    ctl->lpVtbl->SetGuid(ctl, &TEST_LIBID);
    ctl->lpVtbl->SetVersion(ctl, 1, 2);

    VARIANT lib_cd;
    VariantInit(&lib_cd);
    lib_cd.vt = VT_BSTR;
    lib_cd.bstrVal = SysAllocString(L"CustLibVal");
    ctl->lpVtbl->SetCustData(ctl, &TEST_CUSTID, &lib_cd);
    VariantClear(&lib_cd);

    ICreateTypeInfo *cti = nullptr;
    hr = ctl->lpVtbl->CreateTypeInfo(ctl, L"IMimeTest", TKIND_DISPATCH, &cti);
    if (FAILED(hr)) {
        ctl->lpVtbl->Release(ctl);
        return hr;
    }
    ICreateTypeInfo2 *cti2 = nullptr;
    cti->lpVtbl->QueryInterface(cti, &IID_ICreateTypeInfo2, (void **)&cti2);
    cti->lpVtbl->SetGuid(cti, &TEST_TIID);
    cti->lpVtbl->SetDocString(cti, L"Interface Doc");

    if (cti2) {
        VARIANT ti_cd;
        VariantInit(&ti_cd);
        ti_cd.vt = VT_I4;
        ti_cd.lVal = 0x12345678;
        hr = cti2->lpVtbl->SetCustData(cti2, &TEST_CUSTID, &ti_cd);
        VariantClear(&ti_cd);
        cti2->lpVtbl->Release(cti2);
        if (FAILED(hr)) {
            cti->lpVtbl->Release(cti);
            ctl->lpVtbl->Release(ctl);
            return hr;
        }
    }

    PARAMDESCEX def_ex = {};
    def_ex.cBytes = sizeof(def_ex);
    VariantInit(&def_ex.varDefaultValue);
    def_ex.varDefaultValue.vt = VT_BSTR;
    def_ex.varDefaultValue.bstrVal = SysAllocString(L"default_arg");

    TYPEDESC sub_td = {};
    sub_td.vt = VT_I4;
    ELEMDESC params[2] = {};
    params[0].tdesc.vt = VT_PTR;
    params[0].tdesc.lptdesc = &sub_td;
    params[0].paramdesc.wParamFlags = PARAMFLAG_FIN;
    params[1].tdesc.vt = VT_BSTR;
    params[1].paramdesc.wParamFlags = PARAMFLAG_FIN | PARAMFLAG_FOPT | PARAMFLAG_FHASDEFAULT;
    params[1].paramdesc.pparamdescex = &def_ex;

    FUNCDESC fd = {};
    fd.memid = 42;
    fd.funckind = FUNC_DISPATCH;
    fd.invkind = INVOKE_FUNC;
    fd.callconv = CC_STDCALL;
    fd.cParams = 2;
    fd.cParamsOpt = 1;
    fd.lprgelemdescParam = params;
    fd.elemdescFunc.tdesc.vt = VT_I4;
    cti->lpVtbl->AddFuncDesc(cti, 0, &fd);
    LPOLESTR fnames[3] = {L"AddHundred", L"val", L"tag"};
    cti->lpVtbl->SetFuncAndParamNames(cti, 0, fnames, 3);
    cti->lpVtbl->SetFuncDocString(cti, 0, L"Adds 100");
    VariantClear(&def_ex.varDefaultValue);

    VARIANT vconst;
    VariantInit(&vconst);
    vconst.vt = VT_I4;
    vconst.lVal = 9876;
    VARDESC vd = {};
    vd.memid = 99;
    vd.varkind = VAR_CONST;
    vd.lpvarValue = &vconst;
    vd.elemdescVar.tdesc.vt = VT_I4;
    cti->lpVtbl->AddVarDesc(cti, 0, &vd);
    cti->lpVtbl->SetVarName(cti, 0, L"TestConst");
    cti->lpVtbl->SetVarDocString(cti, 0, L"Const Doc");

    cti->lpVtbl->LayOut(cti);
    if (cti2)
        cti2->lpVtbl->Release(cti2);
    cti->lpVtbl->Release(cti);
    hr = ctl->lpVtbl->SaveAllChanges(ctl);
    ctl->lpVtbl->Release(ctl);
    if (FAILED(hr))
        return hr;

    hr = LoadTypeLib(tlb_path, tl_out);
    if (SUCCEEDED(hr)) {
        hr = (*tl_out)->lpVtbl->GetTypeInfoOfGuid(*tl_out, &TEST_TIID, ti_out);
        if (FAILED(hr)) {
            (*tl_out)->lpVtbl->Release(*tl_out);
            *tl_out = nullptr;
        }
    }
    return hr;
}

static void paths_for_pid(DWORD pid, WCHAR *bin_path, WCHAR *tlb_path, WCHAR *ready_name, WCHAR *done_name)
{
    WCHAR temp[MAX_PATH], pid_s[16];
    GetTempPathW(MAX_PATH, temp);
    u32_to_wstr(pid, pid_s);

    bin_path[0] = 0;
    wstr_cat(bin_path, temp);
    wstr_cat(bin_path, L"mime_ti_test_");
    wstr_cat(bin_path, pid_s);
    wstr_cat(bin_path, L".bin");

    tlb_path[0] = 0;
    wstr_cat(tlb_path, temp);
    wstr_cat(tlb_path, L"mime_ti_test_");
    wstr_cat(tlb_path, pid_s);
    wstr_cat(tlb_path, L".tlb");

    ready_name[0] = 0;
    wstr_cat(ready_name, L"Local\\MimeTiReady_");
    wstr_cat(ready_name, pid_s);

    done_name[0] = 0;
    wstr_cat(done_name, L"Local\\MimeTiDone_");
    wstr_cat(done_name, pid_s);
}

static HRESULT stream_to_buf(IStream *s, BYTE **buf, ULONG *len)
{
    LARGE_INTEGER zero = {};
    ULARGE_INTEGER end = {};
    HRESULT hr = s->lpVtbl->Seek(s, zero, STREAM_SEEK_END, &end);
    if (FAILED(hr))
        return hr;
    *len = (ULONG)end.QuadPart;
    *buf = HeapAlloc(GetProcessHeap(), 0, *len);
    if (!*buf)
        return E_OUTOFMEMORY;
    s->lpVtbl->Seek(s, zero, STREAM_SEEK_SET, nullptr);
    ULONG got = 0;
    return s->lpVtbl->Read(s, *buf, *len, &got);
}

static int run_server(DWORD parent_pid)
{
    WCHAR bin_path[MAX_PATH], tlb_path[MAX_PATH], ready_name[64], done_name[64];
    paths_for_pid(parent_pid, bin_path, tlb_path, ready_name, done_name);

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr))
        return 10;

    ITypeLib *tl = nullptr;
    ITypeInfo *ti = nullptr;
    hr = build_test_typeinfo(tlb_path, &tl, &ti);
    if (FAILED(hr))
        return 11;

    StdMarshalDisp *smd = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*smd));
    smd->lpVtbl = &g_smd_vtbl;
    smd->lpMarshal = &g_smm_vtbl;
    smd->Refs = 1;
    smd->TypeInfo = ti;
    ti->lpVtbl->AddRef(ti);

    FtmDisp *ftmd = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*ftmd));
    ftmd->lpVtbl = &g_ftmd_vtbl;
    ftmd->Refs = 1;
    CoCreateFreeThreadedMarshaler((IUnknown *)ftmd, &ftmd->Ftm);

    IStream *s1 = nullptr, *s2 = nullptr;
    CreateStreamOnHGlobal(nullptr, TRUE, &s1);
    CreateStreamOnHGlobal(nullptr, TRUE, &s2);
    hr = CoMarshalInterface(s1, &IID_IDispatch, (IUnknown *)smd, MSHCTX_LOCAL, nullptr, MSHLFLAGS_NORMAL);
    HRESULT hr2 = CoMarshalInterface(s2, &IID_IDispatch, (IUnknown *)ftmd, MSHCTX_LOCAL, nullptr, MSHLFLAGS_NORMAL);
    if (FAILED(hr) || FAILED(hr2))
        return 12;

    BYTE *b1 = nullptr, *b2 = nullptr;
    ULONG l1 = 0, l2 = 0;
    stream_to_buf(s1, &b1, &l1);
    stream_to_buf(s2, &b2, &l2);
    s1->lpVtbl->Release(s1);
    s2->lpVtbl->Release(s2);

    HANDLE hf = CreateFileW(bin_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE)
        return 13;
    DWORD wr = 0;
    WriteFile(hf, &l1, 4, &wr, nullptr);
    WriteFile(hf, b1, l1, &wr, nullptr);
    WriteFile(hf, &l2, 4, &wr, nullptr);
    WriteFile(hf, b2, l2, &wr, nullptr);
    CloseHandle(hf);
    HeapFree(GetProcessHeap(), 0, b1);
    HeapFree(GetProcessHeap(), 0, b2);

    HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, ready_name);
    HANDLE done = OpenEventW(SYNCHRONIZE, FALSE, done_name);
    if (ready)
        SetEvent(ready);

    for (;;) {
        DWORD w = MsgWaitForMultipleObjects(done ? 1 : 0, &done, FALSE, 15000, QS_ALLINPUT);
        if (w == WAIT_OBJECT_0 || w == WAIT_TIMEOUT)
            break;
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (ready)
        CloseHandle(ready);
    if (done)
        CloseHandle(done);
    smd->lpVtbl->Release((IDispatch *)smd);
    ftmd->lpVtbl->Release((IDispatch *)ftmd);
    ti->lpVtbl->Release(ti);
    tl->lpVtbl->Release(tl);
    CoUninitialize();
    return 0;
}

int mainCRTStartup(void)
{
    LPWSTR cmd = GetCommandLineW();
    for (LPWSTR p = cmd; *p; p++) {
        if (p[0] == L'-' && p[1] == L'-' && p[2] == L's' && p[3] == L'e' && p[4] == L'r' && p[5] == L'v' &&
            p[6] == L'e' && p[7] == L'r' && p[8] == L' ') {
            ExitProcess((UINT)run_server(parse_u32(p + 9)));
        }
    }

    DWORD pid = GetCurrentProcessId();
    WCHAR bin_path[MAX_PATH], tlb_path[MAX_PATH], ready_name[64], done_name[64];
    paths_for_pid(pid, bin_path, tlb_path, ready_name, done_name);

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    CHECK(SUCCEEDED(hr), "CoInitializeEx");

    /* Check inproc CoGetMarshalSizeMax / CoMarshalInterface with FTM */
    FtmDisp *local_ftm = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*local_ftm));
    local_ftm->lpVtbl = &g_ftmd_vtbl;
    local_ftm->Refs = 1;
    CoCreateFreeThreadedMarshaler((IUnknown *)local_ftm, &local_ftm->Ftm);
    DWORD sz_local = 0;
    hr = CoGetMarshalSizeMax(&sz_local, &IID_IDispatch, (IUnknown *)local_ftm, MSHCTX_LOCAL, nullptr, MSHLFLAGS_NORMAL);
    CHECK(SUCCEEDED(hr) && sz_local >= 64, "CoGetMarshalSizeMax FTM MSHCTX_LOCAL");
    local_ftm->lpVtbl->Release((IDispatch *)local_ftm);

    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, ready_name);
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, done_name);

    WCHAR exe_path[MAX_PATH], child_cmd[MAX_PATH + 64], pid_s[16];
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    u32_to_wstr(pid, pid_s);
    child_cmd[0] = 0;
    wstr_cat(child_cmd, L"\"");
    wstr_cat(child_cmd, exe_path);
    wstr_cat(child_cmd, L"\" --server ");
    wstr_cat(child_cmd, pid_s);

    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    BOOL ok = CreateProcessW(exe_path, child_cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
    CHECK(ok, "CreateProcessW server");

    if (ok) {
        HANDLE waits[2] = {ready, pi.hProcess};
        DWORD w = WaitForMultipleObjects(2, waits, FALSE, 15000);
        CHECK(w == WAIT_OBJECT_0, "server signaled ready");

        if (w == WAIT_OBJECT_0) {
            HANDLE hf = CreateFileW(bin_path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            CHECK(hf != INVALID_HANDLE_VALUE, "open marshal bin");
            if (hf != INVALID_HANDLE_VALUE) {
                DWORD fsz = GetFileSize(hf, nullptr), rd = 0;
                BYTE *buf = HeapAlloc(GetProcessHeap(), 0, fsz);
                ReadFile(hf, buf, fsz, &rd, nullptr);
                CloseHandle(hf);

                ULONG l1 = 0, l2 = 0;
                memcpy(&l1, buf, 4);
                BYTE *p1 = buf + 4;
                memcpy(&l2, p1 + l1, 4);
                BYTE *p2 = p1 + l1 + 4;

                IStream *s1 = nullptr, *s2 = nullptr;
                CreateStreamOnHGlobal(nullptr, TRUE, &s1);
                CreateStreamOnHGlobal(nullptr, TRUE, &s2);
                ULONG wr = 0;
                s1->lpVtbl->Write(s1, p1, l1, &wr);
                s2->lpVtbl->Write(s2, p2, l2, &wr);
                LARGE_INTEGER zero = {};
                s1->lpVtbl->Seek(s1, zero, STREAM_SEEK_SET, nullptr);
                s2->lpVtbl->Seek(s2, zero, STREAM_SEEK_SET, nullptr);

                /* 1. CLSID_StdMarshal cross-process unmarshal + Invoke */
                IDispatch *d1 = nullptr;
                hr = CoGetInterfaceAndReleaseStream(s1, &IID_IDispatch, (void **)&d1);
                CHECK(SUCCEEDED(hr) && d1 != nullptr, "CoGetInterfaceAndReleaseStream CLSID_StdMarshal");
                if (d1) {
                    UINT tic = 0;
                    hr = d1->lpVtbl->GetTypeInfoCount(d1, &tic);
                    CHECK(hr == S_OK && tic == 1, "IDispatch::GetTypeInfoCount");

                    VARIANT arg, res;
                    VariantInit(&arg);
                    VariantInit(&res);
                    arg.vt = VT_I4;
                    arg.lVal = 23;
                    DISPPARAMS dp = {&arg, nullptr, 1, 0};
                    hr = d1->lpVtbl->Invoke(d1, 42, &IID_NULL, 0x409, DISPATCH_METHOD, &dp, &res, nullptr, nullptr);
                    CHECK(hr == S_OK && res.vt == VT_I4 && res.lVal == 123, "IDispatch::Invoke over StdMarshal");

                    /* 2. Cross-process ITypeInfo */
                    ITypeInfo *ti = nullptr;
                    hr = d1->lpVtbl->GetTypeInfo(d1, 0, 0x409, &ti);
                    CHECK(SUCCEEDED(hr) && ti != nullptr, "IDispatch::GetTypeInfo cross-process");
                    if (ti) {
                        TYPEATTR *attr = nullptr;
                        hr = ti->lpVtbl->GetTypeAttr(ti, &attr);
                        CHECK(hr == S_OK && attr && guid_eq(&attr->guid, &TEST_TIID) && attr->cFuncs == 1 &&
                                  attr->cVars == 1,
                              "ITypeInfo::GetTypeAttr");
                        if (attr)
                            ti->lpVtbl->ReleaseTypeAttr(ti, attr);

                        FUNCDESC *fd = nullptr;
                        hr = ti->lpVtbl->GetFuncDesc(ti, 0, &fd);
                        CHECK(hr == S_OK && fd && fd->memid == 42 && fd->cParams == 2 &&
                                  fd->lprgelemdescParam[0].tdesc.vt == VT_PTR &&
                                  fd->lprgelemdescParam[0].tdesc.lptdesc &&
                                  fd->lprgelemdescParam[0].tdesc.lptdesc->vt == VT_I4 &&
                                  (fd->lprgelemdescParam[1].paramdesc.wParamFlags & PARAMFLAG_FHASDEFAULT) &&
                                  fd->lprgelemdescParam[1].paramdesc.pparamdescex &&
                                  fd->lprgelemdescParam[1].paramdesc.pparamdescex->varDefaultValue.vt == VT_BSTR &&
                                  wstr_eq(fd->lprgelemdescParam[1].paramdesc.pparamdescex->varDefaultValue.bstrVal,
                                          L"default_arg"),
                              "ITypeInfo::GetFuncDesc nested ptr and default");
                        if (fd)
                            ti->lpVtbl->ReleaseFuncDesc(ti, fd);

                        VARDESC *vd = nullptr;
                        hr = ti->lpVtbl->GetVarDesc(ti, 0, &vd);
                        CHECK(hr == S_OK && vd && vd->memid == 99 && vd->varkind == VAR_CONST && vd->lpvarValue &&
                                  vd->lpvarValue->vt == VT_I4 && vd->lpvarValue->lVal == 9876,
                              "ITypeInfo::GetVarDesc const");
                        if (vd)
                            ti->lpVtbl->ReleaseVarDesc(ti, vd);

                        BSTR names[4] = {};
                        UINT ncnt = 0;
                        hr = ti->lpVtbl->GetNames(ti, 42, names, 4, &ncnt);
                        CHECK(hr == S_OK && ncnt == 3 && wstr_eq(names[0], L"AddHundred") &&
                                  wstr_eq(names[1], L"val") && wstr_eq(names[2], L"tag"),
                              "ITypeInfo::GetNames");
                        for (UINT i = 0; i < ncnt; i++)
                            SysFreeString(names[i]);

                        BSTR dname = nullptr, ddoc = nullptr;
                        hr = ti->lpVtbl->GetDocumentation(ti, 42, &dname, &ddoc, nullptr, nullptr);
                        CHECK(hr == S_OK && wstr_eq(dname, L"AddHundred") && wstr_eq(ddoc, L"Adds 100"),
                              "ITypeInfo::GetDocumentation optional nulls");
                        SysFreeString(dname);
                        SysFreeString(ddoc);

                        LPOLESTR in_names[2] = {L"addhundred", L"TAG"};
                        MEMBERID out_ids[2] = {};
                        hr = ti->lpVtbl->GetIDsOfNames(ti, in_names, 2, out_ids);
                        CHECK(hr == S_OK && out_ids[0] == 42 && out_ids[1] == 1, "ITypeInfo::GetIDsOfNames");

                        /* 3. Cross-process ITypeInfo2 */
                        ITypeInfo2 *ti2 = nullptr;
                        hr = ti->lpVtbl->QueryInterface(ti, &IID_ITypeInfo2, (void **)&ti2);
                        CHECK(hr == S_OK && ti2 != nullptr, "QI IID_ITypeInfo2");
                        if (ti2) {
                            TYPEKIND tk = TKIND_MAX;
                            hr = ti2->lpVtbl->GetTypeKind(ti2, &tk);
                            CHECK(hr == S_OK && tk == TKIND_DISPATCH, "ITypeInfo2::GetTypeKind");

                            UINT fidx = 99;
                            hr = ti2->lpVtbl->GetFuncIndexOfMemId(ti2, 42, INVOKE_FUNC, &fidx);
                            CHECK(hr == S_OK && fidx == 0, "ITypeInfo2::GetFuncIndexOfMemId");

                            VARIANT cval;
                            VariantInit(&cval);
                            hr = ti2->lpVtbl->GetCustData(ti2, &TEST_CUSTID, &cval);
                            CHECK(hr == S_OK && cval.vt == VT_I4 && cval.lVal == 0x12345678,
                                  "ITypeInfo2::GetCustData");
                            VariantClear(&cval);

                            CUSTDATA cd = {};
                            hr = ti2->lpVtbl->GetAllCustData(ti2, &cd);
                            CHECK(hr == S_OK && cd.cCustData == 1 && guid_eq(&cd.prgCustData[0].guid, &TEST_CUSTID),
                                  "ITypeInfo2::GetAllCustData");
                            ClearCustData(&cd);
                            ti2->lpVtbl->Release(ti2);
                        }

                        /* 4. Cross-process ITypeLib & ITypeLib2 & ITypeComp */
                        ITypeLib *tl = nullptr;
                        UINT tl_idx = 99;
                        hr = ti->lpVtbl->GetContainingTypeLib(ti, &tl, &tl_idx);
                        CHECK(hr == S_OK && tl != nullptr && tl_idx == 0, "ITypeInfo::GetContainingTypeLib");
                        if (tl) {
                            UINT cnt = tl->lpVtbl->GetTypeInfoCount(tl);
                            CHECK(cnt == 1, "ITypeLib::GetTypeInfoCount");

                            TLIBATTR *la = nullptr;
                            hr = tl->lpVtbl->GetLibAttr(tl, &la);
                            CHECK(hr == S_OK && la && guid_eq(&la->guid, &TEST_LIBID) && la->wMajorVerNum == 1 &&
                                      la->wMinorVerNum == 2,
                                  "ITypeLib::GetLibAttr");
                            if (la)
                                tl->lpVtbl->ReleaseTLibAttr(tl, la);

                            WCHAR name_buf[32] = L"addhundred";
                            BOOL is_n = FALSE;
                            hr = tl->lpVtbl->IsName(tl, name_buf, 0, &is_n);
                            CHECK(hr == S_OK && is_n && wstr_eq(name_buf, L"AddHundred"), "ITypeLib::IsName");

                            ITypeLib2 *tl2 = nullptr;
                            hr = tl->lpVtbl->QueryInterface(tl, &IID_ITypeLib2, (void **)&tl2);
                            CHECK(hr == S_OK && tl2 != nullptr, "QI IID_ITypeLib2");
                            if (tl2) {
                                VARIANT lcv;
                                VariantInit(&lcv);
                                hr = tl2->lpVtbl->GetCustData(tl2, &TEST_CUSTID, &lcv);
                                CHECK(hr == S_OK && lcv.vt == VT_BSTR && wstr_eq(lcv.bstrVal, L"CustLibVal"),
                                      "ITypeLib2::GetCustData");
                                VariantClear(&lcv);
                                tl2->lpVtbl->Release(tl2);
                            }

                            ITypeComp *tc = nullptr;
                            hr = ti->lpVtbl->GetTypeComp(ti, &tc);
                            CHECK(hr == S_OK && tc != nullptr, "ITypeInfo::GetTypeComp");
                            if (tc) {
                                ITypeInfo *bti = nullptr;
                                DESCKIND dk = DESCKIND_NONE;
                                BINDPTR bp = {};
                                hr = tc->lpVtbl->Bind(tc, L"TestConst", 0, 0, &bti, &dk, &bp);
                                CHECK(hr == S_OK && dk == DESCKIND_VARDESC && bti != nullptr && bp.lpvardesc &&
                                          bp.lpvardesc->lpvarValue && bp.lpvardesc->lpvarValue->lVal == 9876,
                                      "ITypeComp::Bind VARDESC");
                                if (bp.lpvardesc && bti)
                                    bti->lpVtbl->ReleaseVarDesc(bti, bp.lpvardesc);
                                if (bti)
                                    bti->lpVtbl->Release(bti);
                                tc->lpVtbl->Release(tc);
                            }
                            tl->lpVtbl->Release(tl);
                        }
                        ti->lpVtbl->Release(ti);
                    }
                    d1->lpVtbl->Release(d1);
                }

                /* 5. FTM cross-process unmarshal + Invoke */
                IDispatch *d2 = nullptr;
                hr = CoGetInterfaceAndReleaseStream(s2, &IID_IDispatch, (void **)&d2);
                CHECK(SUCCEEDED(hr) && d2 != nullptr, "CoGetInterfaceAndReleaseStream FTM MSHCTX_LOCAL");
                if (d2) {
                    VARIANT res;
                    VariantInit(&res);
                    DISPPARAMS dp = {};
                    hr = d2->lpVtbl->Invoke(d2, 7, &IID_NULL, 0x409, DISPATCH_METHOD, &dp, &res, nullptr, nullptr);
                    CHECK(hr == S_OK && res.vt == VT_I4 && res.lVal == 777, "IDispatch::Invoke over FTM");
                    d2->lpVtbl->Release(d2);
                }
                HeapFree(GetProcessHeap(), 0, buf);
            }
        }

        SetEvent(done);
        WaitForSingleObject(pi.hProcess, 10000);
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        CHECK(code == 0, "server clean exit");
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }

    CloseHandle(ready);
    CloseHandle(done);
    DeleteFileW(bin_path);
    DeleteFileW(tlb_path);
    CoUninitialize();
    out(failures ? "REGRESSION FAIL\r\n" : "REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
