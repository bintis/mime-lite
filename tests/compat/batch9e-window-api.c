#include <mime/ntuser.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

static unsigned failures;
static void check(BOOL ok, const char *what)
{
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(output, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(output, what, lstrlenA(what), nullptr, nullptr);
    WriteFile(output, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static unsigned text_requests;
static unsigned dpi_messages;
static UINT notified_dpi;
static const WCHAR sample[] = L"A\u00e9\u4e2d";
static LRESULT CALLBACK sample_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_DPICHANGED) {
        dpi_messages++;
        notified_dpi = GetDpiForWindow(hwnd);
    }
    if (msg == WM_GETTEXTLENGTH)
        return 7; /* An allowed estimate which exceeds the actual text. */
    if (msg == WM_GETTEXT) {
        text_requests++;
        return wp ? lstrlenW(lstrcpynW((LPWSTR)lp, sample, (int)wp)) : 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void scroll_checks(HWND wnd, int bar)
{
    SCROLLINFO si = {sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS, 0, 70, 11, 15};
    check(SetScrollInfo(wnd, bar, &si, FALSE) == 15, "SetScrollInfo returns the current position");
    check(SetScrollPos(wnd, bar, 1000, FALSE) == 15 && GetScrollPos(wnd, bar) == 60,
          "SetScrollPos returns previous position and clamps to page-adjusted maximum");
    check(SetScrollPos(wnd, bar, -10, TRUE) == 60 && GetScrollPos(wnd, bar) == 0,
          "SetScrollPos returns previous position when clamping to minimum");
    check(SetScrollPos(wnd, bar, 0, FALSE) == 0 && GetScrollPos(wnd, bar) == 0,
          "SetScrollPos handles repeated position");
}

static void deferred_dpi_checks(const WNDCLASSW *cls)
{
    DPI_AWARENESS_CONTEXT old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HWND parent = CreateWindowExW(0, cls->lpszClassName, L"", WS_OVERLAPPEDWINDOW,
                                  10, 10, 300, 230, nullptr, nullptr, cls->hInstance, nullptr);
    HWND child = parent ? CreateWindowExW(0, L"Static", L"", WS_CHILD, 0, 0, 90, 30,
                                           parent, nullptr, cls->hInstance, nullptr) : nullptr;
    check(old && parent && child, "create per-monitor DPI window tree");
    if (parent && child) {
        UINT before = GetDpiForWindow(parent);
        UINT target = before == 144 ? 192 : 144;
        dpi_messages = 0;
        check(before && NtUserDeferWindowDpiChanges(parent) && NtUserForceWindowToDpiForTest(parent, target),
              "defer and then force a test DPI change");
        check(!dpi_messages && GetDpiForWindow(parent) == before && GetDpiForWindow(child) == before,
              "deferred DPI reports the last delivered value throughout the window tree");
        check(NtUserRestoreWindowDpiChanges(parent) && dpi_messages == 1 && notified_dpi == target &&
                  GetDpiForWindow(parent) == target && GetDpiForWindow(child) == target,
              "restoring delivers one change and publishes the new DPI");
    }
    if (parent)
        DestroyWindow(parent);
    if (old)
        SetThreadDpiAwarenessContext(old);
}

void mainCRTStartup(void)
{
    HINSTANCE module = GetModuleHandleW(nullptr);
    WNDCLASSW cls = {.lpfnWndProc = sample_proc, .hInstance = module, .lpszClassName = L"MimeBatch9WindowApi",
                     .cbClsExtra = sizeof(ULONG_PTR)};
    check(RegisterClassW(&cls) != 0, "register Unicode window class");
    HWND wnd = CreateWindowExW(0, cls.lpszClassName, L"", WS_OVERLAPPEDWINDOW | WS_VSCROLL | WS_HSCROLL,
                               10, 10, 300, 230, nullptr, nullptr, module, nullptr);
    check(wnd != nullptr, "create Unicode test window");
    if (!wnd)
        ExitProcess(1);

    SetLastError(0);
    check(!SetClassLongPtrW(GetDesktopWindow(), 0, 5) && GetLastError() == ERROR_ACCESS_DENIED,
          "desktop class mutation returns access denied");
    SetLastError(0);
    check(!SetClassLongPtrW((HWND)(ULONG_PTR)0x4321, 0, 5) && GetLastError() == ERROR_INVALID_WINDOW_HANDLE,
          "invalid window class mutation reports invalid handle");
    SetClassLongPtrW(wnd, 0, 17);
    check(GetClassLongPtrW(wnd, 0) == 17, "normal class extra data remains writable");
    int last_long = sizeof(ULONG_PTR) - sizeof(DWORD);
    check(SetClassLongW(wnd, last_long, 29) == (last_long ? 0 : 17) &&
              GetClassLongW(wnd, last_long) == 29,
          "DWORD class access fits the final four bytes");

    int encoded = WideCharToMultiByte(CP_ACP, 0, sample, -1, nullptr, 0, nullptr, nullptr);
    text_requests = 0;
    check(SendMessageW(wnd, WM_GETTEXTLENGTH, 0, 0) == 7 && !text_requests,
          "Unicode length preserves the procedure's estimate");
    check(encoded > 0 && SendMessageA(wnd, WM_GETTEXTLENGTH, 0, 0) == encoded - 1 && text_requests == 1,
          "ANSI length retrieves actual Unicode text and counts code page bytes");

    scroll_checks(wnd, SB_VERT);
    scroll_checks(wnd, SB_HORZ);
    HWND scroll = CreateWindowExW(0, L"ScrollBar", L"", WS_CHILD | WS_VISIBLE | SBS_VERT,
                                  0, 0, 20, 100, wnd, nullptr, module, nullptr);
    check(scroll != nullptr, "create scroll bar control");
    if (scroll) {
        scroll_checks(scroll, SB_CTL);
        SetScrollPos(scroll, SB_CTL, 5, FALSE);
        SCROLLINFO si = {sizeof(si), SIF_POS | 0x1000, 0, 0, 0, 12};
        check(SendMessageW(scroll, SBM_SETSCROLLINFO, FALSE, (LPARAM)&si) == 5 && GetScrollPos(scroll, SB_CTL) == 12,
              "private scroll control message returns previous position");
    }
    DestroyWindow(wnd);
    deferred_dpi_checks(&cls);
    ULONG count = failures;
    check(!count, "BATCH9E WINDOW API REGRESSION PASS");
    ExitProcess(count != 0);
}
