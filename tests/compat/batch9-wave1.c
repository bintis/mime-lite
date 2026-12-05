#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/wingdi.h>
#include <mime/nt.h>

typedef NTSTATUS(NTAPI *PFN_BUILD_HWND_LIST)(HDESK, HWND, BOOL, BOOL, ULONG, ULONG, HWND *, ULONG *);
typedef NTSTATUS(NTAPI *PFN_QUERY_SYSINFO)(SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PULONG);
typedef NTSTATUS(NTAPI *PFN_QUERY_PROCINFO)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);
typedef NTSTATUS(NTAPI *PFN_SET_PROCINFO)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG);
typedef BOOL(CALLBACK *PFN_PROPENUMEXW)(HWND, LPCWSTR, HANDLE, ULONG_PTR);
typedef int(WINAPI *PFN_ENUMPROPSEXW)(HWND, PFN_PROPENUMEXW, LPARAM);
typedef BOOL(WINAPI *PFN_ENUMTHREADWINDOWS)(DWORD, WNDENUMPROC, LPARAM);

static unsigned failures;

static void log_line(const char *prefix, const char *msg)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD w;
    WriteFile(out, prefix, (DWORD)lstrlenA(prefix), &w, nullptr);
    WriteFile(out, msg, (DWORD)lstrlenA(msg), &w, nullptr);
    WriteFile(out, "\r\n", 2, &w, nullptr);
}

static void check(BOOL ok, const char *name)
{
    if (ok) {
        log_line("PASS ", name);
    } else {
        log_line("FAIL ", name);
        failures++;
    }
}

static BOOL g_saw_nccreate_text_after_def;
static BOOL g_skip_def_nccreate;
static UINT g_changing_flags, g_changed_flags;
static BOOL g_child_activated;

static LRESULT CALLBACK test_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        if (g_skip_def_nccreate)
            return TRUE;
        LRESULT r = DefWindowProcW(hwnd, msg, wp, lp);
        WCHAR buf[64] = {};
        int len = GetWindowTextW(hwnd, buf, RTL_NUMBER_OF(buf));
        g_saw_nccreate_text_after_def = (len == 8 && !lstrcmpW(buf, L"DefTitle"));
        return r;
    }
    if (msg == WM_WINDOWPOSCHANGING && lp)
        g_changing_flags = ((WINDOWPOS *)lp)->flags;
    if (msg == WM_WINDOWPOSCHANGED && lp)
        g_changed_flags = ((WINDOWPOS *)lp)->flags;
    if (msg == WM_CHILDACTIVATE)
        g_child_activated = TRUE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static BOOL g_saw_sys_set_redraw;
static BOOL CALLBACK prop_enum_cb(HWND hwnd, LPCWSTR name, HANDLE data, ULONG_PTR param)
{
    (void)hwnd;
    (void)param;
    if (!IS_INTRESOURCE(name) && !lstrcmpiW(name, L"SysSetRedraw") && data == nullptr)
        g_saw_sys_set_redraw = TRUE;
    return TRUE;
}

static unsigned g_enum_thread_hits;
static HWND g_expected_top;
static BOOL CALLBACK enum_thread_cb(HWND hwnd, LPARAM lp)
{
    (void)lp;
    if (hwnd == g_expected_top)
        g_enum_thread_hits++;
    return TRUE;
}

