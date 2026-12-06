/*
 * Contract test for 9B 555fe9da:
 * Full IID / DISPID / invkind / parameter count / optional & default flags /
 * architecture-accurate vtable offset (oVft) snapshot across shell32.dll,
 * oleacc.dll, and explorerframe.dll type libraries, plus live IDispatch::Invoke.
 */
#include <mime/win32/objbase.h>
#include <mime/win32/oleauto.h>
#include <mime/win32/shldisp.h>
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

typedef struct FUNC_EXPECT {
    const WCHAR *Name;
    DISPID Id;
    INVOKEKIND Kind;
    SHORT Params;
    SHORT ParamsOpt;
    SHORT VftSlot; /* expected vtable slot index (oVft == VftSlot * sizeof(void*)) */
    BOOL HasDefault;
} FUNC_EXPECT;

static BOOL check_interface_funcs(ITypeLib *lib, const GUID *iid, const char *iface_label,
                                  const FUNC_EXPECT *specs, unsigned spec_count)
{
    ITypeInfo *ti = nullptr;
    HRESULT hr = lib->lpVtbl->GetTypeInfoOfGuid(lib, iid, &ti);
    check(hr == S_OK && ti, iface_label);
    if (!ti)
        return FALSE;
    TYPEATTR *ta = nullptr;
    check(ti->lpVtbl->GetTypeAttr(ti, &ta) == S_OK && ta, "GetTypeAttr succeeds");
    if (!ta) {
        ti->lpVtbl->Release(ti);
        return FALSE;
    }
    check(IsEqualGUID(&ta->guid, iid), "TYPEATTR guid matches expected IID");
    check(ta->typekind == TKIND_DISPATCH || ta->typekind == TKIND_INTERFACE, "TYPEATTR is interface/dispatch");
    check(ta->cFuncs > 0, "interface has non-zero cFuncs");

    for (unsigned s = 0; s < spec_count; s++) {
        BOOL found = FALSE;
        for (UINT k = 0; k < ta->cFuncs; k++) {
            FUNCDESC *fd = nullptr;
            if (FAILED(ti->lpVtbl->GetFuncDesc(ti, k, &fd)) || !fd)
                continue;
            BSTR bname = nullptr;
            UINT got = 0;
            ti->lpVtbl->GetNames(ti, fd->memid, &bname, 1, &got);
            BOOL name_ok = bname && !_wcsicmp(bname, specs[s].Name);
            BOOL kind_ok = (fd->invkind == specs[s].Kind);
            if (name_ok && kind_ok) {
                found = TRUE;
                BOOL id_ok = (fd->memid == specs[s].Id);
                BOOL p_ok = (fd->cParams == specs[s].Params);
                SHORT fopt_cnt = 0;
                BOOL has_def = FALSE;
                for (SHORT pi = 0; pi < fd->cParams; pi++) {
                    USHORT pf = fd->lprgelemdescParam[pi].paramdesc.wParamFlags;
                    if (pf & PARAMFLAG_FOPT)
                        fopt_cnt++;
                    if (pf & PARAMFLAG_FHASDEFAULT)
                        has_def = TRUE;
                }
                BOOL opt_ok = (fd->cParamsOpt == specs[s].ParamsOpt || fopt_cnt == specs[s].ParamsOpt);
                SHORT want_vft = (SHORT)(specs[s].VftSlot * (SHORT)sizeof(void *));
                BOOL vft_ok = (fd->oVft == want_vft);
                BOOL def_ok = (!specs[s].HasDefault || has_def);
                char msg[160];
                wsprintfA(msg, "%s::%ls id=%ld(want %ld) params=%d/opt=%d(fopt=%d,want %d) oVft=%d(want %d) def=%d",
                          iface_label, specs[s].Name, (long)fd->memid, (long)specs[s].Id,
                          (int)fd->cParams, (int)fd->cParamsOpt, (int)fopt_cnt, (int)specs[s].ParamsOpt,
                          (int)fd->oVft, (int)want_vft, (int)has_def);
                check(id_ok && p_ok && opt_ok && vft_ok && def_ok, msg);
            }
            if (bname)
                SysFreeString(bname);
            ti->lpVtbl->ReleaseFuncDesc(ti, fd);
            if (found)
                break;
        }
        if (!found) {
            char msg[160];
            wsprintfA(msg, "%s::%ls missing in typelib", iface_label, specs[s].Name);
            check(FALSE, msg);
        }
    }

    ti->lpVtbl->ReleaseTypeAttr(ti, ta);
    ti->lpVtbl->Release(ti);
    return TRUE;
}

