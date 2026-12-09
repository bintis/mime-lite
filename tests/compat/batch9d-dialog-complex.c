#include <mime/win32/winuser.h>
#include <mime/win32/commdlg.h>
#include <mime/win32/commctrl.h>
#include <mime/win32/objbase.h>

enum {
    FILE_COUNT = 160,
    DIR_COUNT = 20,
    HIDDEN_COUNT = 10,
    SAMPLES = 6,
    WARMUP = 1,
    FIRST_FRAME_MSG = WM_APP + 88,
};

static LARGE_INTEGER t_first_frame, t_interact_end;
static unsigned visited;
static BOOL did_interact;

static void metric(const char *name, LONGLONG ticks, LONGLONG frequency)
{
    char line[128], digits[24];
    const char *p = "METRIC ";
    char *out = line;
    while (*p)
        *out++ = *p++;
    while (*name)
        *out++ = *name++;
    *out++ = ' ';
    ULONGLONG us = ticks * 1000000 / frequency;
    unsigned n = 0;
    do {
        digits[n++] = (char)('0' + us % 10);
        us /= 10;
    } while (us);
    while (n)
        *out++ = digits[--n];
    p = " us\r\n";
    while (*p)
        *out++ = *p++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, (DWORD)(out - line), nullptr, nullptr);
}

static void fail(int code)
{
    static const char msg[] = "FAIL batch9d-dialog-complex\r\n";
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), msg, sizeof(msg) - 1, nullptr, nullptr);
    ExitProcess((UINT)code);
}

static HWND find_child_class(HWND parent, const WCHAR *wanted)
{
    for (HWND c = GetWindow(parent, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        WCHAR cls[64];
        if (GetClassNameW(c, cls, RTL_NUMBER_OF(cls)) && !lstrcmpiW(cls, wanted))
            return c;
        HWND nested = find_child_class(c, wanted);
        if (nested)
            return nested;
    }
    return nullptr;
}

static BOOL check_non_blank_window(HWND dialog)
{
    RECT rc;
    if (!GetWindowRect(dialog, &rc))
        return FALSE;
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w < 300 || h < 200)
        return FALSE;
    HDC wdc = GetWindowDC(dialog);
    if (!wdc)
        return FALSE;
    HDC mem = CreateCompatibleDC(wdc);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    DWORD *bits = nullptr;
    HBITMAP bm = CreateDIBSection(wdc, &bi, DIB_RGB_COLORS, (void **)&bits, nullptr, 0);
    BOOL ok = FALSE;
    if (mem && bm && bits) {
        HGDIOBJ old = SelectObject(mem, bm);
        if (BitBlt(mem, 0, 0, w, h, wdc, 0, 0, SRCCOPY)) {
            DWORD first = bits[0] & 0xFFFFFF;
            unsigned diff = 0;
            for (int y = 0; y < h; y += 7) {
                for (int x = 0; x < w; x += 11) {
                    if ((bits[y * w + x] & 0xFFFFFF) != first)
                        diff++;
                }
            }
            ok = diff > 20;
        }
        SelectObject(mem, old);
    }
    if (bm)
        DeleteObject(bm);
    if (mem)
        DeleteDC(mem);
    ReleaseDC(dialog, wdc);
    return ok;
}

static UINT_PTR CALLBACK hook(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NOTIFY && ((NMHDR *)lp)->code == CDN_INITDONE) {
        /* Let the dialog naturally show and process its initial WM_PAINT cycle via a short timer. */
        if (!SetTimer(hwnd, 91, 1, nullptr))
            fail(3);
    }
    if (msg == WM_TIMER && wp == 91) {
        KillTimer(hwnd, 91);
        HWND dialog = GetParent(hwnd);
        if (!IsWindowVisible(dialog))
            fail(4);
        /* Ensure any natural pending paint has completed without forcing a full RDW_INVALIDATE. */
        UpdateWindow(dialog);
        GdiFlush();
        QueryPerformanceCounter(&t_first_frame);

        HWND list = find_child_class(dialog, L"SysListView32");
        if (!list)
            fail(5);
        int count = (int)SendMessageW(list, LVM_GETITEMCOUNT, 0, 0);
        /* Visible items = DIR_COUNT + FILE_COUNT (hidden files omitted by default). */
        if (count < FILE_COUNT + DIR_COUNT)
            fail(6);

        if (visited == 0) {
            if (!check_non_blank_window(dialog))
                fail(7);
            /* On candidate builds with MimeFileDialogSearch, also verify live search filtering and view switch. */
            HWND search = find_child_class(dialog, L"MimeFileDialogSearch");
            if (search) {
                SetWindowTextW(search, L"item_042");
                int filtered = (int)SendMessageW(list, LVM_GETITEMCOUNT, 0, 0);
                if (filtered != 1)
                    fail(8);
                SetWindowTextW(search, L"");
                int restored = (int)SendMessageW(list, LVM_GETITEMCOUNT, 0, 0);
                if (restored != count)
                    fail(9);
                /* Resize the dialog and verify it stays healthy and repaints cleanly. */
                RECT rc;
                GetWindowRect(dialog, &rc);
                SetWindowPos(dialog, nullptr, 0, 0, (rc.right - rc.left) + 80, (rc.bottom - rc.top) + 40,
                             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                UpdateWindow(dialog);
                if (!check_non_blank_window(dialog))
                    fail(10);
                did_interact = TRUE;
            }
        }
        QueryPerformanceCounter(&t_interact_end);
        visited++;
        if (!PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0))
            fail(11);
    }
    return 0;
}