static void test_window_commits(void)
{
    HMODULE win32u = LoadLibraryW(L"win32u.dll");
    PFN_BUILD_HWND_LIST build_list =
        win32u ? (PFN_BUILD_HWND_LIST)GetProcAddress(win32u, "NtUserBuildHwndList") : nullptr;
    check(build_list != nullptr, "NtUserBuildHwndList export");

    WNDCLASSW wc = {};
    wc.lpfnWndProc = test_wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"MimeBatch9Wave1Wnd";
    check(RegisterClassW(&wc) != 0, "RegisterClassW");

    /* 40e68d74: DefWindowProc WM_NCCREATE sets text; skipping DefWindowProc leaves it empty. */
    g_skip_def_nccreate = TRUE;
    HWND no_def = CreateWindowExW(0, wc.lpszClassName, L"SkippedTitle", WS_OVERLAPPEDWINDOW, 40, 40, 220, 160,
                                  nullptr, nullptr, wc.hInstance, nullptr);
    check(no_def != nullptr, "create window skipping DefWindowProc WM_NCCREATE");
    check(GetWindowTextLengthW(no_def) == 0, "skipping DefWindowProc WM_NCCREATE keeps text empty");

    g_skip_def_nccreate = FALSE;
    g_saw_nccreate_text_after_def = FALSE;
    HWND w1 = CreateWindowExW(0, wc.lpszClassName, L"DefTitle", WS_OVERLAPPEDWINDOW, 60, 60, 260, 180, nullptr,
                              nullptr, wc.hInstance, nullptr);
    check(w1 != nullptr && g_saw_nccreate_text_after_def, "DefWindowProc WM_NCCREATE sets title during WM_NCCREATE");

    HWND w2 = CreateWindowExW(0, wc.lpszClassName, L"Second", WS_OVERLAPPEDWINDOW, 100, 100, 260, 180, nullptr,
                              nullptr, wc.hInstance, nullptr);
    HWND c1 = CreateWindowExW(0, wc.lpszClassName, L"C1", WS_CHILD | WS_VISIBLE, 10, 10, 60, 40, w1, nullptr,
                              wc.hInstance, nullptr);
    HWND c2 = CreateWindowExW(0, wc.lpszClassName, L"C2", WS_CHILD | WS_VISIBLE, 80, 10, 60, 40, w1, nullptr,
                              wc.hInstance, nullptr);
    HWND gc1 = CreateWindowExW(0, wc.lpszClassName, L"GC1", WS_CHILD | WS_VISIBLE, 5, 5, 20, 20, c1, nullptr,
                               wc.hInstance, nullptr);
    check(w2 && c1 && c2 && gc1, "create sibling and child hierarchy");

    /* b0f00892: SysSetRedraw property set on show/hide. */
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    PFN_ENUMPROPSEXW enum_props_ex = user32 ? (PFN_ENUMPROPSEXW)GetProcAddress(user32, "EnumPropsExW") : nullptr;
    PFN_ENUMTHREADWINDOWS enum_thread_windows =
        user32 ? (PFN_ENUMTHREADWINDOWS)GetProcAddress(user32, "EnumThreadWindows") : nullptr;
    ShowWindow(w1, SW_SHOW);
    g_saw_sys_set_redraw = FALSE;
    if (enum_props_ex)
        enum_props_ex(w1, prop_enum_cb, 0);
    check(enum_props_ex && g_saw_sys_set_redraw, "SysSetRedraw property present after ShowWindow");

    /* 71d0c41b: SWP_SHOWWINDOW visible in WM_WINDOWPOSCHANGING on already-visible window, cleared by CHANGED. */
    g_changing_flags = 0;
    g_changed_flags = 0;
    SetWindowPos(w1, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    check((g_changing_flags & SWP_SHOWWINDOW) != 0 && (g_changed_flags & SWP_SHOWWINDOW) == 0,
          "SWP_SHOWWINDOW seen in CHANGING and cleared in CHANGED");

    /* 71d0c41b: ShowWindow activates a child when maximized. */
    g_child_activated = FALSE;
    ShowWindow(c1, SW_MAXIMIZE);
    check(g_child_activated, "ShowWindow SW_MAXIMIZE activates child");

    /* 53dd4533: SW_SHOWMINNOACTIVE keeps activation; SW_MINIMIZE moves activation. */
    ShowWindow(w2, SW_SHOW);
    SetActiveWindow(w2);
    check(GetActiveWindow() == w2, "w2 active before minimize tests");
    ShowWindow(w2, SW_SHOWMINNOACTIVE);
    check(GetActiveWindow() == w2, "SW_SHOWMINNOACTIVE preserves activation");
    ShowWindow(w2, SW_RESTORE);
    SetActiveWindow(w2);
    ShowWindow(w2, SW_MINIMIZE);
    check(GetActiveWindow() == w1, "SW_MINIMIZE moves activation to next visible window");

    /* b2fec3e0: NtUserBuildHwndList contract + EnumThreadWindows. */
    if (build_list) {
        HWND list[32];
        ULONG count = 0;
        NTSTATUS st = build_list(nullptr, (HWND)(ULONG_PTR)0xDEAD1234u, FALSE, FALSE, 0, 32, list, &count);
        check(st == (NTSTATUS)0xC0000008, "NtUserBuildHwndList rejects invalid hwnd");

        st = build_list(nullptr, nullptr, FALSE, FALSE, 0x7FFFFFFEu, 32, list, &count);
        check(st == (NTSTATUS)0xC000000D, "NtUserBuildHwndList rejects invalid thread");

        /* children=FALSE with c1 returns c1 and its following sibling c2 (and trailing sentinel 1), NOT gc1. */
        count = 0;
        st = build_list(nullptr, c1, FALSE, FALSE, 0, 32, list, &count);
        BOOL has_c1 = FALSE, has_c2 = FALSE, has_gc1 = FALSE;
        for (ULONG i = 0; i + 1 < count && i < 32; i++) {
            if (list[i] == c1) has_c1 = TRUE;
            if (list[i] == c2) has_c2 = TRUE;
            if (list[i] == gc1) has_gc1 = TRUE;
        }
        check(st == 0 && count >= 3 && list[count - 1] == (HWND)(ULONG_PTR)1 && has_c1 && has_c2 && !has_gc1,
              "NtUserBuildHwndList without children starts at window + siblings + sentinel");

        /* children=TRUE with w1 returns descendants depth-first including gc1. */
        count = 0;
        st = build_list(nullptr, w1, TRUE, FALSE, 0, 32, list, &count);
        has_c1 = has_c2 = has_gc1 = FALSE;
        for (ULONG i = 0; i + 1 < count && i < 32; i++) {
            if (list[i] == c1) has_c1 = TRUE;
            if (list[i] == c2) has_c2 = TRUE;
            if (list[i] == gc1) has_gc1 = TRUE;
        }
        check(st == 0 && count >= 4 && list[count - 1] == (HWND)(ULONG_PTR)1 && has_c1 && has_c2 && has_gc1,
              "NtUserBuildHwndList with children lists descendants depth-first");
    }
    g_expected_top = w1;
    g_enum_thread_hits = 0;
    check(enum_thread_windows && enum_thread_windows(GetCurrentThreadId(), enum_thread_cb, 0) && g_enum_thread_hits == 1,
          "EnumThreadWindows finds current thread top-level window");

    DestroyWindow(w2);
    DestroyWindow(w1);
    DestroyWindow(no_def);
    if (win32u)
        FreeLibrary(win32u);
}

static void test_gdi_stock_commits(void)
{
    /* 0d61a41c: stock objects carry 0x800000 stock bit, remain selectable and typed properly. */
    HGDIOBJ wb = GetStockObject(WHITE_BRUSH);
    HGDIOBJ bp = GetStockObject(BLACK_PEN);
    check((((ULONG_PTR)wb & 0x800000u) != 0) && GetObjectType(wb) == OBJ_BRUSH,
          "stock brush carries stock bit and reports OBJ_BRUSH");
    check((((ULONG_PTR)bp & 0x800000u) != 0) && GetObjectType(bp) == OBJ_PEN,
          "stock pen carries stock bit and reports OBJ_PEN");

    /* f6e00bd8: memory DCs share 1x1 stock bitmap that ignores draws/reads and matches 0-size CreateCompatibleBitmap. */
    HDC dc1 = CreateCompatibleDC(nullptr);
    HDC dc2 = CreateCompatibleDC(nullptr);
    HBITMAP sb1 = (HBITMAP)GetCurrentObject(dc1, OBJ_BITMAP);
    HBITMAP sb2 = (HBITMAP)GetCurrentObject(dc2, OBJ_BITMAP);
    HBITMAP zero_bm = CreateCompatibleBitmap(dc1, 0, 10);
    check(sb1 != nullptr && sb1 == sb2 && sb1 == zero_bm && (((ULONG_PTR)sb1 & 0x800000u) != 0),
          "memory DCs and 0-width CreateCompatibleBitmap share stock bitmap with stock bit");

    HGDIOBJ prev_b = SelectObject(dc1, wb);
    check(prev_b != nullptr, "SelectObject stock brush into memory DC");
    check(PatBlt(dc1, 0, 0, 1, 1, WHITENESS) != 0, "PatBlt on stock bitmap succeeds");
    check(GetPixel(dc1, 0, 0) == CLR_INVALID, "GetPixel on stock bitmap returns CLR_INVALID");

    HBITMAP real_bm = CreateCompatibleBitmap(dc1, 4, 4);
    HGDIOBJ old_bm = SelectObject(dc1, real_bm);
    check(old_bm == sb1, "SelectObject real bitmap returns shared stock bitmap");
    check(PatBlt(dc1, 0, 0, 4, 4, WHITENESS) != 0 && GetPixel(dc1, 0, 0) == RGB(255, 255, 255),
          "real bitmap draws and reads normally");
    check(SelectObject(dc1, sb1) == real_bm, "re-selecting shared stock bitmap succeeds");
    DeleteObject(real_bm);
    DeleteDC(dc2);
    DeleteDC(dc1);
}

static void test_ntos_commits(void)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    PFN_QUERY_SYSINFO qsi = (PFN_QUERY_SYSINFO)GetProcAddress(ntdll, "NtQuerySystemInformation");
    PFN_QUERY_PROCINFO qpi = (PFN_QUERY_PROCINFO)GetProcAddress(ntdll, "NtQueryInformationProcess");
    PFN_SET_PROCINFO spi = (PFN_SET_PROCINFO)GetProcAddress(ntdll, "NtSetInformationProcess");
    check(qsi && qpi && spi, "ntdll query/set exports");

    /* d376fe74: ProcessDebugFlags query & set. */
    ULONG flags = 99;
    ULONG ret = 0;
    NTSTATUS st = qpi(GetCurrentProcess(), ProcessDebugFlags, &flags, sizeof(flags), &ret);
    check(st == 0 && flags == 1, "ProcessDebugFlags defaults to 1");
    ULONG bad = 2;
    st = spi(GetCurrentProcess(), ProcessDebugFlags, &bad, sizeof(bad));
    check(st == (NTSTATUS)0xC000000D, "ProcessDebugFlags rejects unknown bits");
    ULONG zero = 0;
    st = spi(GetCurrentProcess(), ProcessDebugFlags, &zero, sizeof(zero));
    check(st == 0, "ProcessDebugFlags set 0 succeeds");
    flags = 99;
    st = qpi(GetCurrentProcess(), ProcessDebugFlags, &flags, sizeof(flags), &ret);
    check(st == 0 && flags == 0, "ProcessDebugFlags reads back 0");
    ULONG one = 1;
    st = spi(GetCurrentProcess(), ProcessDebugFlags, &one, sizeof(one));
    check(st == 0, "ProcessDebugFlags restored to 1");

    /* c2b2de7f + d122a9cb: SystemProcessInformation Idle process + VM/IO/time counters. */
    ULONG cap = 256 * 1024;
    BYTE *buf = (BYTE *)VirtualAlloc(nullptr, cap, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    check(buf != nullptr, "alloc SystemProcessInformation buffer");
    if (buf) {
        ULONG needed = 0;
        st = qsi(SystemProcessInformation, buf, cap, &needed);
        check(st == 0 && needed > 0, "NtQuerySystemInformation(SystemProcessInformation)");
        if (st == 0) {
            BOOL saw_idle = FALSE, saw_system = FALSE, saw_self = FALSE;
            DWORD my_pid = GetCurrentProcessId();
            BYTE *at = buf;
            for (;;) {
                SYSTEM_PROCESS_INFORMATION *p = (SYSTEM_PROCESS_INFORMATION *)at;
                if (p->UniqueProcessId == nullptr) {
                    saw_idle = (p->NumberOfThreads >= 1 && p->CreateTime.QuadPart > 0 &&
                                (p->KernelTime.QuadPart % 156250) == 0);
                } else if ((ULONG_PTR)p->UniqueProcessId == 4) {
                    saw_system = (p->CreateTime.QuadPart > 0);
                } else if ((DWORD)(ULONG_PTR)p->UniqueProcessId == my_pid) {
                    saw_self = (p->WorkingSetSize > 0 && p->VirtualSize > 0 && p->CreateTime.QuadPart > 0 &&
                                (p->KernelTime.QuadPart % 156250) == 0 && (p->UserTime.QuadPart % 156250) == 0);
                }
                if (!p->NextEntryOffset)
                    break;
                at += p->NextEntryOffset;
            }
            check(saw_idle, "SystemProcessInformation includes Idle process with boot time and tick-aligned KernelTime");
            check(saw_system, "SystemProcessInformation includes System process with boot CreateTime");
            check(saw_self, "SystemProcessInformation includes current process VM counters and tick-aligned times");
        }
        VirtualFree(buf, 0, MEM_RELEASE);
    }
}

void mainCRTStartup(void)
{
    test_window_commits();
    test_gdi_stock_commits();
    test_ntos_commits();
    check(failures == 0, "BATCH9 WAVE1 REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