static void audit_lib_invariants(ITypeLib *lib, const GUID *want_libid, WORD want_maj, WORD want_min,
                                 UINT min_types, const char *label)
{
    TLIBATTR *la = nullptr;
    check(lib->lpVtbl->GetLibAttr(lib, &la) == S_OK && la, label);
    if (la) {
        check(IsEqualGUID(&la->guid, want_libid), "LIBID matches expected GUID");
        check(la->wMajorVerNum == want_maj && la->wMinorVerNum == want_min, "TypeLib version matches");
#ifdef _WIN64
        check(la->syskind == SYS_WIN64 || la->syskind == SYS_WIN32, "TypeLib syskind valid on x64");
#else
        check(la->syskind == SYS_WIN32, "TypeLib syskind is SYS_WIN32 on x86");
#endif
        lib->lpVtbl->ReleaseTLibAttr(lib, la);
    }
    UINT cnt = lib->lpVtbl->GetTypeInfoCount(lib);
    check(cnt >= min_types, "TypeLib exposes expected TypeInfo count");
    /* Verify every function descriptor across every TypeInfo has pointer-aligned oVft */
    BOOL all_aligned = TRUE;
    for (UINT i = 0; i < cnt; i++) {
        ITypeInfo *ti = nullptr;
        if (FAILED(lib->lpVtbl->GetTypeInfo(lib, i, &ti)) || !ti) {
            all_aligned = FALSE;
            continue;
        }
        TYPEATTR *ta = nullptr;
        if (SUCCEEDED(ti->lpVtbl->GetTypeAttr(ti, &ta)) && ta) {
            for (UINT k = 0; k < ta->cFuncs; k++) {
                FUNCDESC *fd = nullptr;
                if (SUCCEEDED(ti->lpVtbl->GetFuncDesc(ti, k, &fd)) && fd) {
                    if (fd->oVft % (SHORT)sizeof(void *) != 0)
                        all_aligned = FALSE;
                    ti->lpVtbl->ReleaseFuncDesc(ti, fd);
                }
            }
            ti->lpVtbl->ReleaseTypeAttr(ti, ta);
        }
        ti->lpVtbl->Release(ti);
    }
    check(all_aligned, "all FUNCDESC oVft entries are pointer-size aligned");
}

