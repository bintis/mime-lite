#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

/*
 * EnumThreadWindows and EnumDesktopWindows walk the top level windows of the desktop: those of one thread for the first.
 * A program that finds its own main window this way, then asks GetDpiForWindow for a scale, must find it. The windows
 * stay hidden and belong to this process only.
 */

WINUSERAPI BOOL WINAPI EnumThreadWindows(DWORD thread, WNDENUMPROC proc, LPARAM param);
WINUSERAPI BOOL WINAPI EnumDesktopWindows(HDESK desktop, WNDENUMPROC proc, LPARAM param);
WINUSERAPI HDESK WINAPI GetThreadDesktop(DWORD thread);

static unsigned failures;
static HWND main_window, main_child, worker_window;
static HANDLE ready, release_worker;
static DWORD worker_id;

typedef struct { unsigned main, child, worker, total; } SEEN;

static void report(BOOL ok, const char *text)
{
    DWORD count = 0, written;
    while (text[count]) count++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), text, count, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &written, 0);
    failures += !ok;
}

static BOOL CALLBACK count_window(HWND hwnd, LPARAM param)
{
    SEEN *seen = (SEEN *)param;
    seen->main += hwnd == main_window;
    seen->child += hwnd == main_child;
    seen->worker += hwnd == worker_window;
    seen->total++;
    return TRUE;
}

static BOOL CALLBACK first_window(HWND hwnd, LPARAM param)
{
    *(HWND *)param = hwnd;
    return FALSE;
}

static DWORD WINAPI worker(void *unused)
{
    (void)unused;
    worker_window = CreateWindowExW(0, L"STATIC", L"Hidden worker", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, 0, 0, 0, 0);
    SetEvent(ready);
    WaitForSingleObject(release_worker, 10000);
    DestroyWindow(worker_window);
    return 0;
}

void mainCRTStartup(void)
{
    SetThreadDpiAwarenessContext((DPI_AWARENESS_CONTEXT)(LONG_PTR)-4);
    main_window = CreateWindowExW(0, L"STATIC", L"Hidden main", WS_OVERLAPPEDWINDOW, 0, 0, 200, 200, 0, 0, 0, 0);
    main_child = main_window ? CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 10, 10, main_window, 0, 0, 0) : 0;
    ready = CreateEventW(0, TRUE, FALSE, 0);
    release_worker = CreateEventW(0, TRUE, FALSE, 0);
    HANDLE thread = CreateThread(0, 0, worker, 0, 0, &worker_id);
    if (!main_window || !main_child || !thread || WaitForSingleObject(ready, 5000) != WAIT_OBJECT_0 || !worker_window)
        ExitProcess(2);

    SEEN seen = {};
    BOOL ok = EnumThreadWindows(GetCurrentThreadId(), count_window, (LPARAM)&seen);
    report(ok, "EnumThreadWindows of this thread succeeds");
    report(seen.main == 1, "it finds the hidden top level window of this thread once");
    report(!seen.child, "it leaves out the child window");
    report(!seen.worker, "it leaves out the window of another thread");

    seen = (SEEN){};
    ok = EnumThreadWindows(worker_id, count_window, (LPARAM)&seen);
    report(ok && seen.worker == 1 && !seen.main && !seen.child, "EnumThreadWindows of the worker finds only its window");

    seen = (SEEN){};
    ok = EnumDesktopWindows(GetThreadDesktop(GetCurrentThreadId()), count_window, (LPARAM)&seen);
    report(ok && seen.main == 1 && seen.worker == 1 && !seen.child, "EnumDesktopWindows finds both top level windows");

    seen = (SEEN){};
    ok = EnumWindows(count_window, (LPARAM)&seen);
    report(ok && seen.main == 1 && seen.worker == 1 && !seen.child, "EnumWindows still finds both top level windows");

    HWND found = 0;
    EnumThreadWindows(GetCurrentThreadId(), first_window, (LPARAM)&found);
    report(found != 0 && GetDpiForWindow(found) != 0, "the window found this way has a dpi, so a scale from it is not 0");

    SEEN none = {};
    EnumThreadWindows(0x7FFFFFF0, count_window, (LPARAM)&none);
    report(!none.total, "a thread that does not exist enumerates no window");

    SetEvent(release_worker);
    WaitForSingleObject(thread, 5000);
    DestroyWindow(main_window);
    DWORD written;
    WriteFile(GetStdHandle((DWORD)-11), failures ? "ENUM THREAD WINDOWS REGRESSION FAIL\r\n" : "ENUM THREAD WINDOWS REGRESSION PASS\r\n",
              37, &written, 0);
    ExitProcess(failures ? 1 : 0);
}
