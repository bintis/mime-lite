#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/shellscalingapi.h>

/*
 * GetCurrentDpiInfo, the private gdi32 export behind shcore's GetScaleFactorForMonitor and GetScaleFactorForDevice: its
 * 0x60 bytes carry the scale of a monitor in percent at 8, which must not be 0, and must agree with the dpi of the
 * monitor. A monitor handle that is not one fails with ERROR_INVALID_HANDLE. Nothing is changed.
 */

typedef BOOL(WINAPI *GET_CURRENT_DPI_INFO)(HMONITOR monitor, void *info);

static unsigned failures;

static void report(BOOL ok, const char *text)
{
    DWORD count = 0, written;
    while (text[count]) count++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), text, count, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &written, 0);
    failures += !ok;
}

void mainCRTStartup(void)
{
    SetThreadDpiAwarenessContext((DPI_AWARENESS_CONTEXT)(LONG_PTR)-4);
    POINT origin = {0, 0};
    HMONITOR monitor = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {.cbSize = sizeof(mi)};
    UINT dpi_x = 0, dpi_y = 0;
    if (!monitor || !GetMonitorInfoW(monitor, &mi) || FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpi_x, &dpi_y)))
        ExitProcess(2);
    ULONG expected = (dpi_x * 100 + 48) / 96;

    GET_CURRENT_DPI_INFO get = (GET_CURRENT_DPI_INFO)GetProcAddress(LoadLibraryW(L"gdi32.dll"), "GetCurrentDpiInfo");
    report(get != 0, "gdi32 exports GetCurrentDpiInfo");
    if (get) {
        ULONG info[24] = {};
        report(get(monitor, info), "GetCurrentDpiInfo succeeds for the primary monitor");
        report(info[2] != 0, "the scale at offset 8 is not 0");
        report(info[2] == expected, "the scale at offset 8 is the percent of the effective dpi of the monitor");
        report(info[3] == expected, "the recommended scale at offset 0xc is the same percent");
        report(info[8] == (ULONG)(mi.rcMonitor.right - mi.rcMonitor.left) &&
                   info[9] == (ULONG)(mi.rcMonitor.bottom - mi.rcMonitor.top),
               "the pixels at offset 0x20 are the size of the monitor");
        report(info[16] == 200, "offset 0x40 holds 200 as win32kbase writes it");
        ULONG bad[24] = {};
        SetLastError(0);
        report(!get((HMONITOR)(ULONG_PTR)0x7FFF1234, bad) && GetLastError() == ERROR_INVALID_HANDLE && !bad[2],
               "a monitor handle that is not one fails with ERROR_INVALID_HANDLE");
    }

    DEVICE_SCALE_FACTOR scale = (DEVICE_SCALE_FACTOR)0;
    report(SUCCEEDED(GetScaleFactorForMonitor(monitor, &scale)) && scale >= SCALE_100_PERCENT,
           "GetScaleFactorForMonitor gives at least 100 percent");
    report(dpi_x <= 96 || scale > SCALE_100_PERCENT, "a scaled monitor gives more than 100 percent");
    report(GetScaleFactorForDevice(DEVICE_PRIMARY) >= SCALE_100_PERCENT, "GetScaleFactorForDevice gives at least 100 percent");

    DWORD written;
    WriteFile(GetStdHandle((DWORD)-11), failures ? "DPI INFO REGRESSION FAIL\r\n" : "DPI INFO REGRESSION PASS\r\n",
              26, &written, 0);
    ExitProcess(failures ? 1 : 0);
}
