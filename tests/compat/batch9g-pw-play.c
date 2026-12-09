/* Private PipeWire playback client fixture for 9G dc72d18b. */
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

    check(waveOutGetNumDevs() > 0, "waveOutGetNumDevs > 0");
    WAVEFORMATEX fmt = {WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
    static short samples[4800 * 2];
    for (unsigned i = 0; i < 4800; i++)
        samples[i * 2] = samples[i * 2 + 1] = (short)((i % 96 < 48) ? 2000 : -2000);

    HWAVEOUT w = nullptr;
    MMRESULT r = waveOutOpen(&w, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL);
    check(r == 0 && w != nullptr, "waveOutOpen succeeds");
    if (!r && w) {
        WAVEHDR hdr = {0};
        hdr.lpData = (LPSTR)samples;
        hdr.dwBufferLength = sizeof(samples);
        check(waveOutPrepareHeader(w, &hdr, sizeof(hdr)) == 0, "waveOutPrepareHeader");
        check(waveOutWrite(w, &hdr, sizeof(hdr)) == 0, "waveOutWrite");

        if (ready_path[0]) {
            HANDLE f = CreateFileW(ready_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
            if (f != INVALID_HANDLE_VALUE) {
                DWORD wr = 0;
                WriteFile(f, "READY\n", 6, &wr, nullptr);
                CloseHandle(f);
            }
        }
        /* Keep stream open until host signals stop (up to 15s), keeping buffer fed */
        for (int t = 0; t < 300; t++) {
            if (stop_path[0] && GetFileAttributesW(stop_path) != INVALID_FILE_ATTRIBUTES)
                break;
            if (hdr.dwFlags & WHDR_DONE) {
                hdr.dwFlags &= ~WHDR_DONE;
                waveOutWrite(w, &hdr, sizeof(hdr));
            }
            Sleep(50);
        }
        check(waveOutReset(w) == 0, "waveOutReset");
        check(waveOutUnprepareHeader(w, &hdr, sizeof(hdr)) == 0, "waveOutUnprepareHeader");
        check(waveOutClose(w) == 0, "waveOutClose");
    }
    check(!failures, "BATCH9G PW PLAY PASS");
    ExitProcess(failures ? 1 : 0);
}
