/* FX/7D comparison probe. Resolve the new Shell entry point at runtime so FX can run all safe checks. */
#include <mime/win32/commctrl.h>
#include <mime/win32/shlfolder.h>
#include <mime/win32/winnls.h>

static unsigned failures;

static void out(PCSTR s)
{
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, lstrlenA(s), &written, nullptr);
}

static BOOL check(BOOL ok, PCSTR name)
{
    if (!ok)
        failures++;
    out(ok ? "PASS " : "FAIL ");
    out(name);
    out("\r\n");
    return ok;
}

/* The outer command handler changes the destination and sends a notification back through the same bar. */
static HWND frame, redirect, bar, child;
static BOOL listening;
static unsigned commands[2], notices[2];
static struct { NMHDR hdr; int reply; } note;
#define CHILD_ID 37
#define COMMAND MAKEWPARAM(CHILD_ID, 123)
#define COMMAND_REPLY ((LRESULT)0x1234567887654321ULL)
#define NOTIFY_REPLY ((LRESULT)0x2345678998765432ULL)

static LRESULT CALLBACK parent_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    int dest = hwnd == redirect;
    if (msg == WM_NOTIFYFORMAT)
        return NFR_UNICODE;
    if (listening && msg == WM_COMMAND) {
        commands[dest]++;
        check(wp == COMMAND && (HWND)lp == child, "command preserves ID, code and sending HWND");
        if (!dest && commands[0] == 1) {
            check((HWND)SendMessageW(bar, RB_SETPARENT, (WPARAM)redirect, 0) == frame,
                  "redirect during callback returns original notification parent");
            check(SendMessageW(bar, WM_NOTIFY, CHILD_ID, (LPARAM)&note) == NOTIFY_REPLY && note.reply == 1,
                  "nested notification returns synchronously with result and writable payload");
        }
        return COMMAND_REPLY;
    }
    if (listening && msg == WM_NOTIFY) {
        notices[dest]++;
        if (check(wp == CHILD_ID && lp == (LPARAM)&note && note.hdr.hwndFrom == child &&
                  note.hdr.idFrom == CHILD_ID && note.hdr.code == NM_CLICK, "notification retains band child's NMHDR"))
            note.reply++;
        return NOTIFY_REPLY;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void test_rebar(void)
{
    INITCOMMONCONTROLSEX init = {sizeof(init), ICC_COOL_CLASSES};
    HINSTANCE mod = GetModuleHandleW(nullptr);
    WNDCLASSW cls = {.lpfnWndProc = parent_proc, .hInstance = mod, .lpszClassName = L"Batch7dParent"};
    if (!check(InitCommonControlsEx(&init) && RegisterClassW(&cls), "register rebar and parent classes"))
        return;
    frame = CreateWindowExW(0, cls.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 200, 90, nullptr, nullptr, mod, nullptr);
    redirect = CreateWindowExW(0, cls.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 200, 90, nullptr, nullptr, mod, nullptr);
    bar = CreateWindowExW(0, REBARCLASSNAMEW, L"", WS_CHILD, 0, 0, 180, 40, frame, (HMENU)2, mod, nullptr);
    child = CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 40, 20, bar, (HMENU)CHILD_ID, mod, nullptr);
    REBARBANDINFOW band = {.cbSize = sizeof(band), .fMask = RBBIM_CHILD | RBBIM_CHILDSIZE, .hwndChild = child,
                           .cxMinChild = 40, .cyMinChild = 20};
    if (check(frame && redirect && bar && child && SendMessageW(bar, RB_INSERTBANDW, (WPARAM)-1, (LPARAM)&band),
              "create hidden rebar with one band child")) {
        note.hdr = (NMHDR){.hwndFrom = child, .idFrom = CHILD_ID, .code = NM_CLICK};
        listening = TRUE;
        check(SendMessageW(bar, WM_NOTIFY, CHILD_ID, (LPARAM)&note) == NOTIFY_REPLY && note.reply == 1,
              "default parent returns notification result");
        note.reply = 0;
        check(SendMessageW(bar, WM_COMMAND, COMMAND, (LPARAM)child) == COMMAND_REPLY, "default parent returns command result");
        check(GetParent(bar) == frame && SendMessageW(bar, WM_COMMAND, COMMAND, (LPARAM)child) == COMMAND_REPLY,
              "redirected command does not change the window parent");
        check((HWND)SendMessageW(bar, RB_SETPARENT, 0, 0) == redirect, "detach redirected parent");
        check(!SendMessageW(bar, WM_COMMAND, COMMAND, (LPARAM)child) && !SendMessageW(bar, WM_NOTIFY, CHILD_ID, (LPARAM)&note),
              "detached messages return zero");
        check(commands[0] == 1 && commands[1] == 1 && notices[0] == 1 && notices[1] == 1,
              "exactly one command and notification at each destination, including reentry");
        listening = FALSE;
    }
    if (frame) DestroyWindow(frame);
    if (redirect) DestroyWindow(redirect);
    UnregisterClassW(cls.lpszClassName, mod);
}

