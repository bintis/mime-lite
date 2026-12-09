#include <mime/win32/winbase.h>

static ULONGLONG read_tsc(void)
{
    DWORD low, high;
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    return ((ULONGLONG)high << 32) | low;
}

void mainCRTStartup(void)
{
    HKEY key = nullptr;
    DWORD mhz = 0, size = sizeof(mhz), type = 0;
    LSTATUS status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                                   0, KEY_QUERY_VALUE, &key);
    if (!status) {
        status = RegQueryValueExW(key, L"~MHz", nullptr, &type, (BYTE *)&mhz, &size);
        RegCloseKey(key);
    }
    BOOL ok = !status && type == REG_DWORD && size == sizeof(mhz) && mhz > 100;
    SYSTEM_INFO system;
    GetNativeSystemInfo(&system);
    if (ok && system.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64) {
        LARGE_INTEGER start, finish, rate;
        QueryPerformanceFrequency(&rate);
        QueryPerformanceCounter(&start);
        ULONGLONG before = read_tsc();
        Sleep(20);
        ULONGLONG after = read_tsc();
        QueryPerformanceCounter(&finish);
        ULONGLONG elapsed = (ULONGLONG)(finish.QuadPart - start.QuadPart);
        ULONGLONG expected = (ULONGLONG)mhz * 1000000 * elapsed;
        ULONGLONG measured = (after - before) * (ULONGLONG)rate.QuadPart;
        ok = elapsed && measured * 5 >= expected * 4 && measured * 5 <= expected * 6;
    }
    PCSTR result = ok ? "REGRESSION PASS processor-frequency\r\n" : "REGRESSION FAIL processor-frequency\r\n";
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), result, lstrlenA(result), &written, nullptr);
    ExitProcess(!ok);
}
