#include <mime/win32/commdlg.h>
#include <mime/win32/winspool.h>

enum { PAPER_COMBO_ID = 1137 };
static unsigned failures;
static HWND setup_dialog;
static UINT_PTR timer;

static void check(BOOL ok, const char *message)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD written;
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, message, lstrlenA(message), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

static BOOL CALLBACK dismiss_warning(HWND window, LPARAM unused)
{
    if (GetWindow(window, GW_OWNER) == setup_dialog)
        PostMessageW(window, WM_COMMAND, IDCANCEL, 0);
    return TRUE;
}

static void CALLBACK cancel_stalled_setup(HWND window, UINT message, UINT_PTR id, DWORD time)
{
    KillTimer(nullptr, id);
    timer = 0;
    check(FALSE, "page setup did not accept the valid custom template");
    EnumWindows(dismiss_warning, 0);
    PostMessageW(setup_dialog, WM_COMMAND, IDCANCEL, 0);
}

static UINT_PTR CALLBACK setup_hook(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message != WM_INITDIALOG)
        return FALSE;
    setup_dialog = window;
    HWND combo = GetDlgItem(window, PAPER_COMBO_ID);
    LRESULT selected = SendMessageW(combo, CB_GETCURSEL, 0, 0);
    LRESULT a4 = SendMessageW(combo, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)L"A4");
    check(selected != CB_ERR && SendMessageW(combo, CB_GETITEMDATA, selected, 0) == DMPAPER_A3,
          "sorted paper control starts at A3 with its paper identifier");
    check(a4 != CB_ERR && SendMessageW(combo, CB_GETITEMDATA, a4, 0) == DMPAPER_A4,
          "sorted A4 entry stores its paper identifier");
    if (a4 != CB_ERR) {
        SendMessageW(combo, CB_SETCURSEL, a4, 0);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(PAPER_COMBO_ID, CBN_SELCHANGE), (LPARAM)combo);
    }
    timer = SetTimer(nullptr, 0, 800, cancel_stalled_setup);
    PostMessageW(window, WM_COMMAND, timer ? IDOK : IDCANCEL, 0);
    return TRUE;
}

/* An application-supplied template with a sorted paper list and no standard margin edits. */
static HGLOBAL make_template(void)
{
    const DWORD style = WS_POPUP | WS_CAPTION | DS_MODALFRAME;
    const DWORD combo_style = WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | CBS_HASSTRINGS | CBS_SORT;
    const WORD contents[] = {
        LOWORD(style), HIWORD(style), 0, 0, 1, 0, 0, 140, 52,
        0, 0, 'P', 'a', 'g', 'e', ' ', 'S', 'e', 't', 'u', 'p', 0,
        LOWORD(combo_style), HIWORD(combo_style), 0, 0, 8, 8, 100, 42, PAPER_COMBO_ID,
        0xffff, 0x0085, 0, 0
    };
    HGLOBAL resource = GlobalAlloc(GMEM_FIXED, sizeof(contents));
    WORD *destination = GlobalLock(resource);
    if (!destination)
        return nullptr;
    for (unsigned i = 0; i < ARRAYSIZE(contents); i++)
        destination[i] = contents[i];
    GlobalUnlock(resource);
    return resource;
}

void mainCRTStartup(void)
{
    PAGESETUPDLGW setup = {.lStructSize = sizeof(setup), .Flags = PSD_RETURNDEFAULT};
    check(PageSetupDlgW(&setup), "retrieve default printer settings");
    DEVMODEW *mode = GlobalLock(setup.hDevMode);
    HGLOBAL layout = make_template();
    check(mode && layout, "prepare A3 printer settings and the custom template");
    if (mode && layout) {
        mode->dmFields |= DM_PAPERSIZE | DM_ORIENTATION | DM_FORMNAME;
        mode->dmPaperSize = DMPAPER_A3;
        mode->dmOrientation = DMORIENT_LANDSCAPE;
        lstrcpyW(mode->dmFormName, L"A3");
        GlobalUnlock(setup.hDevMode);
        setup.Flags = PSD_ENABLEPAGESETUPTEMPLATEHANDLE | PSD_ENABLEPAGESETUPHOOK |
                      PSD_INHUNDREDTHSOFMILLIMETERS | PSD_MARGINS;
        setup.rtMargin = (RECT){100, 120, 140, 160};
        setup.hPageSetupTemplate = layout;
        setup.lpfnPageSetupHook = setup_hook;
        BOOL accepted = PageSetupDlgW(&setup);
        if (timer)
            KillTimer(nullptr, timer);
        check(accepted, "custom page setup accepts stored margins with no edit controls");
        if (accepted) {
            mode = GlobalLock(setup.hDevMode);
            check(mode && mode->dmPaperSize == DMPAPER_A4 && !lstrcmpW(mode->dmFormName, L"A4") &&
                      mode->dmOrientation == DMORIENT_LANDSCAPE && setup.ptPaperSize.x == 29700 &&
                      setup.ptPaperSize.y == 21000,
                  "accepting the sorted control returns A4 landscape");
            if (mode)
                GlobalUnlock(setup.hDevMode);
            check(setup.rtMargin.left == 100 && setup.rtMargin.top == 120 &&
                      setup.rtMargin.right == 140 && setup.rtMargin.bottom == 160,
                  "missing edit controls preserve all caller margins");
        }
    }
    if (layout)
        GlobalFree(layout);
    if (setup.hDevMode)
        GlobalFree(setup.hDevMode);
    if (setup.hDevNames)
        GlobalFree(setup.hDevNames);
    if (!failures)
        check(TRUE, "REGRESSION PASS pagesetup-custom-template");
    ExitProcess(failures ? 1 : 0);
}