typedef HRESULT (WINAPI *ItemData)(IShellFolder *, PCUITEMID_CHILD, int, void *, int);
enum { FIND_DATA = 1, NET_RESOURCE, DESCRIPTION_ID };
typedef union {
    WIN32_FIND_DATAA a;
    WIN32_FIND_DATAW w;
    struct { DWORD id; CLSID clsid; } desc;
} Item;

typedef struct { DWORD before; Item data; DWORD after; } Output;
#define FILL 0xa5
static const WCHAR leaf[] = L"中文-7D.txt";

static BOOL filled(const void *ptr, SIZE_T size, BYTE value)
{
    const BYTE *p = ptr;
    for (SIZE_T i = 0; i < size; ++i)
        if (p[i] != value)
            return FALSE;
    return TRUE;
}

static BOOL outside_untouched(const Output *o, SIZE_T size)
{
    return o->before == 0xa5a5a5a5 && o->after == 0xa5a5a5a5 &&
           filled((const BYTE *)&o->data + size, sizeof(o->data) - size, FILL);
}

static void error_case(ItemData get, IShellFolder *folder, PCUITEMID_CHILD pidl, int fmt, int size,
                       HRESULT expected, SIZE_T cleared, PCSTR label)
{
    Output o;
    RtlFillMemory(&o, sizeof(o), FILL);
    check(get(folder, pidl, fmt, &o.data, size) == expected && filled(&o.data, cleared, 0) && outside_untouched(&o, cleared), label);
}

static void test_item(ItemData get, BOOL wide, BOOL fixed, IShellFolder *folder, PCUITEMID_CHILD pidl, const WIN32_FIND_DATAW *ref)
{
    Output o;
    int size = wide ? sizeof(o.data.w) : sizeof(o.data.a);
    RtlFillMemory(&o, sizeof(o), FILL);
    if (check(get(folder, pidl, FIND_DATA, &o.data, size) == S_OK && outside_untouched(&o, size), "exact-size FINDDATA")) {
        SIZE_T prefix = __builtin_offsetof(WIN32_FIND_DATAW, cFileName);
        check(RtlCompareMemory(&o.data, ref, prefix) == prefix, "attributes, times, size and reserved fields match FindFirstFileW");
        if (wide) {
            check(RtlCompareMemory(o.data.w.cFileName, leaf, sizeof(leaf)) == sizeof(leaf), "W preserves Chinese basename");
        } else {
            CHAR name[MAX_PATH], alt[14];
            int n = WideCharToMultiByte(CP_ACP, 0, leaf, -1, name, sizeof(name), nullptr, nullptr);
            int m = WideCharToMultiByte(CP_ACP, 0, ref->cAlternateFileName, -1, alt, sizeof(alt), nullptr, nullptr);
            check(n > 0 && m > 0 && RtlCompareMemory(o.data.a.cFileName, name, n) == (SIZE_T)n &&
                  RtlCompareMemory(o.data.a.cAlternateFileName, alt, m) == (SIZE_T)m, "A converts both names with CP_ACP, including terminators");
        }
    }
    RtlFillMemory(&o, sizeof(o), FILL);
    check(get(folder, pidl, DESCRIPTION_ID, &o.data, sizeof(o.data.desc)) == S_OK && o.data.desc.id == 2 &&
          filled(&o.data.desc.clsid, sizeof(CLSID), 0) && outside_untouched(&o, sizeof(o.data.desc)), "DESCRIPTIONID identifies a file");
    error_case(get, folder, pidl, FIND_DATA, size - 1, E_INVALIDARG, size - 1, "short FINDDATA clears only supplied bytes");
    error_case(get, folder, pidl, DESCRIPTION_ID, sizeof(o.data.desc) - 1, E_INVALIDARG, sizeof(o.data.desc) - 1, "short DESCRIPTIONID");
    error_case(get, folder, pidl, FIND_DATA, 0, E_INVALIDARG, 0, "zero length leaves output untouched");
    error_case(get, folder, pidl, 99, size, E_INVALIDARG, size, "unknown format clears output");
    error_case(get, folder, pidl, NET_RESOURCE, size, HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED), size, "unsupported NETRESOURCE clears output");
    error_case(get, nullptr, pidl, FIND_DATA, size, E_INVALIDARG, 0, "null folder leaves output untouched");
    error_case(get, folder, nullptr, FIND_DATA, size, E_INVALIDARG, 0, "null PIDL leaves output untouched");
    check(get(folder, pidl, FIND_DATA, nullptr, size) == E_INVALIDARG, "null buffer rejected");
    /* Closed FX/7D pair: FX has W@492 but no named A. Never send it a negative size. */
    if (fixed)
        error_case(get, folder, pidl, FIND_DATA, -1, E_INVALIDARG, 0, "negative length leaves output untouched");
    else
        out("SKIP negative length on baseline\r\n");
}

