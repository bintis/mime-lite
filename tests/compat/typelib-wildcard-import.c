/* Wildcard QueryPathOfRegTypeLib/LoadRegTypeLib and dynamic in-memory ICreateTypeLib2 import growth regression. */
#include <mime/win32/winbase.h>
#include <mime/win32/objbase.h>
#include <mime/win32/olectl.h>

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

static DWORD wstr_bytes(const WCHAR *s)
{
    DWORD n = 0;
    while (s[n])
        n++;
    return (n + 1) * sizeof(WCHAR);
}

static BOOL set_reg_default_sz(HKEY root, const WCHAR *subkey, const WCHAR *val)
{
    HKEY k = nullptr;
    if (RegCreateKeyExW(root, subkey, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return FALSE;
    LSTATUS st = RegSetValueExW(k, nullptr, 0, REG_SZ, (const BYTE *)val, wstr_bytes(val));
    RegCloseKey(k);
    return st == ERROR_SUCCESS;
}

static const GUID LIBID_StdOle_test = {0x00020430, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID IID_IDispatch_test = {0x00020400, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID IID_IUnknown_test = {0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID TEST_REG_LIBID = {0xD4E5F601, 0x7788, 0x49AA, {0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11, 0x22}};
static const GUID INMEM_LIB_A = {0xD4E5F610, 0x7788, 0x49AA, {0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11, 0x22}};
static const GUID INMEM_IFACE_A = {0xD4E5F611, 0x7788, 0x49AA, {0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11, 0x22}};
static const GUID INMEM_IFACE_B = {0xD4E5F612, 0x7788, 0x49AA, {0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11, 0x22}};
static const GUID INMEM_LIB_C = {0xD4E5F613, 0x7788, 0x49AA, {0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11, 0x22}};
static const GUID INMEM_IFACE_C = {0xD4E5F614, 0x7788, 0x49AA, {0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11, 0x22}};
static const GUID INMEM_MAIN_IFACE = {0xD4E5F620, 0x7788, 0x49AA, {0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11, 0x22}};

static void test_wildcard_registry_lookup(ITypeLib **stdole_out)
{
    BSTR stdole_path = nullptr;
    HRESULT hr = QueryPathOfRegTypeLib(&LIBID_StdOle_test, 0xFFFF, 0xFFFF, 0, &stdole_path);
    CHECK(hr == S_OK && stdole_path && stdole_path[0], "QueryPathOfRegTypeLib(LIBID_StdOle, 0xFFFF, 0xFFFF)");
    SysFreeString(stdole_path);

    hr = LoadRegTypeLib(&LIBID_StdOle_test, 0xFFFF, 0xFFFF, 0, stdole_out);
    CHECK(hr == S_OK && *stdole_out != nullptr, "LoadRegTypeLib(LIBID_StdOle, 0xFFFF, 0xFFFF)");

    const WCHAR *root_sub = L"Software\\Classes\\TypeLib\\{D4E5F601-7788-49AA-BBCC-DDEEFF001122}";
    RegDeleteTreeW(HKEY_CURRENT_USER, root_sub);

#ifdef _WIN64
    const WCHAR *plat = L"win64";
#else
    const WCHAR *plat = L"win32";
#endif
    (void)plat;

    BOOL reg_ok =
#ifdef _WIN64
        set_reg_default_sz(HKEY_CURRENT_USER,
                           L"Software\\Classes\\TypeLib\\{D4E5F601-7788-49AA-BBCC-DDEEFF001122}\\1.0\\0\\win64",
                           L"C:\\fake\\mime_tlb_v1_0.tlb") &&
        set_reg_default_sz(HKEY_CURRENT_USER,
                           L"Software\\Classes\\TypeLib\\{D4E5F601-7788-49AA-BBCC-DDEEFF001122}\\2.1\\FLAGS", L"0") &&
        set_reg_default_sz(HKEY_CURRENT_USER,
                           L"Software\\Classes\\TypeLib\\{D4E5F601-7788-49AA-BBCC-DDEEFF001122}\\2.1\\HELPDIR",
                           L"C:\\fake") &&
        set_reg_default_sz(HKEY_CURRENT_USER,
                           L"Software\\Classes\\TypeLib\\{D4E5F601-7788-49AA-BBCC-DDEEFF001122}\\2.1\\409\\win64",
                           L"C:\\fake\\mime_tlb_v2_1.tlb") &&
        set_reg_default_sz(HKEY_CURRENT_USER,
                           L"Software\\Classes\\TypeLib\\{D4E5F601-7788-49AA-BBCC-DDEEFF001122}\\2.5\\409\\win64",
                           L"C:\\fake\\mime_tlb_v2_5.tlb");
#else
        set_reg_default_sz(HKEY_CURRENT_USER,
                           L"Software\\Classes\\TypeLib\\{D4E5F601-7788-49AA-BBCC-DDEEFF001122}\\1.0\\0\\win32",
                           L"C:\\fake\\mime_tlb_v1_0.tlb") &&
        set_reg_default_sz(HKEY_CURRENT_USER,
                           L"Software\\Classes\\TypeLib\\{D4E5F601-7788-49AA-BBCC-DDEEFF001122}\\2.1\\FLAGS", L"0") &&
        set_reg_default_sz(HKEY_CURRENT_USER,
                           L"Software\\Classes\\TypeLib\\{D4E5F601-7788-49AA-BBCC-DDEEFF001122}\\2.1\\HELPDIR",
                           L"C:\\fake") &&
        set_reg_default_sz(HKEY_CURRENT_USER,
                           L"Software\\Classes\\TypeLib\\{D4E5F601-7788-49AA-BBCC-DDEEFF001122}\\2.1\\409\\win32",
                           L"C:\\fake\\mime_tlb_v2_1.tlb") &&
        set_reg_default_sz(HKEY_CURRENT_USER,
                           L"Software\\Classes\\TypeLib\\{D4E5F601-7788-49AA-BBCC-DDEEFF001122}\\2.5\\409\\win32",
                           L"C:\\fake\\mime_tlb_v2_5.tlb");
#endif
    CHECK(reg_ok, "setup temporary HKCU TypeLib registry keys");

    BSTR p = nullptr;
    hr = QueryPathOfRegTypeLib(&TEST_REG_LIBID, 0xFFFF, 0xFFFF, 0, &p);
    CHECK(hr == S_OK && wstr_eq(p, L"C:\\fake\\mime_tlb_v2_5.tlb"),
          "QueryPathOfRegTypeLib(0xFFFF, 0xFFFF, 0) picks highest 2.5 with 409 LCID fallback");
    SysFreeString(p);

    p = nullptr;
    hr = QueryPathOfRegTypeLib(&TEST_REG_LIBID, 2, 0xFFFF, 0x804, &p);
    CHECK(hr == S_OK && wstr_eq(p, L"C:\\fake\\mime_tlb_v2_5.tlb"),
          "QueryPathOfRegTypeLib(2, 0xFFFF, 0x804) picks highest minor 2.5");
    SysFreeString(p);

    p = nullptr;
    hr = QueryPathOfRegTypeLib(&TEST_REG_LIBID, 2, 1, LOCALE_USER_DEFAULT, &p);
    CHECK(hr == S_OK && wstr_eq(p, L"C:\\fake\\mime_tlb_v2_1.tlb"),
          "QueryPathOfRegTypeLib(2, 1, LOCALE_USER_DEFAULT) resolves exact minor 2.1 ignoring FLAGS/HELPDIR");
    SysFreeString(p);

    p = nullptr;
    hr = QueryPathOfRegTypeLib(&TEST_REG_LIBID, 1, 0xFFFF, LOCALE_SYSTEM_DEFAULT, &p);
    CHECK(hr == S_OK && wstr_eq(p, L"C:\\fake\\mime_tlb_v1_0.tlb"),
          "QueryPathOfRegTypeLib(1, 0xFFFF, LOCALE_SYSTEM_DEFAULT) picks 1.0");
    SysFreeString(p);

    RegDeleteTreeW(HKEY_CURRENT_USER, root_sub);
}

typedef HRESULT(WINAPI *PFN_OACreateTypeLib2)(SYSKIND kind, LPCOLESTR file, ICreateTypeLib2 **out);

static HRESULT make_inmem_iface(const GUID *lib_guid, WCHAR *iface_name, const GUID *iface_guid, ITypeInfo *iunk_ti,
                                ICreateTypeLib2 **lib_out, ITypeInfo **ti_out)
{
    SYSKIND sk = sizeof(void *) == 8 ? SYS_WIN64 : SYS_WIN32;
    ICreateTypeLib2 *ctl = nullptr;
    HRESULT hr = CreateTypeLib2(sk, L"mime_inmem_unregistered.tlb", &ctl);
    if (FAILED(hr))
        return hr;
    if (lib_guid)
        ctl->lpVtbl->SetGuid(ctl, lib_guid);
    ctl->lpVtbl->SetVersion(ctl, 1, 0);

    ICreateTypeInfo *cti = nullptr;
    hr = ctl->lpVtbl->CreateTypeInfo(ctl, iface_name, TKIND_INTERFACE, &cti);
    if (FAILED(hr)) {
        ctl->lpVtbl->Release(ctl);
        return hr;
    }
    cti->lpVtbl->SetGuid(cti, iface_guid);
    if (iunk_ti) {
        HREFTYPE href = 0;
        hr = cti->lpVtbl->AddRefTypeInfo(cti, iunk_ti, &href);
        if (SUCCEEDED(hr))
            hr = cti->lpVtbl->AddImplType(cti, 0, href);
        if (FAILED(hr)) {
            cti->lpVtbl->Release(cti);
            ctl->lpVtbl->Release(ctl);
            return hr;
        }
    }
    cti->lpVtbl->LayOut(cti);
    hr = cti->lpVtbl->QueryInterface(cti, &IID_ITypeInfo, (void **)ti_out);
    cti->lpVtbl->Release(cti);
    if (FAILED(hr)) {
        ctl->lpVtbl->Release(ctl);
        return hr;
    }
    *lib_out = ctl;
    return S_OK;
}

static void test_interleaved_inmem_imports(ITypeLib *stdole)
{
    HMODULE oleaut = GetModuleHandleW(L"oleaut32.dll");
    PFN_OACreateTypeLib2 oa_create = (PFN_OACreateTypeLib2)GetProcAddress(oleaut, (LPCSTR)(ULONG_PTR)352);
    CHECK(oa_create != nullptr, "oleaut32 ordinal 352 (OACreateTypeLib2) exported");

    ITypeLib *own_stdole = nullptr;
    if (!stdole) {
        LoadRegTypeLib(&LIBID_StdOle_test, 2, 0, 0, &own_stdole);
        stdole = own_stdole;
    }

    ITypeInfo *idisp_ti = nullptr, *iunk_ti = nullptr;
    if (stdole) {
        stdole->lpVtbl->GetTypeInfoOfGuid(stdole, &IID_IDispatch_test, &idisp_ti);
        stdole->lpVtbl->GetTypeInfoOfGuid(stdole, &IID_IUnknown_test, &iunk_ti);
    }
    CHECK(idisp_ti != nullptr && iunk_ti != nullptr, "stdole IDispatch and IUnknown ITypeInfo loaded");
    if (!idisp_ti || !iunk_ti) {
        if (idisp_ti)
            idisp_ti->lpVtbl->Release(idisp_ti);
        if (iunk_ti)
            iunk_ti->lpVtbl->Release(iunk_ti);
        if (own_stdole)
            own_stdole->lpVtbl->Release(own_stdole);
        return;
    }

    SYSKIND sk = sizeof(void *) == 8 ? SYS_WIN64 : SYS_WIN32;
    ICreateTypeLib2 *libNull = nullptr;
    HRESULT hrNull = oa_create ? oa_create(sk, nullptr, &libNull) : E_FAIL;
    CHECK(hrNull == S_OK && libNull != nullptr, "OACreateTypeLib2(sk, NULL) creates pathless in-memory library");
    if (libNull)
        libNull->lpVtbl->Release(libNull);

    ICreateTypeLib2 *libA = nullptr, *libB = nullptr, *libC = nullptr, *libMain = nullptr;
    ITypeInfo *tiA = nullptr, *tiB = nullptr, *tiC = nullptr;
    HRESULT hrA = make_inmem_iface(&INMEM_LIB_A, L"IInMemAlpha", &INMEM_IFACE_A, iunk_ti, &libA, &tiA);
    /* libB intentionally leaves its library GUID as GUID_NULL, matching transient CLR in-memory type libraries. */
    HRESULT hrB = make_inmem_iface(nullptr, L"IInMemBeta", &INMEM_IFACE_B, iunk_ti, &libB, &tiB);
    HRESULT hrC = make_inmem_iface(&INMEM_LIB_C, L"IInMemGamma", &INMEM_IFACE_C, iunk_ti, &libC, &tiC);
    CHECK(hrA == S_OK && hrB == S_OK && hrC == S_OK, "create 3 unregistered in-memory ICreateTypeLib2 libraries");

    HRESULT hr = CreateTypeLib2(sk, L"mime_inmem_main.tlb", &libMain);
    CHECK(hr == S_OK && libMain != nullptr, "CreateTypeLib2 creates in-memory main library");

    if (SUCCEEDED(hr) && libMain && tiA && tiB && tiC) {
        ICreateTypeInfo *cti = nullptr;
        hr = libMain->lpVtbl->CreateTypeInfo(libMain, L"IMainDualConnector", TKIND_INTERFACE, &cti);
        CHECK(hr == S_OK && cti != nullptr, "CreateTypeInfo(IMainDualConnector)");
        if (SUCCEEDED(hr) && cti) {
            cti->lpVtbl->SetGuid(cti, &INMEM_MAIN_IFACE);

            /* 1) Import #0 (stdole::IDispatch) and immediately call AddImplType -> TlResolveHref(0),
             * which previously froze ImportedLibs at 1 slot in the bump arena. */
            HREFTYPE href_disp = 0;
            hr = cti->lpVtbl->AddRefTypeInfo(cti, idisp_ti, &href_disp);
            CHECK(hr == S_OK, "AddRefTypeInfo #0 (stdole::IDispatch)");
            hr = cti->lpVtbl->AddImplType(cti, 0, href_disp);
            CHECK(hr == S_OK, "AddImplType(0, stdole::IDispatch) triggers initial import_lib");
            cti->lpVtbl->SetTypeFlags(cti, TYPEFLAG_FDUAL | TYPEFLAG_FDISPATCHABLE);

            /* 2) Subsequent AddRefTypeInfo calls grow ImportCount to 2, 3, 4 with unregistered in-memory libs! */
            HREFTYPE href_a = 0, href_b = 0, href_c = 0;
            HRESULT hr1 = cti->lpVtbl->AddRefTypeInfo(cti, tiA, &href_a);
            HRESULT hr2 = cti->lpVtbl->AddRefTypeInfo(cti, tiB, &href_b);
            HRESULT hr3 = cti->lpVtbl->AddRefTypeInfo(cti, tiC, &href_c);
            CHECK(hr1 == S_OK && hr2 == S_OK && hr3 == S_OK, "AddRefTypeInfo #1..#3 for unregistered in-memory libs");

            TYPEDESC ptr_a = {}, ptr_b = {}, ptr_c = {};
            TYPEDESC ref_a = {}, ref_b = {}, ref_c = {};
            ref_a.vt = VT_USERDEFINED;
            ref_a.hreftype = href_a;
            ref_b.vt = VT_USERDEFINED;
            ref_b.hreftype = href_b;
            ref_c.vt = VT_USERDEFINED;
            ref_c.hreftype = href_c;
            ptr_a.vt = VT_PTR;
            ptr_a.lptdesc = &ref_a;
            ptr_b.vt = VT_PTR;
            ptr_b.lptdesc = &ref_b;
            ptr_c.vt = VT_PTR;
            ptr_c.lptdesc = &ref_c;

            ELEMDESC params[2] = {};
            params[0].tdesc = ptr_a;
            params[0].paramdesc.wParamFlags = PARAMFLAG_FIN;
            params[1].tdesc = ptr_b;
            params[1].paramdesc.wParamFlags = PARAMFLAG_FIN;

            FUNCDESC fd = {};
            fd.memid = 1;
            fd.funckind = FUNC_PUREVIRTUAL;
            fd.invkind = INVOKE_FUNC;
            fd.callconv = CC_STDCALL;
            fd.cParams = 2;
            fd.lprgelemdescParam = params;
            fd.elemdescFunc.tdesc = ptr_c;
            hr = cti->lpVtbl->AddFuncDesc(cti, 0, &fd);
            CHECK(hr == S_OK, "AddFuncDesc referencing unregistered in-memory HREFTYPEs");
            LPOLESTR names[3] = {L"ConnectPrint", L"alpha", L"beta"};
            cti->lpVtbl->SetFuncAndParamNames(cti, 0, names, 3);
            hr = cti->lpVtbl->LayOut(cti);
            CHECK(hr == S_OK, "LayOut succeeds without TlResolveHref OOB crash");

            ITypeInfo *main_ti = nullptr;
            hr = cti->lpVtbl->QueryInterface(cti, &IID_ITypeInfo, (void **)&main_ti);
            CHECK(hr == S_OK && main_ti != nullptr, "QueryInterface(IID_ITypeInfo) on dual interface");
            if (main_ti) {
                TYPEATTR *ta = nullptr;
                hr = main_ti->lpVtbl->GetTypeAttr(main_ti, &ta);
                UINT func_idx = (SUCCEEDED(hr) && ta && ta->cFuncs > 0) ? (UINT)(ta->cFuncs - 1) : 0;
                if (ta)
                    main_ti->lpVtbl->ReleaseTypeAttr(main_ti, ta);

                FUNCDESC *got_fd = nullptr;
                hr = main_ti->lpVtbl->GetFuncDesc(main_ti, func_idx, &got_fd);
                CHECK(hr == S_OK && got_fd != nullptr && got_fd->memid == 1 && got_fd->cParams == 2,
                      "GetFuncDesc(ConnectPrint) on synthesized dual interface");
                if (got_fd && got_fd->cParams == 2 && got_fd->lprgelemdescParam[0].tdesc.vt == VT_PTR &&
                    got_fd->lprgelemdescParam[0].tdesc.lptdesc && got_fd->lprgelemdescParam[1].tdesc.vt == VT_PTR &&
                    got_fd->lprgelemdescParam[1].tdesc.lptdesc && got_fd->elemdescFunc.tdesc.vt == VT_PTR &&
                    got_fd->elemdescFunc.tdesc.lptdesc) {
                    /* Resolve all three imported HREFTYPEs through GetRefTypeInfo! */
                    HREFTYPE r_a = got_fd->lprgelemdescParam[0].tdesc.lptdesc->hreftype;
                    HREFTYPE r_b = got_fd->lprgelemdescParam[1].tdesc.lptdesc->hreftype;
                    HREFTYPE r_c = got_fd->elemdescFunc.tdesc.lptdesc->hreftype;
                    ITypeInfo *res_a = nullptr, *res_b = nullptr, *res_c = nullptr;
                    HRESULT ra = main_ti->lpVtbl->GetRefTypeInfo(main_ti, r_a, &res_a);
                    HRESULT rb = main_ti->lpVtbl->GetRefTypeInfo(main_ti, r_b, &res_b);
                    HRESULT rc = main_ti->lpVtbl->GetRefTypeInfo(main_ti, r_c, &res_c);
                    CHECK(ra == S_OK && res_a != nullptr, "GetRefTypeInfo resolves unregistered in-memory libA");
                    CHECK(rb == S_OK && res_b != nullptr, "GetRefTypeInfo resolves GUID_NULL in-memory libB");
                    CHECK(rc == S_OK && res_c != nullptr, "GetRefTypeInfo resolves unregistered in-memory libC");
                    if (res_a)
                        res_a->lpVtbl->Release(res_a);
                    if (res_b)
                        res_b->lpVtbl->Release(res_b);
                    if (res_c)
                        res_c->lpVtbl->Release(res_c);
                }
                if (got_fd)
                    main_ti->lpVtbl->ReleaseFuncDesc(main_ti, got_fd);

                /* Also create a coclass implementing main_ti and tiA/tiB after ImportedLibs[0] was allocated. */
                ICreateTypeInfo *co_cti = nullptr;
                if (SUCCEEDED(libMain->lpVtbl->CreateTypeInfo(libMain, L"MainConnectorClass", TKIND_COCLASS, &co_cti)) &&
                    co_cti) {
                    HREFTYPE ch0 = 0, ch1 = 0, ch2 = 0;
                    co_cti->lpVtbl->AddRefTypeInfo(co_cti, main_ti, &ch0);
                    co_cti->lpVtbl->AddImplType(co_cti, 0, ch0);
                    co_cti->lpVtbl->AddRefTypeInfo(co_cti, tiA, &ch1);
                    HRESULT co_hr1 = co_cti->lpVtbl->AddImplType(co_cti, 1, ch1);
                    co_cti->lpVtbl->AddRefTypeInfo(co_cti, tiB, &ch2);
                    HRESULT co_hr2 = co_cti->lpVtbl->AddImplType(co_cti, 2, ch2);
                    CHECK(co_hr1 == S_OK && co_hr2 == S_OK,
                          "coclass AddImplType across grown ImportedLibs succeeds without OOB");
                    co_cti->lpVtbl->Release(co_cti);
                }

                main_ti->lpVtbl->Release(main_ti);
            }
            cti->lpVtbl->Release(cti);
        }
    }

    if (tiA)
        tiA->lpVtbl->Release(tiA);
    if (tiB)
        tiB->lpVtbl->Release(tiB);
    if (tiC)
        tiC->lpVtbl->Release(tiC);
    if (libMain)
        libMain->lpVtbl->Release(libMain);
    if (libA)
        libA->lpVtbl->Release(libA);
    if (libB)
        libB->lpVtbl->Release(libB);
    if (libC)
        libC->lpVtbl->Release(libC);
    idisp_ti->lpVtbl->Release(idisp_ti);
    iunk_ti->lpVtbl->Release(iunk_ti);
    if (own_stdole)
        own_stdole->lpVtbl->Release(own_stdole);
}

static WCHAR *wstr_append(WCHAR *dst, const WCHAR *src)
{
    WCHAR *p = dst;
    while (*p)
        p++;
    while ((*p++ = *src++) != 0)
        ;
    return dst;
}

static HRESULT save_tiny_tlb(const WCHAR *path, const GUID *lib_guid, WCHAR *lib_name, const GUID *ti_guid,
                             WCHAR *ti_name)
{
    SYSKIND sk = sizeof(void *) == 8 ? SYS_WIN64 : SYS_WIN32;
    ICreateTypeLib2 *ctl = nullptr;
    HRESULT hr = CreateTypeLib2(sk, path, &ctl);
    if (FAILED(hr))
        return hr;
    ctl->lpVtbl->SetGuid(ctl, lib_guid);
    ctl->lpVtbl->SetName(ctl, lib_name);
    ctl->lpVtbl->SetVersion(ctl, 1, 0);
    ICreateTypeInfo *cti = nullptr;
    hr = ctl->lpVtbl->CreateTypeInfo(ctl, ti_name, TKIND_DISPATCH, &cti);
    if (SUCCEEDED(hr) && cti) {
        cti->lpVtbl->SetGuid(cti, ti_guid);
        cti->lpVtbl->LayOut(cti);
        cti->lpVtbl->Release(cti);
        hr = ctl->lpVtbl->SaveAllChanges(ctl);
    }
    ctl->lpVtbl->Release(ctl);
    return hr;
}

static BYTE *read_whole_file(const WCHAR *path, DWORD *out_size)
{
    *out_size = 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return nullptr;
    DWORD sz = GetFileSize(f, nullptr);
    BYTE *buf = HeapAlloc(GetProcessHeap(), 0, sz);
    DWORD got = 0;
    if (buf && (!ReadFile(f, buf, sz, &got, nullptr) || got != sz)) {
        HeapFree(GetProcessHeap(), 0, buf);
        buf = nullptr;
    }
    CloseHandle(f);
    if (buf)
        *out_size = sz;
    return buf;
}

static void test_multi_resource_pe_cache(void)
{
    static const GUID RES1_LIB = {0xD4E5F630, 0x7788, 0x49AA, {0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11, 0x22}};
    static const GUID RES1_TI = {0xD4E5F631, 0x7788, 0x49AA, {0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11, 0x22}};
    static const GUID RES3_LIB = {0xD4E5F632, 0x7788, 0x49AA, {0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11, 0x22}};
    static const GUID RES3_TI = {0xD4E5F633, 0x7788, 0x49AA, {0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11, 0x22}};

    WCHAR tmp[MAX_PATH], tlb1[MAX_PATH], tlb3[MAX_PATH], pe_path[MAX_PATH], pe_res3[MAX_PATH], self_exe[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    GetModuleFileNameW(nullptr, self_exe, MAX_PATH);
    tlb1[0] = tlb3[0] = pe_path[0] = pe_res3[0] = 0;
    wstr_append(wstr_append(tlb1, tmp), L"mime_res1.tlb");
    wstr_append(wstr_append(tlb3, tmp), L"mime_res3.tlb");
    wstr_append(wstr_append(pe_path, tmp), L"mime_multitlb.dll");
    wstr_append(wstr_append(pe_res3, pe_path), L"\\3");

    HRESULT h1 = save_tiny_tlb(tlb1, &RES1_LIB, L"ResOneLib", &RES1_TI, L"IResOne");
    HRESULT h3 = save_tiny_tlb(tlb3, &RES3_LIB, L"ResThreeLib", &RES3_TI, L"IResThree");
    DWORD sz1 = 0, sz3 = 0;
    BYTE *b1 = read_whole_file(tlb1, &sz1);
    BYTE *b3 = read_whole_file(tlb3, &sz3);
    BOOL copied = CopyFileW(self_exe, pe_path, FALSE);
    BOOL updated = FALSE;
    if (copied && b1 && b3) {
        HANDLE u = BeginUpdateResourceW(pe_path, TRUE);
        if (u) {
            BOOL ok1 = UpdateResourceW(u, L"TYPELIB", (LPCWSTR)(ULONG_PTR)1, 0x0409, b1, sz1);
            BOOL ok3 = UpdateResourceW(u, L"TYPELIB", (LPCWSTR)(ULONG_PTR)3, 0x0409, b3, sz3);
            updated = EndUpdateResourceW(u, FALSE) && ok1 && ok3;
        }
    }
    CHECK(SUCCEEDED(h1) && SUCCEEDED(h3) && updated, "embed TYPELIB #1 and TYPELIB #3 into PE image");

    if (updated) {
        ITypeLib *loaded1 = nullptr, *loaded3 = nullptr;
        HRESULT lr1 = LoadTypeLibEx(pe_path, REGKIND_NONE, &loaded1);
        HRESULT lr3 = LoadTypeLibEx(pe_res3, REGKIND_NONE, &loaded3);
        CHECK(lr1 == S_OK && lr3 == S_OK && loaded1 != nullptr && loaded3 != nullptr && loaded1 != loaded3,
              "LoadTypeLibEx(dll) and LoadTypeLibEx(dll\\3) cache distinct TYPELIB resources");
        if (loaded1 && loaded3) {
            ITypeInfo *ti1 = nullptr, *ti3 = nullptr, *wrong = nullptr;
            HRESULT g1 = loaded1->lpVtbl->GetTypeInfoOfGuid(loaded1, &RES1_TI, &ti1);
            HRESULT g3 = loaded3->lpVtbl->GetTypeInfoOfGuid(loaded3, &RES3_TI, &ti3);
            HRESULT gw = loaded1->lpVtbl->GetTypeInfoOfGuid(loaded1, &RES3_TI, &wrong);
            CHECK(g1 == S_OK && ti1 != nullptr && g3 == S_OK && ti3 != nullptr && gw == TYPE_E_ELEMENTNOTFOUND,
                  "dll\\3 resolves TYPELIB #3 GUID without colliding with cached TYPELIB #1");
            if (ti1)
                ti1->lpVtbl->Release(ti1);
            if (ti3)
                ti3->lpVtbl->Release(ti3);
            if (wrong)
                wrong->lpVtbl->Release(wrong);
        }
        if (loaded1)
            loaded1->lpVtbl->Release(loaded1);
        if (loaded3)
            loaded3->lpVtbl->Release(loaded3);
    }

    if (b1)
        HeapFree(GetProcessHeap(), 0, b1);
    if (b3)
        HeapFree(GetProcessHeap(), 0, b3);
    DeleteFileW(tlb1);
    DeleteFileW(tlb3);
    DeleteFileW(pe_path);
}

void mainCRTStartup(void)
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ITypeLib *stdole = nullptr;
    test_wildcard_registry_lookup(&stdole);
    test_interleaved_inmem_imports(stdole);
    test_multi_resource_pe_cache();
    if (stdole)
        stdole->lpVtbl->Release(stdole);
    CoUninitialize();
    out(failures ? "TYPELIB WILDCARD IMPORT REGRESSION FAIL\r\n" : "TYPELIB WILDCARD IMPORT REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
