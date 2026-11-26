#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>

static void require(BOOL ok, const char *message)
{
    if (ok)
        return;
    char line[160];
    int length = wsprintfA(line, "FAIL %s\r\n", message);
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, length, nullptr, nullptr);
    ExitProcess(1);
}

void mainCRTStartup(void)
{
    POINT origin = {0, 0};
    MONITORINFO monitor = {sizeof(monitor)};
    require(GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &monitor), "monitor info");
    const RECT work = monitor.rcWork;
    POINT anchor = {work.left + 240, work.top + 240};
    const SIZE size = {100, 60};
    RECT actual;
    require(CalculatePopupWindowPosition(&anchor, &size, TPM_CENTERALIGN | TPM_VCENTERALIGN, nullptr, &actual),
            "center alignment succeeds");
    require(actual.left == anchor.x - 50 && actual.top == anchor.y - 30 &&
            actual.right == anchor.x + 50 && actual.bottom == anchor.y + 30, "center alignment");

    RECT excluded = {anchor.x - 20, anchor.y - 10, anchor.x + 20, anchor.y + 10};
    require(CalculatePopupWindowPosition(&anchor, &size, TPM_HORIZONTAL, &excluded, &actual) &&
            actual.left == anchor.x && actual.top == excluded.bottom, "horizontal priority");
    require(CalculatePopupWindowPosition(&anchor, &size, TPM_VERTICAL, &excluded, &actual) &&
            actual.left == excluded.right && actual.top == anchor.y, "vertical priority");

    POINT corner = {work.right - 1, work.bottom - 1};
    require(CalculatePopupWindowPosition(&corner, &size, TPM_WORKAREA, nullptr, &actual) &&
            actual.right == work.right && actual.bottom == work.bottom &&
            actual.right - actual.left == size.cx && actual.bottom - actual.top == size.cy, "work area constraint");
    require(!CalculatePopupWindowPosition(nullptr, &size, 0, nullptr, &actual) &&
            GetLastError() == ERROR_INVALID_PARAMETER, "invalid anchor");

    static const char pass[] = "REGRESSION PASS popup window position\r\n";
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), pass, sizeof(pass) - 1, nullptr, nullptr);
    ExitProcess(0);
}