static void test_shell(void)
{
    HMODULE shell = GetModuleHandleW(L"shell32.dll");
    if (!check(shell != nullptr, "shell32 loaded")) return;
    ItemData a = (ItemData)GetProcAddress(shell, "SHGetDataFromIDListA"), w = (ItemData)GetProcAddress(shell, "SHGetDataFromIDListW");
    BOOL has_a = check(a && a == (ItemData)GetProcAddress(shell, (LPCSTR)491), "A name and ordinal 491");
    BOOL has_w = check(w && w == (ItemData)GetProcAddress(shell, (LPCSTR)492), "W name and ordinal 492");
    WCHAR temp[MAX_PATH], dir[MAX_PATH], path[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, temp);
    if (!check(n && n < MAX_PATH - 40 && GetTempFileNameW(temp, L"b7d", 0, dir) && DeleteFileW(dir) && CreateDirectoryW(dir, nullptr),
               "unique temporary directory")) return;
    lstrcpyW(path, dir);
    lstrcatW(path, L"\\");
    lstrcatW(path, leaf);
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (check(file != INVALID_HANDLE_VALUE, "create Chinese-named file")) {
        DWORD written;
        check(WriteFile(file, "7D!", 3, &written, nullptr) && written == 3, "write known file contents");
        CloseHandle(file);
        WIN32_FIND_DATAW ref;
        HANDLE find = FindFirstFileW(path, &ref);
        PIDLIST_ABSOLUTE full = ILCreateFromPathW(path);
        IShellFolder *folder = nullptr;
        PCUITEMID_CHILD pidl = nullptr;
        if (find != INVALID_HANDLE_VALUE) FindClose(find);
        if (check(find != INVALID_HANDLE_VALUE && ref.nFileSizeLow == 3 && full &&
                  SHBindToParent(full, &IID_IShellFolder, (void **)&folder, &pidl) == S_OK && folder && pidl,
                  "find data and folder-relative PIDL for the file")) {
            if (has_w) { out("Shell W\r\n"); test_item(w, TRUE, has_a, folder, pidl, &ref); }
            if (has_a) { out("Shell A\r\n"); test_item(a, FALSE, has_w, folder, pidl, &ref); }
        }
        if (check(DeleteFileW(path), "delete fixture file") && folder && pidl) {
            HRESULT missing = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
            if (has_w) error_case(w, folder, pidl, FIND_DATA, sizeof(ref), missing, sizeof(ref), "W deleted item clears output");
            if (has_a) error_case(a, folder, pidl, FIND_DATA, sizeof(WIN32_FIND_DATAA), missing, sizeof(WIN32_FIND_DATAA), "A deleted item clears output");
        }
        if (folder) folder->lpVtbl->Release(folder);
        if (full) ILFree(full);
    }
    check(RemoveDirectoryW(dir), "remove fixture directory");
}

void mainCRTStartup(void)
{
    test_rebar();
    test_shell();
    check(!failures, "BATCH7D DESKTOP REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
