/*
 * Verify child creation WM_SHOWWINDOW delivery, CCS_NOPARENTALIGN toolbar autosize,
 * UI language consistency with configured locale, GlobalFree invalid-handle rejection,
 * and ActiveX host-object CreateDispTypeInfo TKIND_INTERFACE inspection.
 */
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/winnls.h>
#include <mime/win32/commctrl.h>
#include <mime/win32/ole2.h>
#include <mime/win32/oleauto.h>

#ifndef MUI_LANGUAGE_NAME
#define MUI_LANGUAGE_NAME 0x8
#endif

static unsigned failures;
static unsigned create_seq, create_at, show_at, show_count;
static WPARAM last_show_wp;
static LPARAM last_show_lp;

static void check(BOOL ok, const char *s)
{
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &w, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, nullptr);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &w, nullptr);
    if (!ok)
        failures++;
}

static LRESULT CALLBACK child_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_CREATE) {
        create_at = ++create_seq;
    } else if (msg == WM_SHOWWINDOW) {
        show_at = ++create_seq;
        show_count++;
        last_show_wp = wp;
        last_show_lp = lp;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void test_child_showwindow(HINSTANCE mod)
{
    WNDCLASSW host_cls = {.lpfnWndProc = DefWindowProcW, .hInstance = mod, .lpszClassName = L"PaneHost"};
    WNDCLASSW child_cls = {.lpfnWndProc = child_proc, .hInstance = mod, .lpszClassName = L"PaneChild"};
    RegisterClassW(&host_cls);
    RegisterClassW(&child_cls);

    /* Even when parent frame is created hidden, WS_CHILD | WS_VISIBLE child receives WM_SHOWWINDOW(TRUE, 0). */
    HWND hidden_frame = CreateWindowExW(0, L"PaneHost", L"HiddenFrame", WS_OVERLAPPEDWINDOW,
                                        40, 40, 320, 240, nullptr, nullptr, mod, nullptr);
    create_seq = create_at = show_at = show_count = 0;
    last_show_wp = 0;
    last_show_lp = -1;
    HWND child = CreateWindowExW(0, L"PaneChild", L"Tree", WS_CHILD | WS_VISIBLE,
                                 0, 0, 200, 160, hidden_frame, (HMENU)(UINT_PTR)101, mod, nullptr);
    check(child != nullptr && create_at == 1 && show_at == 2 && show_count == 1 &&
              last_show_wp == TRUE && last_show_lp == 0,
          "WS_CHILD | WS_VISIBLE delivers WM_SHOWWINDOW(TRUE, 0) after WM_CREATE");

    /* Showing the ancestor frame later does not synthesize a duplicate WM_SHOWWINDOW on an already WS_VISIBLE child. */
    ShowWindow(hidden_frame, SW_SHOWNORMAL);
    check(show_count == 1 && IsWindowVisible(child),
          "ancestor ShowWindow makes child visible without duplicate WM_SHOWWINDOW");

    /* Calling ShowWindow(SW_SHOW) directly on an already WS_VISIBLE child is also a no-op for WM_SHOWWINDOW. */
    ShowWindow(child, SW_SHOW);
    check(show_count == 1, "redundant ShowWindow(SW_SHOW) does not re-send WM_SHOWWINDOW");

    DestroyWindow(hidden_frame);
    UnregisterClassW(L"PaneChild", mod);
    UnregisterClassW(L"PaneHost", mod);
}

static void test_toolbar_noparentalign(HINSTANCE mod)
{
    INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_BAR_CLASSES};
    InitCommonControlsEx(&icc);

    WNDCLASSW host_cls = {.lpfnWndProc = DefWindowProcW, .hInstance = mod, .lpszClassName = L"ToolbarHost"};
    RegisterClassW(&host_cls);
    HWND host = CreateWindowExW(0, L"ToolbarHost", L"Host", WS_OVERLAPPEDWINDOW,
                                50, 50, 300, 200, nullptr, nullptr, mod, nullptr);
    RECT hc = {};
    GetClientRect(host, &hc);

    DWORD tb_style = WS_CHILD | WS_VISIBLE | CCS_NOPARENTALIGN | CCS_NODIVIDER | TBSTYLE_FLAT | TBSTYLE_LIST;
    HWND tb = CreateWindowExW(0, TOOLBARCLASSNAMEW, L"", tb_style,
                              12, 7, 0, 0, host, (HMENU)(UINT_PTR)201, mod, nullptr);
    SendMessageW(tb, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    TBBUTTON btns[2] = {
        {.iBitmap = 0, .idCommand = 1001, .fsState = TBSTATE_ENABLED, .fsStyle = BTNS_BUTTON},
        {.iBitmap = 1, .idCommand = 1002, .fsState = TBSTATE_ENABLED, .fsStyle = BTNS_BUTTON},
    };
    SendMessageW(tb, TB_ADDBUTTONSW, 2, (LPARAM)btns);
    SendMessageW(tb, TB_SETBUTTONSIZE, 0, MAKELPARAM(23, 23));
    SendMessageW(tb, TB_AUTOSIZE, 0, 0);

    RECT wr = {}, cr = {};
    GetWindowRect(tb, &wr);
    MapWindowPoints(nullptr, host, (POINT *)&wr, 2);
    GetClientRect(tb, &cr);
    check(wr.left == 12 && wr.top == 7,
          "CCS_NOPARENTALIGN toolbar preserves initial (x, y) parent offset on TB_AUTOSIZE");
    check(cr.bottom >= 23 && (wr.right - wr.left) == (hc.right - 12),
          "CCS_NOPARENTALIGN without CCS_NORESIZE computes non-zero toolbar height and remaining width");

    /* Contrast with CCS_NORESIZE, which must keep explicit zero size untouched. */
    HWND tb_noresize = CreateWindowExW(0, TOOLBARCLASSNAMEW, L"", tb_style | CCS_NORESIZE,
                                       12, 40, 0, 0, host, (HMENU)(UINT_PTR)202, mod, nullptr);
    SendMessageW(tb_noresize, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    SendMessageW(tb_noresize, TB_ADDBUTTONSW, 2, (LPARAM)btns);
    SendMessageW(tb_noresize, TB_AUTOSIZE, 0, 0);
    RECT nr = {};
    GetClientRect(tb_noresize, &nr);
    check(nr.right == 0 && nr.bottom == 0, "CCS_NORESIZE suppresses toolbar autosizing");

    DestroyWindow(host);
    UnregisterClassW(L"ToolbarHost", mod);
}

static void test_ui_languages_and_globalfree(void)
{
    LANGID user_lang = GetUserDefaultLangID();
    LANGID user_ui = GetUserDefaultUILanguage();
    LANGID sys_ui = GetSystemDefaultUILanguage();
    check(user_ui == user_lang && sys_ui == user_lang,
          "default UI languages match configured locale LANGID");

    ULONG count = 0, size = 0;
    WCHAR buf[128] = {};
    size = 128;
    BOOL ok = GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, buf, &size);
    check(ok && count >= 1 && buf[0] != 0, "GetUserPreferredUILanguages returns primary UI language");

    LCID orig_lcid = GetThreadLocale();
    static CPINFOEXW cpi;
    cpi.CodePage = 0;
    check(SetThreadLocale(LOCALE_INVARIANT) && GetThreadLocale() == LOCALE_INVARIANT,
          "SetThreadLocale(LOCALE_INVARIANT) updates thread locale");
    check(GetCPInfoExW(CP_THREAD_ACP, 0, &cpi) && cpi.CodePage == GetACP(),
          "CP_THREAD_ACP under LOCALE_INVARIANT honors process active code page");
    static const char gbk_decal[] = "\xCC\xF9\xCD\xBC";
    WCHAR w_thread[8] = {}, w_acp[8] = {};
    int n_thread = MultiByteToWideChar(CP_THREAD_ACP, 0, gbk_decal, 4, w_thread, 8);
    int n_acp = MultiByteToWideChar(CP_ACP, 0, gbk_decal, 4, w_acp, 8);
    BOOL mb_ok = (n_thread == n_acp && n_thread > 0 && w_thread[0] == w_acp[0] && w_thread[1] == w_acp[1]);
    if (GetACP() == 936)
        mb_ok = mb_ok && n_thread == 2 && w_thread[0] == 0x8D34 && w_thread[1] == 0x56FE;
    check(mb_ok, "MultiByteToWideChar(CP_THREAD_ACP) under LOCALE_INVARIANT matches CP_ACP");
    cpi.CodePage = 0;
    check(SetThreadLocale(0x0409) && GetCPInfoExW(CP_THREAD_ACP, 0, &cpi) && cpi.CodePage == 1252,
          "CP_THREAD_ACP under explicit en-US (0x0409) resolves to 1252");
    check(SetThreadLocale(orig_lcid), "restore original thread locale");

    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, 64);
    check(hg != nullptr && GlobalFree(hg) == nullptr, "first GlobalFree on moveable HGLOBAL succeeds");
    SetLastError(0);
    HGLOBAL second = GlobalFree(hg);
    check(second == hg && GetLastError() == ERROR_INVALID_HANDLE,
          "double GlobalFree on moveable HGLOBAL fails cleanly with ERROR_INVALID_HANDLE");
}

