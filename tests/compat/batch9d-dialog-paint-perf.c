#include <mime/win32/winuser.h>
#include <mime/win32/commdlg.h>
#include <mime/win32/objbase.h>

enum { FIRST_SAMPLES = 5, SAMPLES = 25, REDRAW_DIALOG = WM_APP + 77 };
static LARGE_INTEGER redraw_start, redraw_end;
static unsigned visited;

static UINT_PTR CALLBACK hook(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NOTIFY && ((NMHDR *)lp)->code == CDN_INITDONE) {
        if (!PostMessageW(hwnd, REDRAW_DIALOG, 0, 0))
            ExitProcess(3);
    }
    if (msg == REDRAW_DIALOG) {
        HWND dialog = GetParent(hwnd);
        if (!IsWindowVisible(dialog))
            ExitProcess(3);
        QueryPerformanceCounter(&redraw_start);
        if (!RedrawWindow(dialog, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW))
            ExitProcess(3);
        GdiFlush();
        QueryPerformanceCounter(&redraw_end);
        visited++;
        if (!PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0))
            ExitProcess(3);
    }
    return 0;
}

static void metric(const char *name, LONGLONG ticks, LONGLONG frequency)
{
    char line[120], digits[24];
    const char *prefix = "METRIC ";
    char *out = line;
    while (*prefix)
        *out++ = *prefix++;
    while (*name)
        *out++ = *name++;
    *out++ = ' ';
    ULONGLONG us = ticks * 1000000 / frequency;
    unsigned length = 0;
    do {
        digits[length++] = '0' + us % 10;
        us /= 10;
    } while (us);
    while (length)
        *out++ = digits[--length];
    const char *suffix = " us\r\n";
    while (*suffix)
        *out++ = *suffix++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, (DWORD)(out - line), nullptr, nullptr);
}

void mainCRTStartup(void)
{
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
        ExitProcess(1);
    WCHAR dir[MAX_PATH], name[MAX_PATH];
    DWORD length = GetTempPathW(RTL_NUMBER_OF(dir), dir);
    if (!length || length + sizeof(L"MimeBatch9DialogPerf") / sizeof(WCHAR) > RTL_NUMBER_OF(dir))
        ExitProcess(1);
    lstrcatW(dir, L"MimeBatch9DialogPerf");
    if (!CreateDirectoryW(dir, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        ExitProcess(1);
    LARGE_INTEGER start, end, frequency;
    QueryPerformanceFrequency(&frequency);
    DWORD before = 0, after = 0;
    for (unsigned i = 0; i < SAMPLES; i++) {
        name[0] = 0;
        OPENFILENAMEW ofn = {.lStructSize = sizeof(ofn), .lpstrFile = name, .nMaxFile = RTL_NUMBER_OF(name),
                             .lpstrInitialDir = dir, .Flags = OFN_EXPLORER | OFN_ENABLEHOOK | OFN_NOCHANGEDIR,
                             .lpfnHook = hook};
        if (i == FIRST_SAMPLES && !GetProcessHandleCount(GetCurrentProcess(), &before))
            ExitProcess(2);
        QueryPerformanceCounter(&start);
        BOOL opened = GetOpenFileNameW(&ofn);
        QueryPerformanceCounter(&end);
        if (opened || CommDlgExtendedError() || visited != i + 1)
            ExitProcess(1);
        metric(i < FIRST_SAMPLES ? "dialog-painted-first" : "dialog-painted-steady",
               end.QuadPart - start.QuadPart, frequency.QuadPart);
        metric(i < FIRST_SAMPLES ? "dialog-redraw-first" : "dialog-redraw-steady",
               redraw_end.QuadPart - redraw_start.QuadPart, frequency.QuadPart);
        metric(i < FIRST_SAMPLES ? "dialog-visible-first" : "dialog-visible-steady",
               redraw_start.QuadPart - start.QuadPart, frequency.QuadPart);
        metric(i < FIRST_SAMPLES ? "dialog-close-first" : "dialog-close-steady",
               end.QuadPart - redraw_end.QuadPart, frequency.QuadPart);
    }
    if (!GetProcessHandleCount(GetCurrentProcess(), &after) || after > before + 2)
        ExitProcess(2);
    RemoveDirectoryW(dir);
    CoUninitialize();
    static const char done[] = "BATCH9D DIALOG PAINT PERF REGRESSION PASS\r\n";
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), done, sizeof(done) - 1, nullptr, nullptr);
    ExitProcess(0);
}
