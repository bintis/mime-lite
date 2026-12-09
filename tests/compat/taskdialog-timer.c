/* Reproduce the drawing-font warning countdown without keyboard focus. */
#include <mime/win32/winbase.h>
#include <mime/win32/commctrl.h>

enum { Proceed = 42, Other = 43 };

typedef struct TEST {
    BOOL direct, sent, forced;
    int notified;
} TEST;

static HRESULT CALLBACK callback(HWND dialog, UINT event, WPARAM elapsed, LPARAM parameter, LONG_PTR data)
{
    TEST *test = (TEST *)data;
    if (event == TDN_TIMER && elapsed >= 250 && !test->sent) {
        SetFocus(nullptr);
        test->sent = TRUE;
        if (test->direct)
            SendMessageW(dialog, WM_KEYDOWN, VK_RETURN, 0);
        else
            PostMessageW(dialog, WM_KEYDOWN, VK_RETURN, 0);
    } else if (event == TDN_TIMER && elapsed >= 1500) {
        test->forced = TRUE;
        PostMessageW(dialog, TDM_CLICK_BUTTON, Other, 0);
    } else if (event == TDN_BUTTON_CLICKED) {
        test->notified = (int)elapsed;
    }
    return S_OK;
}

static BOOL countdown(BOOL direct)
{
    TEST test = {.direct = direct};
    TASKDIALOG_BUTTON buttons[] = {{Other, L"Keep open"}, {Proceed, L"Continue"}};
    TASKDIALOGCONFIG config = {.cbSize = sizeof(config),
                               .dwFlags = TDF_CALLBACK_TIMER | TDF_NO_SET_FOREGROUND | TDF_USE_COMMAND_LINKS,
                               .pszWindowTitle = L"Countdown regression",
                               .pszExpandedInformation = L"An expando comes before the default button",
                               .cButtons = 2, .pButtons = buttons, .nDefaultButton = Proceed,
                               .pfCallback = callback, .lpCallbackData = (LONG_PTR)&test};
    int result = 0;
    HRESULT status = TaskDialogIndirect(&config, &result, nullptr, nullptr);
    return status == S_OK && test.sent && !test.forced && result == Proceed && test.notified == Proceed;
}

static void report(const char *text)
{
    DWORD length = 0, written;
    while (text[length])
        length++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, length, &written, nullptr);
}

void mainCRTStartup(void)
{
    BOOL direct = countdown(TRUE);
    BOOL posted = countdown(FALSE);
    report(direct ? "PASS direct VK_RETURN selects the default command link\r\n"
                  : "FAIL direct VK_RETURN selects the default command link\r\n");
    report(posted ? "PASS posted VK_RETURN selects the default command link\r\n"
                  : "FAIL posted VK_RETURN selects the default command link\r\n");
    if (direct && posted)
        report("REGRESSION PASS\r\n");
    ExitProcess(!(direct && posted));
}
