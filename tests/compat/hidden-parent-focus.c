#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/ntapi.h>

static unsigned failures;
static LONG g_setfocus_count;
static LONG g_killfocus_count;
static HWND g_child;

static void check(BOOL ok, const char *text)
{
    DWORD wrote;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &wrote, nullptr);
    WriteFile(out, text, lstrlenA(text), &wrote, nullptr);
    WriteFile(out, "\r\n", 2, &wrote, nullptr);
    failures += !ok;
}

static LRESULT CALLBACK child_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_SETFOCUS) {
        g_setfocus_count++;
        /* Chromium/CEF calls SetWindowPos(HWND_TOP, SWP_NOMOVE|SWP_NOSIZE) inside WM_SETFOCUS. */
        if (g_setfocus_count < 8)
            SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    } else if (msg == WM_KILLFOCUS) {
        g_killfocus_count++;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK plain_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(hwnd, msg, wp, lp);
}

typedef struct {
    volatile LONG *addr;
    volatile LONG *ready;
    volatile LONG *done;
    LONG rounds;
} WAIT_CTX;

static DWORD WINAPI wait_worker(LPVOID arg)
{
    WAIT_CTX *ctx = (WAIT_CTX *)arg;
    for (LONG r = 0; r < ctx->rounds; r++) {
        LONG expected = r;
        InterlockedIncrement(ctx->ready);
        while (__atomic_load_n(ctx->addr, __ATOMIC_ACQUIRE) == expected)
            RtlWaitOnAddress((const void *)ctx->addr, &expected, sizeof(expected), nullptr);
        InterlockedIncrement(ctx->done);
    }
    return 0;
}

void mainCRTStartup(void)
{
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = plain_proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"HiddenFocusHost";
    RegisterClassExW(&wc);

    WNDCLASSEXW cwc = {};
    cwc.cbSize = sizeof(cwc);
    cwc.lpfnWndProc = child_proc;
    cwc.hInstance = inst;
    cwc.lpszClassName = L"HiddenFocusChild";
    RegisterClassExW(&cwc);

    HWND vis = CreateWindowExW(0, L"HiddenFocusHost", L"Visible", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                               40, 40, 200, 160, nullptr, nullptr, inst, nullptr);
    ShowWindow(vis, SW_SHOW);
    SetForegroundWindow(vis);

    HWND hidden_parent = CreateWindowExW(0, L"HiddenFocusHost", L"HiddenHost",
                                         WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                                         0, 0, 320, 240, nullptr, nullptr, inst, nullptr);
    g_child = CreateWindowExW(0, L"HiddenFocusChild", L"Child", WS_CHILD | WS_VISIBLE,
                              0, 0, 320, 240, hidden_parent, nullptr, inst, nullptr);

    check(vis != nullptr && hidden_parent != nullptr && g_child != nullptr,
          "created visible host, hidden parent, and child window");

    HWND fg_before = GetForegroundWindow();
    SetFocus(g_child);

    check(GetFocus() == g_child, "SetFocus keeps focus on child of hidden parent after SetWindowPos in WM_SETFOCUS");
    check(g_setfocus_count == 1, "WM_SETFOCUS fired exactly once without re-entrancy loop");
    check(g_killfocus_count == 0, "WM_KILLFOCUS did not fire on SetWindowPos without SWP_HIDEWINDOW");
    check(!fg_before || GetForegroundWindow() == fg_before,
          "SetFocus on hidden top-level subtree does not steal foreground window");

    SetWindowPos(g_child, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    check(GetFocus() == g_child && g_killfocus_count == 0,
          "subsequent SetWindowPos on focused child under hidden parent preserves focus");

    SetWindowPos(g_child, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_HIDEWINDOW);
    check(GetFocus() == hidden_parent && g_killfocus_count == 1,
          "SetWindowPos with SWP_HIDEWINDOW moves focus from child to parent");

    DestroyWindow(hidden_parent);
    DestroyWindow(vis);

    /* Multi-threaded RtlWaitOnAddress stress (12 waiters on one address -> exercises bucket + overflow pools). */
    enum { NTHREADS = 12, ROUNDS = 16 };
    static volatile LONG shared_val = 0;
    static volatile LONG ready_cnt = 0;
    static volatile LONG done_cnt = 0;
    WAIT_CTX ctx = {&shared_val, &ready_cnt, &done_cnt, ROUNDS};
    HANDLE threads[NTHREADS];
    BOOL all_started = TRUE;
    for (int i = 0; i < NTHREADS; i++) {
        threads[i] = CreateThread(nullptr, 0, wait_worker, &ctx, 0, nullptr);
        if (!threads[i])
            all_started = FALSE;
    }
    check(all_started, "created 12 RtlWaitOnAddress stress threads");

    for (LONG r = 0; r < ROUNDS; r++) {
        while (__atomic_load_n(&ready_cnt, __ATOMIC_ACQUIRE) < (r + 1) * NTHREADS)
            NtYieldExecution();
        __atomic_store_n(&shared_val, r + 1, __ATOMIC_RELEASE);
        RtlWakeAddressAll((const void *)&shared_val);
        while (__atomic_load_n(&done_cnt, __ATOMIC_ACQUIRE) < (r + 1) * NTHREADS)
            NtYieldExecution();
    }
    DWORD wait_res = WaitForMultipleObjects(NTHREADS, threads, TRUE, 10000);
    for (int i = 0; i < NTHREADS; i++)
        if (threads[i])
            CloseHandle(threads[i]);
    check(wait_res == WAIT_OBJECT_0 && done_cnt == NTHREADS * ROUNDS,
          "12-thread RtlWaitOnAddress + RtlWakeAddressAll + NtYieldExecution completed all rounds");

    check(failures == 0, failures == 0 ? "REGRESSION PASS" : "REGRESSION FAIL");
    ExitProcess(failures ? 1 : 0);
}
