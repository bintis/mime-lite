#include <mime/win32/shlwapi.h>
#include <mime/win32/shobjidl.h>
#include <mime/win32/winuser.h>
#include <stddef.h>

static unsigned failures;
static const WCHAR title[] = L"Mime Batch 9 menu drop";
static const WCHAR menu_label[] = L"Actions";

static void check(BOOL ok, const char *text)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(out, text, lstrlenA(text), nullptr, nullptr);
    WriteFile(out, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static BOOL CALLBACK dump_one(HWND window, LPARAM param)
{
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner != (DWORD)param)
        return TRUE;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WCHAR wide_name[64], wide_text[96];
    char name[128], text[192], line[256];
    RECT rect = {0};
    GetClassNameW(window, wide_name, ARRAYSIZE(wide_name));
    GetWindowTextW(window, wide_text, ARRAYSIZE(wide_text));
    WideCharToMultiByte(CP_UTF8, 0, wide_name, -1, name, sizeof(name), nullptr, nullptr);
    WideCharToMultiByte(CP_UTF8, 0, wide_text, -1, text, sizeof(text), nullptr, nullptr);
    GetWindowRect(window, &rect);
    int n = wsprintfA(line, "WINDOW %p %s '%s' %ld,%ld,%ld,%ld visible=%d\r\n", window, name, text, (long)rect.left,
                      (long)rect.top, (long)rect.right, (long)rect.bottom, IsWindowVisible(window));
    WriteFile(out, line, n, nullptr, nullptr);
    return TRUE;
}

static void dump_windows(DWORD process)
{
    EnumWindows(dump_one, (LPARAM)process);
}

typedef struct LISTENER LISTENER;

typedef struct EVENTS {
    const IFileDialogEventsVtbl *lpVtbl;
} EVENTS;

typedef struct CONTROLS {
    const IFileDialogControlEventsVtbl *lpVtbl;
} CONTROLS;

struct LISTENER {
    EVENTS Events;
    CONTROLS Controls;
    LONG References;
    IFileDialog *Dialog;
    DWORD Picked;
    BOOL Selected;
};

static LISTENER *listener_of_events(IFileDialogEvents *events)
{
    return (LISTENER *)((char *)events - offsetof(LISTENER, Events));
}

static LISTENER *listener_of_controls(IFileDialogControlEvents *controls)
{
    return (LISTENER *)((char *)controls - offsetof(LISTENER, Controls));
}

