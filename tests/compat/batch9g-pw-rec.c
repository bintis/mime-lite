/* Private PipeWire capture/recording client fixture for 9G dc72d18b. */
#include <mime/win32/mmsystem.h>
#include <mime/win32/winbase.h>

static unsigned failures;
static void check(BOOL ok, const char *s)
{
    HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(o, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(o, s, lstrlenA(s), nullptr, nullptr);
    WriteFile(o, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

static const WCHAR *next_arg(const WCHAR *p, WCHAR *out, DWORD cap)
{
    while (*p == L' ' || *p == L'\t') p++;
    if (!*p) { out[0] = 0; return p; }
    DWORD n = 0;
    if (*p == L'"') {
        p++;
        while (*p && *p != L'"') { if (n + 1 < cap) out[n++] = *p; p++; }
        if (*p == L'"') p++;
    } else {
        while (*p && *p != L' ' && *p != L'\t') { if (n + 1 < cap) out[n++] = *p; p++; }
    }
    out[n] = 0;
    return p;
}

void mainCRTStartup(void)
{
    WCHAR exe[260], ready_path[260], stop_path[260];
    const WCHAR *cmd = GetCommandLineW();
    cmd = next_arg(cmd, exe, 260);
    cmd = next_arg(cmd, ready_path, 260);
    cmd = next_arg(cmd, stop_path, 260);

    check(waveInGetNumDevs() > 0, "waveInGetNumDevs > 0");
    WAVEFORMATEX fmt = {WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
    static short bufs[2][4800 * 2];
    WAVEHDR hdrs[2] = {{0}, {0}};

    HWAVEIN wi = nullptr;
    MMRESULT r = waveInOpen(&wi, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL);
    check(r == 0 && wi != nullptr, "waveInOpen succeeds");
    int peak = 0;
    DWORD total_bytes = 0;
    if (!r && wi) {
        for (int i = 0; i < 2; i++) {
            hdrs[i].lpData = (LPSTR)bufs[i];
            hdrs[i].dwBufferLength = sizeof(bufs[i]);
            check(waveInPrepareHeader(wi, &hdrs[i], sizeof(WAVEHDR)) == 0, "waveInPrepareHeader");
            check(waveInAddBuffer(wi, &hdrs[i], sizeof(WAVEHDR)) == 0, "waveInAddBuffer");
        }
        check(waveInStart(wi) == 0, "waveInStart succeeds");

        if (ready_path[0]) {
            HANDLE f = CreateFileW(ready_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
            if (f != INVALID_HANDLE_VALUE) {
                DWORD wr = 0;
                WriteFile(f, "READY\n", 6, &wr, nullptr);
                CloseHandle(f);
            }
        }

        /* Collect recorded audio until stop flag (and at least one non-zero buffer) */
        for (int t = 0; t < 300; t++) {
            for (int i = 0; i < 2; i++) {
                if (hdrs[i].dwFlags & WHDR_DONE) {
                    DWORD n = hdrs[i].dwBytesRecorded / 2;
                    total_bytes += hdrs[i].dwBytesRecorded;
                    for (DWORD k = 0; k < n; k++) {
                        int v = bufs[i][k];
                        if (v < 0) v = -v;
                        if (v > peak) peak = v;
                    }
                    hdrs[i].dwFlags &= ~WHDR_DONE;
                    hdrs[i].dwBytesRecorded = 0;
                    waveInAddBuffer(wi, &hdrs[i], sizeof(WAVEHDR));
                }
            }
            if (peak > 500 && stop_path[0] && GetFileAttributesW(stop_path) != INVALID_FILE_ATTRIBUTES)
                break;
            Sleep(50);
        }

        check(waveInStop(wi) == 0, "waveInStop");
        check(waveInReset(wi) == 0, "waveInReset");
        for (int i = 0; i < 2; i++)
            check(waveInUnprepareHeader(wi, &hdrs[i], sizeof(WAVEHDR)) == 0, "waveInUnprepareHeader");
        check(waveInClose(wi) == 0, "waveInClose");
    }
    check(total_bytes > 0, "recorded non-zero byte count from PipeWire source");
    check(peak > 500, "recorded real non-zero PCM signal amplitude (>500) from PipeWire source");
    check(!failures, "BATCH9G PW REC PASS");
    ExitProcess(failures ? 1 : 0);
}