void mainCRTStartup(void)
{
    check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED) == S_OK, "CoInitializeEx STA");

    /* 1. shell32.dll TypeLib */
    ITypeLib *sh = nullptr;
    check(LoadTypeLibEx(L"shell32.dll", REGKIND_NONE, &sh) == S_OK && sh, "LoadTypeLibEx(shell32.dll)");
    if (sh) {
        audit_lib_invariants(sh, &LIBID_Shell32, 1, 0, 5, "shell32 TLIBATTR");
        static const FUNC_EXPECT sfvd[] = {
            {L"Application", 0x60020000, INVOKE_PROPERTYGET, 0, 0, 7, FALSE},
            {L"Parent",      0x60020001, INVOKE_PROPERTYGET, 0, 0, 8, FALSE},
            {L"Folder",      0x60020002, INVOKE_PROPERTYGET, 0, 0, 9, FALSE},
            {L"SelectedItems", 0x60020003, INVOKE_FUNC, 0, 0, 10, FALSE},
            {L"FocusedItem", 0x60020004, INVOKE_PROPERTYGET, 0, 0, 11, FALSE},
            {L"SelectItem",  0x60020005, INVOKE_FUNC, 2, 0, 12, FALSE},
            {L"PopupItemMenu", 0x60020006, INVOKE_FUNC, 3, 2, 13, FALSE},
            {L"Script",      0x60020007, INVOKE_PROPERTYGET, 0, 0, 14, FALSE},
            {L"ViewOptions", 0x60020008, INVOKE_PROPERTYGET, 0, 0, 15, FALSE},
        };
        check_interface_funcs(sh, &IID_IShellFolderViewDual, "IShellFolderViewDual", sfvd,
                              sizeof(sfvd) / sizeof(sfvd[0]));

        static const FUNC_EXPECT folder_f[] = {
            {L"Title",       0,          INVOKE_PROPERTYGET, 0, 0, 7, FALSE},
            {L"Application", 0x60020001, INVOKE_PROPERTYGET, 0, 0, 8, FALSE},
            {L"Parent",      0x60020002, INVOKE_PROPERTYGET, 0, 0, 9, FALSE},
            {L"ParentFolder",0x60020003, INVOKE_PROPERTYGET, 0, 0, 10, FALSE},
            {L"Items",       0x60020004, INVOKE_FUNC,        0, 0, 11, FALSE},
            {L"ParseName",   0x60020005, INVOKE_FUNC,        1, 0, 12, FALSE},
        };
        check_interface_funcs(sh, &IID_Folder, "Folder", folder_f, sizeof(folder_f) / sizeof(folder_f[0]));

        static const FUNC_EXPECT sd2[] = {
            {L"Application", 0x60020000, INVOKE_PROPERTYGET, 0, 0, 7, FALSE},
            {L"Parent",      0x60020001, INVOKE_PROPERTYGET, 0, 0, 8, FALSE},
            {L"NameSpace",   0x60020002, INVOKE_FUNC,        1, 0, 9, FALSE},
            {L"BrowseForFolder", 0x60020003, INVOKE_FUNC,    4, 1, 10, FALSE},
            {L"Windows",     0x60020004, INVOKE_FUNC,        0, 0, 11, FALSE},
            {L"ShellExecute",0x60030001, INVOKE_FUNC,        5, 4, 31, FALSE},
        };
        check_interface_funcs(sh, &IID_IShellDispatch2, "IShellDispatch2", sd2, sizeof(sd2) / sizeof(sd2[0]));
        sh->lpVtbl->Release(sh);
    }

    /* 2. oleacc.dll TypeLib (IAccessible) */
    static const GUID LIBID_Accessibility = {
        0x1EA4DBF0, 0x3C3B, 0x11CF, {0x81, 0x0C, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
    static const GUID IID_IAccessible = {
        0x618736E0, 0x3C3D, 0x11CF, {0x81, 0x0C, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
    ITypeLib *acc = nullptr;
    check(LoadTypeLibEx(L"oleacc.dll", REGKIND_NONE, &acc) == S_OK && acc, "LoadTypeLibEx(oleacc.dll)");
    if (acc) {
        audit_lib_invariants(acc, &LIBID_Accessibility, 1, 1, 1, "oleacc TLIBATTR");
        static const FUNC_EXPECT iacc[] = {
            {L"accParent",     -5000, INVOKE_PROPERTYGET, 0, 0, 7,  FALSE},
            {L"accChildCount", -5001, INVOKE_PROPERTYGET, 0, 0, 8,  FALSE},
            {L"accChild",      -5002, INVOKE_PROPERTYGET, 1, 0, 9,  FALSE},
            {L"accName",       -5003, INVOKE_PROPERTYGET, 1, 1, 10, FALSE},
            {L"accValue",      -5004, INVOKE_PROPERTYGET, 1, 1, 11, FALSE},
            {L"accRole",       -5006, INVOKE_PROPERTYGET, 1, 1, 13, FALSE},
            {L"accState",      -5007, INVOKE_PROPERTYGET, 1, 1, 14, FALSE},
            {L"accLocation",   -5015, INVOKE_FUNC,        5, 1, 22, FALSE},
            {L"accHitTest",    -5017, INVOKE_FUNC,        2, 0, 24, FALSE},
            {L"accDoDefaultAction", -5018, INVOKE_FUNC,   1, 1, 25, FALSE},
        };
        check_interface_funcs(acc, &IID_IAccessible, "IAccessible", iacc, sizeof(iacc) / sizeof(iacc[0]));
        acc->lpVtbl->Release(acc);
    }

    /* 3. explorerframe.dll TypeLib (IShellWindows) */
    ITypeLib *ef = nullptr;
    check(LoadTypeLibEx(L"explorerframe.dll", REGKIND_NONE, &ef) == S_OK && ef, "LoadTypeLibEx(explorerframe.dll)");
    if (ef) {
        audit_lib_invariants(ef, &LIBID_SHDocVw, 1, 1, 1, "explorerframe TLIBATTR");
        static const FUNC_EXPECT sw[] = {
            {L"Count",        0x60020000, INVOKE_PROPERTYGET, 0, 0, 7,  FALSE},
            {L"Item",         0,          INVOKE_FUNC,        1, 1, 8,  FALSE},
            {L"_NewEnum",     -4,         INVOKE_FUNC,        0, 0, 9,  FALSE},
            {L"Register",     0x60020003, INVOKE_FUNC,        4, 0, 10, FALSE},
            {L"Revoke",       0x60020005, INVOKE_FUNC,        1, 0, 12, FALSE},
            {L"FindWindowSW", 0x60020008, INVOKE_FUNC,        5, 0, 15, FALSE},
        };
        check_interface_funcs(ef, &IID_IShellWindows, "IShellWindows", sw, sizeof(sw) / sizeof(sw[0]));
        ef->lpVtbl->Release(ef);
    }

    /* 4. Live IDispatch::GetIDsOfNames + Invoke on Shell.Application -> NameSpace(0) -> Title */
    IDispatch *shell = nullptr;
    check(CoCreateInstance(&CLSID_Shell, nullptr, CLSCTX_INPROC_SERVER, &IID_IDispatch, (void **)&shell) == S_OK && shell,
          "activate Shell.Application via IDispatch");
    if (shell) {
        LPOLESTR nm = L"NameSpace";
        DISPID id = DISPID_UNKNOWN;
        check(shell->lpVtbl->GetIDsOfNames(shell, &IID_NULL, &nm, 1, 0, &id) == S_OK && id == 0x60020002,
              "Shell.Application NameSpace DISPID matches typelib");
        VARIANT arg, out;
        VariantInit(&arg);
        VariantInit(&out);
        arg.vt = VT_I4;
        arg.lVal = 0; /* CSIDL_DESKTOP */
        DISPPARAMS dp = {&arg, nullptr, 1, 0};
        check(shell->lpVtbl->Invoke(shell, id, &IID_NULL, 0, DISPATCH_METHOD, &dp, &out, nullptr, nullptr) == S_OK &&
                  out.vt == VT_DISPATCH && out.pdispVal,
              "Shell.Application Invoke(NameSpace(0)) returns Folder IDispatch");
        if (out.vt == VT_DISPATCH && out.pdispVal) {
            LPOLESTR tnm = L"Title";
            DISPID tid = DISPID_UNKNOWN;
            check(out.pdispVal->lpVtbl->GetIDsOfNames(out.pdispVal, &IID_NULL, &tnm, 1, 0, &tid) == S_OK && tid == 0,
                  "Folder Title DISPID == 0");
            DISPPARAMS dp0 = {nullptr, nullptr, 0, 0};
            VARIANT tout;
            VariantInit(&tout);
            check(out.pdispVal->lpVtbl->Invoke(out.pdispVal, tid, &IID_NULL, 0, DISPATCH_PROPERTYGET, &dp0, &tout,
                                               nullptr, nullptr) == S_OK &&
                      tout.vt == VT_BSTR && tout.bstrVal && tout.bstrVal[0],
                  "Folder Invoke(Title) returns non-empty BSTR");
            VariantClear(&tout);
        }
        VariantClear(&out);
        shell->lpVtbl->Release(shell);
    }

    CoUninitialize();
    check(!failures, "BATCH9B TYPELIB SNAPSHOT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