static HRESULT STDMETHODCALLTYPE event_query(IFileDialogEvents *events, REFIID id, void **out)
{
    LISTENER *listener = listener_of_events(events);
    if (!out)
        return E_INVALIDARG;
    *out = nullptr;
    if (IsEqualIID(id, &IID_IUnknown) || IsEqualIID(id, &IID_IFileDialogEvents)) {
        *out = events;
    } else if (IsEqualIID(id, &IID_IFileDialogControlEvents)) {
        *out = &listener->Controls;
    } else {
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&listener->References);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE event_add(IFileDialogEvents *events)
{
    return (ULONG)InterlockedIncrement(&listener_of_events(events)->References);
}

static ULONG STDMETHODCALLTYPE event_release(IFileDialogEvents *events)
{
    return (ULONG)InterlockedDecrement(&listener_of_events(events)->References);
}

static HRESULT STDMETHODCALLTYPE event_noop(IFileDialogEvents *events, IFileDialog *dialog)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE event_folder(IFileDialogEvents *events, IFileDialog *dialog, IShellItem *folder)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE event_share(IFileDialogEvents *events, IFileDialog *dialog, IShellItem *item,
                                             FDE_SHAREVIOLATION_RESPONSE *response)
{
    *response = FDESVR_DEFAULT;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE event_overwrite(IFileDialogEvents *events, IFileDialog *dialog, IShellItem *item,
                                                 FDE_OVERWRITE_RESPONSE *response)
{
    *response = FDEOR_DEFAULT;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE control_query(IFileDialogControlEvents *controls, REFIID id, void **out)
{
    return event_query((IFileDialogEvents *)&listener_of_controls(controls)->Events, id, out);
}

static ULONG STDMETHODCALLTYPE control_add(IFileDialogControlEvents *controls)
{
    return event_add((IFileDialogEvents *)&listener_of_controls(controls)->Events);
}

static ULONG STDMETHODCALLTYPE control_release(IFileDialogControlEvents *controls)
{
    return event_release((IFileDialogEvents *)&listener_of_controls(controls)->Events);
}

static HRESULT STDMETHODCALLTYPE item_selected(IFileDialogControlEvents *controls, IFileDialogCustomize *customize,
                                               DWORD id,
                                               DWORD item)
{
    LISTENER *listener = listener_of_controls(controls);
    listener->Picked = item;
    listener->Selected = TRUE;
    return listener->Dialog->lpVtbl->Close(listener->Dialog, E_ACCESSDENIED);
}

static HRESULT STDMETHODCALLTYPE button_clicked(IFileDialogControlEvents *controls, IFileDialogCustomize *customize,
                                                DWORD id)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE check_toggled(IFileDialogControlEvents *controls, IFileDialogCustomize *customize,
                                               DWORD id,
                                              BOOL checked)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE control_activating(IFileDialogControlEvents *controls,
                                                    IFileDialogCustomize *customize, DWORD id)
{
    return S_OK;
}

static const IFileDialogEventsVtbl g_events = {
    event_query, event_add, event_release, event_noop, event_folder, event_noop, event_noop,
    event_share, event_noop, event_overwrite,
};

static const IFileDialogControlEventsVtbl g_controls = {
    control_query, control_add, control_release, item_selected, button_clicked, check_toggled, control_activating,
};

typedef struct FIND {
    const WCHAR *Class;
    const WCHAR *Text;
    HWND Window;
} FIND;

static BOOL CALLBACK find_child(HWND window, LPARAM param)
{
    FIND *find = (FIND *)param;
    WCHAR name[64], text[128];
    if (GetClassNameW(window, name, ARRAYSIZE(name)) && GetWindowTextW(window, text, ARRAYSIZE(text)) &&
        (!find->Class || !lstrcmpW(name, find->Class)) && (!find->Text || !lstrcmpW(text, find->Text))) {
        find->Window = window;
        return FALSE;
    }
    return TRUE;
}

static HWND dialog_window(void)
{
    for (unsigned i = 0; i < 400; ++i) {
        HWND window = FindWindowW(nullptr, title);
        if (window)
            return window;
        Sleep(10);
    }
    return nullptr;
}

typedef struct POPUP_FIND {
    DWORD Process;
    HWND Window;
} POPUP_FIND;

static BOOL CALLBACK find_popup(HWND window, LPARAM param)
{
    POPUP_FIND *find = (POPUP_FIND *)param;
    DWORD process = 0;
    WCHAR name[32];
    GetWindowThreadProcessId(window, &process);
    if (process == find->Process && GetClassNameW(window, name, ARRAYSIZE(name)) && !lstrcmpW(name, L"#32768")) {
        RECT rect;
        if (GetWindowRect(window, &rect) && rect.right > rect.left && rect.bottom > rect.top) {
            find->Window = window;
            return FALSE;
        }
    }
    return TRUE;
}

static HWND menu_window(void)
{
    POPUP_FIND find = {.Process = GetCurrentProcessId()};
    for (unsigned i = 0; i < 200 && !find.Window; ++i) {
        EnumWindows(find_popup, (LPARAM)&find);
        if (!find.Window)
            Sleep(10);
    }
    return find.Window;
}

static DWORD WINAPI drive_menu(void *unused)
{
    HWND dialog = dialog_window();
    if (!dialog) {
        check(FALSE, "customized dialog appears");
        return 1;
    }
    check(TRUE, "customized dialog appears");
    FIND button = {.Class = L"Button", .Text = menu_label};
    EnumChildWindows(dialog, find_child, (LPARAM)&button);
    check(button.Window != nullptr, "menu control appears as its named button");
    if (!button.Window)
        return 1;
    PostMessageW(button.Window, BM_CLICK, 0, 0);
    HWND popup = menu_window();
    check(popup != nullptr, "pressing the menu button drops a real popup menu");
    if (!popup)
        return 1;
    SetForegroundWindow(popup);
    Sleep(50);
    RECT area = {0};
    GetWindowRect(popup, &area);
    BOOL one = area.bottom - area.top <= 40 && area.right > area.left;
    check(one, "popup is one item high after the other was dropped");
    if (!one) {
        dump_windows(GetCurrentProcessId());
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
        return 1;
    }
    int screen_x = (area.left + area.right) / 2, screen_y = (area.top + area.bottom) / 2;
    int client_x = (area.right - area.left) / 2, client_y = (area.bottom - area.top) / 2;
    SetCursorPos(screen_x, screen_y);
    Sleep(20);
    PostMessageW(popup, WM_MOUSEMOVE, 0, MAKELPARAM(screen_x, screen_y));
    PostMessageW(popup, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(screen_x, screen_y));
    PostMessageW(popup, WM_LBUTTONUP, 0, MAKELPARAM(screen_x, screen_y));
    BOOL closed = FALSE;
    for (unsigned i = 0; i < 200 && !closed; ++i) {
        closed = !IsWindow(dialog);
        if (!closed)
            Sleep(10);
    }
    if (!closed) {
        popup = menu_window();
        if (popup) {
            SetCursorPos(area.left + client_x, area.top + client_y);
            Sleep(20);
            PostMessageW(popup, WM_MOUSEMOVE, 0, MAKELPARAM(client_x, client_y));
            PostMessageW(popup, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(client_x, client_y));
            PostMessageW(popup, WM_LBUTTONUP, 0, MAKELPARAM(client_x, client_y));
            Sleep(200);
        }
    }
    closed = !IsWindow(dialog);
    if (!closed) {
        popup = menu_window();
        if (popup) {
            PostMessageW(popup, WM_KEYDOWN, VK_DOWN, 0);
            PostMessageW(popup, WM_KEYDOWN, VK_RETURN, 0);
        }
        Sleep(200);
    }
    if (IsWindow(dialog)) {
        check(FALSE, "menu selection closes the dialog");
        PostMessageW(dialog, WM_COMMAND, IDCANCEL, 0);
        return 1;
    }
    return 0;
}

void mainCRTStartup(void)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IFileDialog *dialog = nullptr;
    HRESULT hr = CoCreateInstance(&CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog,
                                  (void **)&dialog);
    check(hr == S_OK && dialog, "FileOpenDialog activation");
    if (!dialog)
        ExitProcess(1);
    dialog->lpVtbl->SetTitle(dialog, title);
    IFileDialogCustomize *customize = nullptr;
    check(dialog->lpVtbl->QueryInterface(dialog, &IID_IFileDialogCustomize, (void **)&customize) == S_OK &&
              customize,
          "customize interface");
    if (!customize)
        ExitProcess(1);
    check(customize->lpVtbl->AddMenu(customize, 500, menu_label) == S_OK, "add menu button");
    check(customize->lpVtbl->AddControlItem(customize, 500, 1, L"Removed") == S_OK &&
              customize->lpVtbl->AddControlItem(customize, 500, 2, L"Kept") == S_OK,
          "add two menu items");
    check(customize->lpVtbl->RemoveControlItem(customize, 500, 1) == S_OK,
          "drop the first menu item before showing");
    LISTENER listener = {.Events = {&g_events}, .Controls = {&g_controls}, .References = 1, .Dialog = dialog};
    DWORD cookie = 0;
    check(dialog->lpVtbl->Advise(dialog, (IFileDialogEvents *)&listener.Events, &cookie) == S_OK,
          "listen for item selection");
    HANDLE watcher = CreateThread(nullptr, 0, drive_menu, nullptr, 0, nullptr);
    check(watcher != nullptr, "start menu driver");
    hr = dialog->lpVtbl->Show(dialog, nullptr);
    check(hr == E_ACCESSDENIED, "selected menu item ends the dialog");
    check(listener.Selected && listener.Picked == 2, "the surviving menu item is the one selected");
    if (watcher) {
        WaitForSingleObject(watcher, 5000);
        CloseHandle(watcher);
    }
    check(dialog->lpVtbl->Unadvise(dialog, cookie) == S_OK, "unadvise menu listener");
    customize->lpVtbl->Release(customize);
    dialog->lpVtbl->Release(dialog);
    CoUninitialize();
    check(!failures, "BATCH9D MENU DROP REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