static void test_disp_typeinfo_interface(void)
{
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    BOOL need_uninit = SUCCEEDED(hr);

    WCHAR param_name[] = L"progId";
    WCHAR method_name[] = L"Create";
    PARAMDATA params[] = {{param_name, VT_BSTR}};
    METHODDATA methods[] = {{method_name, params, 1, 7, CC_STDCALL, 1, DISPATCH_METHOD, VT_DISPATCH}};
    INTERFACEDATA iface_data = {methods, 1};
    ITypeInfo *coclass = nullptr, *iface = nullptr;
    HREFTYPE href = 0;
    hr = CreateDispTypeInfo(&iface_data, LOCALE_SYSTEM_DEFAULT, &coclass);
    if (SUCCEEDED(hr) && coclass) {
        if (SUCCEEDED(coclass->lpVtbl->GetRefTypeOfImplType(coclass, 0, &href)))
            coclass->lpVtbl->GetRefTypeInfo(coclass, href, &iface);
        coclass->lpVtbl->Release(coclass);
    }
    TYPEATTR *attr = nullptr;
    BOOL ti_ok = FALSE;
    if (iface && SUCCEEDED(iface->lpVtbl->GetTypeAttr(iface, &attr)) && attr) {
        ti_ok = (attr->typekind == TKIND_INTERFACE && attr->cFuncs == 1);
        iface->lpVtbl->ReleaseTypeAttr(iface, attr);
    }
    if (iface)
        iface->lpVtbl->Release(iface);
    check(ti_ok, "CreateDispTypeInfo exposes TKIND_INTERFACE ITypeInfo with Create method");

    if (need_uninit)
        CoUninitialize();
}

void mainCRTStartup(void)
{
    HINSTANCE mod = GetModuleHandleW(nullptr);
    test_child_showwindow(mod);
    test_toolbar_noparentalign(mod);
    test_ui_languages_and_globalfree();
    test_disp_typeinfo_interface();
    check(!failures, "UI PANE CONTROLS REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
