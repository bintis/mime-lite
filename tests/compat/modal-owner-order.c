#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

static HWND owner;
static unsigned failures;
static int disable_notifications, enable_notifications;
static const UINT verify_input = WM_APP + 1;

static void check(BOOL ok, const char *text)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, text, lstrlenA(text), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

static BOOL CALLBACK disable_owned(HWND window, LPARAM parent)
{
    if (GetWindow(window, GW_OWNER) == (HWND)parent)
        EnableWindow(window, FALSE);
    return TRUE;
}

static LRESULT CALLBACK owner_proc(HWND window, UINT message, WPARAM enabled, LPARAM lparam)
{
    if (message == WM_ENABLE) {
        if (enabled)
            enable_notifications++;
        else {
            disable_notifications++;
            EnumWindows(disable_owned, (LPARAM)window);
        }
    }
    return DefWindowProcW(window, message, enabled, lparam);
}

static INT_PTR CALLBACK dialog_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_INITDIALOG) {
        check(!IsWindowEnabled(owner), "owner is disabled during modal initialization");
        PostMessageW(window, verify_input, 0, 0);
        return TRUE;
    }
    if (message == verify_input) {
        check(IsWindowEnabled(window), "owner's WM_ENABLE callback leaves the new modal dialog interactive");
        EndDialog(window, IDOK);
        return TRUE;
    }
    return FALSE;
}

void mainCRTStartup(void)
{
    const DWORD style = WS_POPUP | WS_VISIBLE | WS_CAPTION | DS_MODALFRAME;
    const WORD template[] = {
        LOWORD(style), HIWORD(style), 0, 0, 0, 0, 0, 90, 40,
        0, 0, 'M', 'o', 'd', 'a', 'l', 0
    };
    HINSTANCE mod = GetModuleHandleW(nullptr);
    const WNDCLASSW cls = {.lpfnWndProc = owner_proc, .hInstance = mod, .lpszClassName = L"ModalOwnerTest"};
    RegisterClassW(&cls);
    owner = CreateWindowExW(0, cls.lpszClassName, L"Owner", WS_OVERLAPPEDWINDOW,
                           0, 0, 120, 80, nullptr, nullptr, mod, nullptr);
    check(owner != nullptr, "create modal owner");
    if (owner) {
        check(DialogBoxIndirectParamW(mod, (LPCDLGTEMPLATEW)template, owner, dialog_proc, 0) == IDOK,
              "modal dialog returns its result");
        check(IsWindowEnabled(owner) && disable_notifications == 1 && enable_notifications == 1,
              "owner is re-enabled exactly once after the modal dialog");

        EnableWindow(owner, FALSE);
        check(DialogBoxIndirectParamW(mod, (LPCDLGTEMPLATEW)template, owner, dialog_proc, 0) == IDOK,
              "modal dialog runs with an already disabled owner");
        check(!IsWindowEnabled(owner) && disable_notifications == 2 && enable_notifications == 1,
              "closing a modal dialog does not enable an already disabled owner");
        DestroyWindow(owner);
    }
    if (!failures)
        check(TRUE, "REGRESSION PASS modal-owner-order");
    ExitProcess(failures ? 1 : 0);
}