static void append_num(WCHAR *dst, unsigned v)
{
    WCHAR tmp[16];
    unsigned n = 0;
    tmp[n++] = (WCHAR)(L'0' + (v / 100) % 10);
    tmp[n++] = (WCHAR)(L'0' + (v / 10) % 10);
    tmp[n++] = (WCHAR)(L'0' + v % 10);
    tmp[n] = 0;
    lstrcatW(dst, tmp);
}

static void populate_dir(const WCHAR *dir)
{
    WCHAR path[MAX_PATH];
    for (unsigned i = 0; i < DIR_COUNT; i++) {
        lstrcpyW(path, dir);
        lstrcatW(path, L"\\sub_");
        append_num(path, i);
        CreateDirectoryW(path, nullptr);
    }
    static const WCHAR *const exts[] = {L".txt", L".log", L".dat", L".csv"};
    for (unsigned i = 0; i < FILE_COUNT; i++) {
        lstrcpyW(path, dir);
        lstrcatW(path, L"\\item_");
        append_num(path, i);
        lstrcatW(path, exts[i & 3]);
        HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            static const char body[] = "Complex folder benchmark file\r\n";
            WriteFile(f, body, sizeof(body) - 1, nullptr, nullptr);
            CloseHandle(f);
        }
    }
    for (unsigned i = 0; i < HIDDEN_COUNT; i++) {
        lstrcpyW(path, dir);
        lstrcatW(path, L"\\secret_");
        append_num(path, i);
        lstrcatW(path, L".txt");
        HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
        if (f != INVALID_HANDLE_VALUE)
            CloseHandle(f);
    }
}

static void cleanup_dir(const WCHAR *dir)
{
    WCHAR path[MAX_PATH];
    for (unsigned i = 0; i < DIR_COUNT; i++) {
        lstrcpyW(path, dir);
        lstrcatW(path, L"\\sub_");
        append_num(path, i);
        RemoveDirectoryW(path);
    }
    static const WCHAR *const exts[] = {L".txt", L".log", L".dat", L".csv"};
    for (unsigned i = 0; i < FILE_COUNT; i++) {
        lstrcpyW(path, dir);
        lstrcatW(path, L"\\item_");
        append_num(path, i);
        lstrcatW(path, exts[i & 3]);
        DeleteFileW(path);
    }
    for (unsigned i = 0; i < HIDDEN_COUNT; i++) {
        lstrcpyW(path, dir);
        lstrcatW(path, L"\\secret_");
        append_num(path, i);
        lstrcatW(path, L".txt");
        SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(path);
    }
    RemoveDirectoryW(dir);
}

void mainCRTStartup(void)
{
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
        fail(1);
    WCHAR dir[MAX_PATH], name[MAX_PATH];
    DWORD len = GetTempPathW(RTL_NUMBER_OF(dir), dir);
    if (!len || len + 32 > RTL_NUMBER_OF(dir))
        fail(1);
    lstrcatW(dir, L"MimeBatch9ComplexDir");
    CreateDirectoryW(dir, nullptr);
    populate_dir(dir);

    LARGE_INTEGER start, end, freq;
    QueryPerformanceFrequency(&freq);
    for (unsigned i = 0; i < SAMPLES; i++) {
        name[0] = 0;
        OPENFILENAMEW ofn = {
            .lStructSize = sizeof(ofn),
            .lpstrFile = name,
            .nMaxFile = RTL_NUMBER_OF(name),
            .lpstrInitialDir = dir,
            .Flags = OFN_EXPLORER | OFN_ENABLEHOOK | OFN_NOCHANGEDIR,
            .lpfnHook = hook,
        };
        QueryPerformanceCounter(&start);
        BOOL opened = GetOpenFileNameW(&ofn);
        QueryPerformanceCounter(&end);
        if (opened || CommDlgExtendedError() || visited != i + 1)
            fail(2);
        if (i >= WARMUP) {
            metric("complex-first-frame", t_first_frame.QuadPart - start.QuadPart, freq.QuadPart);
            metric("complex-close", end.QuadPart - t_interact_end.QuadPart, freq.QuadPart);
            metric("complex-total", end.QuadPart - start.QuadPart, freq.QuadPart);
        }
    }
    cleanup_dir(dir);
    CoUninitialize();
    static const char pass[] = "BATCH9D DIALOG COMPLEX FIRST-FRAME REGRESSION PASS\r\n";
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), pass, sizeof(pass) - 1, nullptr, nullptr);
    ExitProcess(0);
}
