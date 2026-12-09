#include <mime/win32/pdh.h>

int _fltused = 0x9875;

static void write_str(HANDLE out, const char *s)
{
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(out, s, n, &w, nullptr);
}

static void fail(HANDLE out, const char *msg)
{
    write_str(out, "FAIL: ");
    write_str(out, msg);
    write_str(out, "\n");
    ExitProcess(1);
}

void mainCRTStartup(void)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);

    /* 1. Direct PdhFormatFromRawValue check for inverse timer sampling skew (d_count > d_base). */
    PDH_RAW_COUNTER prev = {.CStatus = PDH_CSTATUS_VALID_DATA, .FirstValue = 1000000000ll, .SecondValue = 1000000000ll, .MultiCount = 1};
    PDH_RAW_COUNTER curr = {.CStatus = PDH_CSTATUS_VALID_DATA, .FirstValue = 1600151429ll, .SecondValue = 1600000000ll, .MultiCount = 1};
    PDH_FMT_COUNTERVALUE val = {};
    PDH_STATUS st = PdhFormatFromRawValue(PERF_100NSEC_TIMER_INV, PDH_FMT_DOUBLE, nullptr, &curr, &prev, &val);
    if (st != ERROR_SUCCESS || val.CStatus != PDH_CSTATUS_VALID_DATA)
        fail(out, "PdhFormatFromRawValue skewed inverse timer failed");
    if (val.doubleValue < 0.0 || val.doubleValue > 100.0)
        fail(out, "PdhFormatFromRawValue skewed inverse timer out of [0, 100]");
    if (val.doubleValue != 0.0)
        fail(out, "PdhFormatFromRawValue skewed inverse timer did not clamp to 0.0");

    /* Normal 25% busy check. */
    curr.FirstValue = 1000000750ll;
    curr.SecondValue = 1000001000ll;
    st = PdhFormatFromRawValue(PERF_100NSEC_TIMER_INV, PDH_FMT_DOUBLE, nullptr, &curr, &prev, &val);
    if (st != ERROR_SUCCESS || val.doubleValue < 24.9 || val.doubleValue > 25.1)
        fail(out, "PdhFormatFromRawValue normal 25% check failed");

    /* 2. HKEY_PERFORMANCE_DATA PerfTime100nSec must advance across a short 3ms sleep (< 15.625ms tick). */
#pragma pack(push, 8)
    typedef struct {
        WCHAR Signature[4];
        DWORD LittleEndian, Version, Revision, TotalByteLength, HeaderLength, NumObjectTypes;
        LONG DefaultObject;
        SYSTEMTIME SystemTime;
        LARGE_INTEGER PerfTime, PerfFreq, PerfTime100nSec;
    } TEST_PERF_BLOCK;
#pragma pack(pop)
    static BYTE buf1[65536], buf2[65536];
    DWORD sz1 = sizeof(buf1), sz2 = sizeof(buf2), tp = 0;
    if (RegQueryValueExW(HKEY_PERFORMANCE_DATA, L"Global", nullptr, &tp, buf1, &sz1) != ERROR_SUCCESS)
        fail(out, "RegQueryValueExW Global #1 failed");
    Sleep(3);
    if (RegQueryValueExW(HKEY_PERFORMANCE_DATA, L"Global", nullptr, &tp, buf2, &sz2) != ERROR_SUCCESS)
        fail(out, "RegQueryValueExW Global #2 failed");
    LONGLONG t1 = ((const TEST_PERF_BLOCK *)buf1)->PerfTime100nSec.QuadPart;
    LONGLONG t2 = ((const TEST_PERF_BLOCK *)buf2)->PerfTime100nSec.QuadPart;
    if (t2 <= t1)
        fail(out, "PerfTime100nSec did not advance over 3ms sleep");

    /* 3. Live PdhOpenQueryW + \Processor(_Total)\% Processor Time across short & medium intervals. */
    PDH_HQUERY q = nullptr;
    PDH_HCOUNTER c = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS)
        fail(out, "PdhOpenQueryW failed");
    if (PdhAddEnglishCounterW(q, L"\\Processor(_Total)\\% Processor Time", 0, &c) != ERROR_SUCCESS)
        fail(out, "PdhAddEnglishCounterW failed");
    if (PdhCollectQueryData(q) != ERROR_SUCCESS)
        fail(out, "PdhCollectQueryData initial failed");
    for (int i = 0; i < 20; i++) {
        Sleep(i < 10 ? 4 : 20);
        if (PdhCollectQueryData(q) != ERROR_SUCCESS)
            fail(out, "PdhCollectQueryData sample failed");
        PDH_FMT_COUNTERVALUE cv = {};
        st = PdhGetFormattedCounterValue(c, PDH_FMT_DOUBLE, nullptr, &cv);
        if (st != ERROR_SUCCESS || (cv.CStatus != PDH_CSTATUS_VALID_DATA && cv.CStatus != PDH_CSTATUS_NEW_DATA))
            fail(out, "PdhGetFormattedCounterValue failed");
        if (cv.doubleValue < 0.0 || cv.doubleValue > 100.0)
            fail(out, "PdhGetFormattedCounterValue % Processor Time out of [0, 100]");
    }
    PdhCloseQuery(q);

    write_str(out, "PDH PROCESSOR TIME REGRESSION PASS\n");
    ExitProcess(0);
}
