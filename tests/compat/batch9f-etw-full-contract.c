#include <mime/win32/winbase.h>
#include <stddef.h>
#include "support/batch9/etw-layout.h"

DECLSPEC_IMPORT ULONGLONG WINAPI GetTickCount64(void);

DECLSPEC_IMPORT ULONG WINAPI StartTraceW(ULONGLONG *, LPCWSTR, EVENT_TRACE_PROPERTIES_ *);
DECLSPEC_IMPORT ULONG WINAPI ControlTraceW(ULONGLONG, LPCWSTR, EVENT_TRACE_PROPERTIES_ *, ULONG);
DECLSPEC_IMPORT ULONG WINAPI UpdateTraceW(ULONGLONG, LPCWSTR, EVENT_TRACE_PROPERTIES_ *);
DECLSPEC_IMPORT ULONG WINAPI FlushTraceW(ULONGLONG, LPCWSTR, EVENT_TRACE_PROPERTIES_ *);
DECLSPEC_IMPORT ULONG WINAPI QueryTraceW(ULONGLONG, LPCWSTR, EVENT_TRACE_PROPERTIES_ *);
DECLSPEC_IMPORT ULONG WINAPI StopTraceW(ULONGLONG, LPCWSTR, EVENT_TRACE_PROPERTIES_ *);
DECLSPEC_IMPORT ULONG WINAPI EnableTraceEx2(ULONGLONG, const GUID *, ULONG, UCHAR, ULONGLONG, ULONGLONG, ULONG, void *);
DECLSPEC_IMPORT ULONG WINAPI EnumerateTraceGuidsEx(ULONG, PVOID, ULONG, PVOID, ULONG, PULONG);
DECLSPEC_IMPORT ULONGLONG WINAPI OpenTraceW(EVENT_TRACE_LOGFILEW_ *);
DECLSPEC_IMPORT ULONG WINAPI ProcessTrace(ULONGLONG *, ULONG, FILETIME *, FILETIME *);
DECLSPEC_IMPORT ULONG WINAPI CloseTrace(ULONGLONG);
DECLSPEC_IMPORT ULONG WINAPI EventRegister(const GUID *, void *, void *, ULONGLONG *);
DECLSPEC_IMPORT ULONG WINAPI EventUnregister(ULONGLONG);
DECLSPEC_IMPORT ULONG WINAPI EventWrite(ULONGLONG, const void *, ULONG, const void *);
DECLSPEC_IMPORT BOOLEAN WINAPI EventEnabled(ULONGLONG, const void *);

typedef struct EVENT_DESC {
    USHORT Id;
    BYTE Version, Channel, Level, Opcode;
    USHORT Task;
    ULONGLONG Keyword;
} EVENT_DESC;

typedef struct EVENT_DATA {
    ULONGLONG Address;
    ULONG Size, Reserved;
} EVENT_DATA;

typedef struct FILTER_DESC {
    ULONGLONG Pointer;
    ULONG Size, Type;
} FILTER_DESC;

typedef struct FILTER_PARAMS {
    ULONG Version, EnableProperty, ControlFlags;
    GUID SourceId;
    const FILTER_DESC *Descriptors;
    ULONG Count;
} FILTER_PARAMS;

typedef struct TRACE_PROPS {
    EVENT_TRACE_PROPERTIES_ p;
    WCHAR name[128];
    WCHAR file[260];
} TRACE_PROPS;

static unsigned g_failures;
static void check(BOOL ok, const char *msg)
{
    char line[320];
    int n = _snprintf(line, sizeof(line), "%s %s\r\n", ok ? "PASS" : "FAIL", msg);
    if (n > 0)
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, (DWORD)n, nullptr, nullptr);
    if (!ok)
        g_failures++;
}

static void init_props(TRACE_PROPS *t, ULONG mode, ULONG buf_kb, ULONG max_file, ULONG flush_timer, LPCWSTR file)
{
    memset(t, 0, sizeof(*t));
    t->p.Wnode.BufferSize = sizeof(*t);
    t->p.Wnode.Flags = 0x20000;
    t->p.Wnode.ClientContext = 2;
    t->p.BufferSize = buf_kb;
    t->p.MinimumBuffers = 2;
    t->p.MaximumBuffers = 8;
    t->p.MaximumFileSize = max_file;
    t->p.LogFileMode = mode;
    t->p.FlushTimer = flush_timer;
    t->p.LoggerNameOffset = (ULONG)offsetof(TRACE_PROPS, name);
    if (file) {
        t->p.LogFileNameOffset = (ULONG)offsetof(TRACE_PROPS, file);
        lstrcpynW(t->file, file, ARRAYSIZE(t->file));
    }
}

/* ---- 1. e8faea54: async enable/capture/disable callback + StopTrace ring drain ---- */
static HANDLE g_cb_ev;
static volatile LONG g_cb_count;
static volatile ULONG g_cb_last_code;
static volatile UCHAR g_cb_last_level;
static volatile ULONGLONG g_cb_last_any;

static void WINAPI enable_cb(const GUID *src, ULONG code, UCHAR level, ULONGLONG any, ULONGLONG all, PVOID filt, PVOID ctx)
{
    (void)src; (void)all; (void)filt; (void)ctx;
    g_cb_last_code = code;
    g_cb_last_level = level;
    g_cb_last_any = any;
    InterlockedIncrement(&g_cb_count);
    SetEvent(g_cb_ev);
}

static volatile LONG g_drain_count;
static volatile LONG g_drain_sum;
static void WINAPI drain_cb(EVENT_RECORD_ *rec)
{
    InterlockedIncrement(&g_drain_count);
    InterlockedExchangeAdd(&g_drain_sum, rec->Id);
}

static DWORD WINAPI proc_thread(PVOID arg)
{
    ULONGLONG h = *(ULONGLONG *)arg;
    return ProcessTrace(&h, 1, nullptr, nullptr);
}

static void test_e8faea54(void)
{
    static const GUID p = {0x61110001, 0x2222, 0x4333, {0x84, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x01}};
    g_cb_ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_cb_count = 0;
    ULONGLONG reg = 0;
    check(EventRegister(&p, enable_cb, nullptr, &reg) == 0 && reg, "e8faea54 register provider with callback");

    TRACE_PROPS tp;
    init_props(&tp, 0x100, 16, 0, 0, nullptr);
    ULONGLONG sess = 0;
    check(StartTraceW(&sess, L"B9EtwLive", &tp.p) == 0 && sess, "e8faea54 start realtime session");

    ResetEvent(g_cb_ev);
    check(EnableTraceEx2(sess, &p, 1, 4, 0xAA, 0, 0, nullptr) == 0, "e8faea54 EnableTraceEx2 enable");
    BOOL got_enable = WaitForSingleObject(g_cb_ev, 1000) == WAIT_OBJECT_0 && g_cb_last_code == 1 &&
                      g_cb_last_level == 4 && g_cb_last_any == 0xAA;
    check(got_enable, "e8faea54 immediate async enable callback without EventEnabled/EventWrite");

    ResetEvent(g_cb_ev);
    check(EnableTraceEx2(sess, &p, 2, 4, 0xAA, 0, 0, nullptr) == 0, "e8faea54 EnableTraceEx2 capture state");
    BOOL got_capture = WaitForSingleObject(g_cb_ev, 1000) == WAIT_OBJECT_0 && g_cb_last_code == 2;
    check(got_capture, "e8faea54 async capture-state callback code=2");

    /* Open realtime consumer, write 5 events, immediately StopTrace, verify ALL 5 drained! */
    EVENT_TRACE_LOGFILEW_ lf = {};
    lf.LoggerName = L"B9EtwLive";
    lf.ProcessTraceMode = 0x10000100;
    lf.EventCallback = drain_cb;
    ULONGLONG cons = OpenTraceW(&lf);
    check(cons != (ULONGLONG)-1, "e8faea54 OpenTraceW realtime");

    DWORD payload_val = 0x55AA1234;
    EVENT_DATA ed = {(ULONG_PTR)&payload_val, sizeof(payload_val), 0};
    for (USHORT id = 1; id <= 5; id++) {
        EVENT_DESC d = {id, 0, 0, 4, 0, 0, 0xAA};
        EventWrite(reg, &d, 1, &ed);
    }
    init_props(&tp, 0x100, 16, 0, 0, nullptr);
    check(StopTraceW(sess, L"B9EtwLive", &tp.p) == 0, "e8faea54 StopTrace before ProcessTrace drains");

    g_drain_count = 0;
    g_drain_sum = 0;
    ULONG st = ProcessTrace(&cons, 1, nullptr, nullptr);
    CloseTrace(cons);
    check(st == 0 && g_drain_count == 5 && g_drain_sum == 15, "e8faea54 StopTrace drains all 5 ring events cleanly");

    BOOL got_disable = (g_cb_last_code == 0) || (WaitForSingleObject(g_cb_ev, 1000) == WAIT_OBJECT_0 && g_cb_last_code == 0);
    check(got_disable, "e8faea54 StopTrace delivers async disable callback code=0");

    EventUnregister(reg);
    CloseHandle(g_cb_ev);
}

/* ---- 2. dcfb89c7: PID, ExecutableName, PackageId filters + PrivateLogger isolation ---- */
static volatile LONG g_file_ev_count;
static volatile USHORT g_file_ev_ids[64];
static void WINAPI collect_cb(EVENT_RECORD_ *rec)
{
    LONG idx = InterlockedIncrement(&g_file_ev_count) - 1;
    if (idx >= 0 && idx < 64)
        g_file_ev_ids[idx] = rec->Id;
}

static ULONG read_etl_events(LPCWSTR path, TRACE_LOGFILE_HEADER_ *hdr_out)
{
    g_file_ev_count = 0;
    memset((void *)g_file_ev_ids, 0, sizeof(g_file_ev_ids));
    EVENT_TRACE_LOGFILEW_ lf = {};
    lf.LogFileName = (LPWSTR)path;
    lf.ProcessTraceMode = 0x10000000;
    lf.EventCallback = collect_cb;
    ULONGLONG c = OpenTraceW(&lf);
    if (c == (ULONGLONG)-1)
        return (ULONG)-1;
    if (hdr_out)
        *hdr_out = lf.LogfileHeader;
    ProcessTrace(&c, 1, nullptr, nullptr);
    CloseTrace(c);
    return (ULONG)g_file_ev_count;
}

static const GUID g_priv_guid = {0x61110002, 0x2222, 0x4333, {0x84, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x02}};

static void child_write_private(void)
{
    ULONGLONG reg = 0;
    if (EventRegister(&g_priv_guid, nullptr, nullptr, &reg))
        ExitProcess(2);
    EVENT_DESC d = {99, 0, 0, 4, 0, 0, 1};
    DWORD v = 0x9999;
    EVENT_DATA ed = {(ULONG_PTR)&v, sizeof(v), 0};
    BOOLEAN en = EventEnabled(reg, &d);
    EventWrite(reg, &d, 1, &ed);
    EventUnregister(reg);
    ExitProcess(en ? 3 : 0);
}

static void test_dcfb89c7(LPCWSTR dir)
{
    static const GUID p = {0x61110003, 0x2222, 0x4333, {0x84, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x03}};
    WCHAR etl[260];
    _snwprintf(etl, ARRAYSIZE(etl), L"%ls\\filter.etl", dir);
    TRACE_PROPS tp;
    init_props(&tp, 0x1, 4, 0, 0, etl);
    ULONGLONG sess = 0, reg = 0;
    check(StartTraceW(&sess, L"B9EtwFilt", &tp.p) == 0, "dcfb89c7 start file session");
    check(EventRegister(&p, nullptr, nullptr, &reg) == 0, "dcfb89c7 register provider");

    DWORD self_pid = GetCurrentProcessId();
    DWORD fake_pid = self_pid + 77777;
    DWORD v = 1;
    EVENT_DATA ed = {(ULONG_PTR)&v, sizeof(v), 0};

    /* PID filter: non-self PID rejected, self PID accepted */
    FILTER_DESC fd = {(ULONG_PTR)&fake_pid, sizeof(fake_pid), 0x80000004};
    FILTER_PARAMS fp = {.Version = 2, .Descriptors = &fd, .Count = 1};
    check(EnableTraceEx2(sess, &p, 1, 5, 0, 0, 0, &fp) == 0, "dcfb89c7 enable with non-self PID filter");
    EVENT_DESC d1 = {11, 0, 0, 4, 0, 0, 1};
    check(!EventEnabled(reg, &d1), "dcfb89c7 non-self PID filter disables provider");
    EventWrite(reg, &d1, 1, &ed);

    fd.Pointer = (ULONG_PTR)&self_pid;
    check(EnableTraceEx2(sess, &p, 1, 5, 0, 0, 0, &fp) == 0, "dcfb89c7 enable with self PID filter");
    EVENT_DESC d2 = {12, 0, 0, 4, 0, 0, 1};
    check(EventEnabled(reg, &d2), "dcfb89c7 self PID filter enables provider");
    EventWrite(reg, &d2, 1, &ed);

    /* Executable name filter */
    WCHAR other_exe[] = L"not_this_process.exe";
    fd.Pointer = (ULONG_PTR)other_exe;
    fd.Size = sizeof(other_exe);
    fd.Type = 0x80000008;
    check(EnableTraceEx2(sess, &p, 1, 5, 0, 0, 0, &fp) == 0, "dcfb89c7 enable with mismatched exe filter");
    EVENT_DESC d3 = {13, 0, 0, 4, 0, 0, 1};
    check(!EventEnabled(reg, &d3), "dcfb89c7 mismatched exe name blocks provider");
    EventWrite(reg, &d3, 1, &ed);

    WCHAR mod[260] = {};
    GetModuleFileNameW(nullptr, mod, ARRAYSIZE(mod));
    LPCWSTR base = mod;
    for (LPCWSTR q = mod; *q; q++)
        if (*q == L'\\' || *q == L'/')
            base = q + 1;
    WCHAR match_list[128];
    _snwprintf(match_list, ARRAYSIZE(match_list), L"dummy.exe;%ls;other.exe", base);
    fd.Pointer = (ULONG_PTR)match_list;
    fd.Size = (ULONG)((lstrlenW(match_list) + 1) * sizeof(WCHAR));
    check(EnableTraceEx2(sess, &p, 1, 5, 0, 0, 0, &fp) == 0, "dcfb89c7 enable with matching exe list");
    EVENT_DESC d4 = {14, 0, 0, 4, 0, 0, 1};
    check(EventEnabled(reg, &d4), "dcfb89c7 matching exe name enables provider");
    EventWrite(reg, &d4, 1, &ed);

    /* Package filter: classic Win32 process does not match package ID */
    WCHAR pkg[] = L"Contoso.App_1.0.0.0_x64__8wekyb3d8bbwe";
    fd.Pointer = (ULONG_PTR)pkg;
    fd.Size = sizeof(pkg);
    fd.Type = 0x80000010;
    check(EnableTraceEx2(sess, &p, 1, 5, 0, 0, 0, &fp) == 0, "dcfb89c7 enable with package ID filter");
    EVENT_DESC d5 = {15, 0, 0, 4, 0, 0, 1};
    check(!EventEnabled(reg, &d5), "dcfb89c7 package ID filter excludes unpackaged process");
    EventWrite(reg, &d5, 1, &ed);

    init_props(&tp, 0x1, 4, 0, 0, nullptr);
    StopTraceW(sess, L"B9EtwFilt", &tp.p);
    EventUnregister(reg);

    ULONG cnt = read_etl_events(etl, nullptr);
    check(cnt == 2 && g_file_ev_ids[0] == 12 && g_file_ev_ids[1] == 14,
          "dcfb89c7 file log contains only PID-matched(12) and exe-matched(14) events");

    /* Private logger: only starter process sees enable & writes */
    WCHAR priv_etl[260];
    _snwprintf(priv_etl, ARRAYSIZE(priv_etl), L"%ls\\private.etl", dir);
    init_props(&tp, 0x801, 4, 0, 0, priv_etl);
    ULONGLONG psess = 0, preg = 0;
    check(StartTraceW(&psess, L"B9EtwPriv", &tp.p) == 0, "dcfb89c7 start private logger");
    check(EnableTraceEx2(psess, &g_priv_guid, 1, 5, 0, 0, 0, nullptr) == 0, "dcfb89c7 enable private logger provider");
    check(EventRegister(&g_priv_guid, nullptr, nullptr, &preg) == 0, "dcfb89c7 register private provider");
    EVENT_DESC dp = {77, 0, 0, 4, 0, 0, 1};
    check(EventEnabled(preg, &dp), "dcfb89c7 private logger enables starter process");
    EventWrite(preg, &dp, 1, &ed);

    /* Spawn child process that tries to write to g_priv_guid */
    WCHAR cmd[320];
    _snwprintf(cmd, ARRAYSIZE(cmd), L"\"%ls\" --child-private", mod);
    STARTUPINFOW si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi = {};
    BOOL ok_child = FALSE;
    if (CreateProcessW(mod, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        DWORD ec = 99;
        ok_child = WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0 &&
                   GetExitCodeProcess(pi.hProcess, &ec) && ec == 0;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    check(ok_child, "dcfb89c7 child process sees private logger as disabled");
    init_props(&tp, 0x801, 4, 0, 0, nullptr);
    StopTraceW(psess, L"B9EtwPriv", &tp.p);
    EventUnregister(preg);
    cnt = read_etl_events(priv_etl, nullptr);
    check(cnt == 1 && g_file_ev_ids[0] == 77, "dcfb89c7 private log contains only starter event(77), not child(99)");
}

/* ---- 3. 5dc9cb5c: GUID bucket ordering, fixed global/meta providers, reg vs pre-enable ---- */
static ULONG calc_bucket(const GUID *g)
{
    const ULONG *d = (const ULONG *)g;
    return (d[0] ^ d[1] ^ d[2] ^ d[3]) & 0x3Fu;
}

static void test_5dc9cb5c(void)
{
    /* Craft GUIDs with known buckets: g_b2a (bucket 2), g_b2b (bucket 2, newer), g_b40 (bucket 40) */
    static const GUID g_b2a = {0x00000002, 0, 0, {0, 0, 0, 0, 0, 0, 0, 0}};
    static const GUID g_b2b = {0x00000042, 0, 0, {0, 0, 0, 0, 0, 0, 0, 0}};
    static const GUID g_b40 = {0x00000028, 0, 0, {0, 0, 0, 0, 0, 0, 0, 0}};
    static const GUID g_pre = {0x00000015, 0, 0, {0, 0, 0, 0, 0, 0, 0, 0}};
    static const GUID g_none = {0x77777777, 0x1111, 0x4222, {0x83, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa}};
    static const GUID g_unlisted = {0x3595ab5c, 0x042a, 0x4c8e, {0xb9, 0x42, 0x2d, 0x05, 0x9b, 0xfe, 0xb1, 0xb1}};
    static const GUID g_fixed0 = {0xd781ca11, 0x61c0, 0x4387, {0xb8, 0x3d, 0xaf, 0x52, 0xd3, 0xd2, 0xdd, 0x6a}};
    static const GUID g_fixed_last = {0x4f061568, 0xe215, 0x499f, {0xab, 0x2e, 0xed, 0xa0, 0xae, 0x89, 0x0a, 0x5b}};

    check(calc_bucket(&g_b2a) == 2 && calc_bucket(&g_b2b) == 2 && calc_bucket(&g_b40) == 40, "5dc9cb5c test GUID buckets");
    ULONGLONG r1 = 0, r2 = 0, r3 = 0, ru = 0;
    EventRegister(&g_b40, nullptr, nullptr, &r3);
    EventRegister(&g_b2a, nullptr, nullptr, &r1);
    EventRegister(&g_b2b, nullptr, nullptr, &r2);
    EventRegister(&g_unlisted, nullptr, nullptr, &ru);

    TRACE_PROPS tp;
    init_props(&tp, 0x100, 16, 0, 0, nullptr);
    ULONGLONG sess = 0;
    StartTraceW(&sess, L"B9EtwEnum", &tp.p);
    EnableTraceEx2(sess, &g_pre, 1, 5, 0x11, 0, 0, nullptr);
    EnableTraceEx2(sess, &g_b2a, 1, 3, 0x22, 0, 0, nullptr);

    ULONG ret = 0;
    GUID list[512];
    ULONG err = EnumerateTraceGuidsEx(0, nullptr, 0, list, sizeof(list), &ret);
    ULONG n = ret / sizeof(GUID);
    int idx_b2a = -1, idx_b2b = -1, idx_b40 = -1, idx_pre = -1, idx_unlisted = -1, idx_f0 = -1, idx_fl = -1;
    for (ULONG i = 0; i < n; i++) {
        if (!memcmp(&list[i], &g_b2a, 16)) idx_b2a = (int)i;
        if (!memcmp(&list[i], &g_b2b, 16)) idx_b2b = (int)i;
        if (!memcmp(&list[i], &g_b40, 16)) idx_b40 = (int)i;
        if (!memcmp(&list[i], &g_pre, 16)) idx_pre = (int)i;
        if (!memcmp(&list[i], &g_unlisted, 16)) idx_unlisted = (int)i;
        if (!memcmp(&list[i], &g_fixed0, 16)) idx_f0 = (int)i;
        if (!memcmp(&list[i], &g_fixed_last, 16)) idx_fl = (int)i;
    }
    check(err == 0 && idx_b2b >= 0 && idx_b2a > idx_b2b && idx_pre > idx_b2a && idx_b40 > idx_pre,
          "5dc9cb5c bucket asc (2 < 21 < 40) and newest-first within bucket 2 (b2b before b2a)");
    check(idx_unlisted == -1 && idx_f0 > idx_b40 && idx_fl == (int)n - 1 && (idx_fl - idx_f0) == 26,
          "5dc9cb5c unlisted excluded and 27 fixed global/meta providers appended");

    /* Class 1 info checks */
    BYTE info[1024];
    err = EnumerateTraceGuidsEx(1, (PVOID)&g_none, sizeof(GUID), info, sizeof(info), &ret);
    check(err == 4200, "5dc9cb5c unknown GUID returns ERROR_WMI_GUID_NOT_FOUND(4200)");

    /* Registered, NOT enabled (g_b40): 1 instance with current PID, 0 enables */
    err = EnumerateTraceGuidsEx(1, (PVOID)&g_b40, sizeof(GUID), info, sizeof(info), &ret);
    check(err == 0 && *(ULONG *)info == 1 && *(ULONG *)(info + 12) == 0 &&
          *(ULONG *)(info + 16) == GetCurrentProcessId(),
          "5dc9cb5c registered-not-enabled GUID shows live PID instance with EnableCount=0");

    /* Enabled, NOT registered (g_pre): 2 pre-enable instances (Pid=0, Flags=2 and Flags=3) */
    err = EnumerateTraceGuidsEx(1, (PVOID)&g_pre, sizeof(GUID), info, sizeof(info), &ret);
    ULONG next_off = *(ULONG *)(info + 8);
    check(err == 0 && *(ULONG *)info == 2 && *(ULONG *)(info + 12) == 1 &&
          *(ULONG *)(info + 16) == 0 && *(ULONG *)(info + 20) == 2 &&
          next_off == 48 && *(ULONG *)(info + 8 + next_off + 12) == 3,
          "5dc9cb5c enabled-not-registered GUID shows 2 pre-enable instances (Flags 2 & 3)");

    /* Registered AND enabled (g_b2a): 3 instances (live PID + 2 pre-enable) */
    err = EnumerateTraceGuidsEx(1, (PVOID)&g_b2a, sizeof(GUID), info, sizeof(info), &ret);
    check(err == 0 && *(ULONG *)info == 3 && *(ULONG *)(info + 12) == 1 &&
          *(ULONG *)(info + 16) == GetCurrentProcessId(),
          "5dc9cb5c registered+enabled GUID shows live PID + 2 pre-enable instances");

    init_props(&tp, 0x100, 16, 0, 0, nullptr);
    StopTraceW(sess, L"B9EtwEnum", &tp.p);
    EventUnregister(r1);
    EventUnregister(r2);
    EventUnregister(r3);
    EventUnregister(ru);
}

/* ---- 4. 9f513e00: 2*FlushTimer real-time batching ---- */
static HANDLE g_ft_ev1, g_ft_ev2;
static volatile ULONGLONG g_ft_t1, g_ft_t2;
static ULONGLONG g_ft_cons;
static void WINAPI ft_cb(EVENT_RECORD_ *rec)
{
    if (rec->Id == 201) {
        g_ft_t1 = GetTickCount64();
        SetEvent(g_ft_ev1);
    } else if (rec->Id == 202) {
        g_ft_t2 = GetTickCount64();
        SetEvent(g_ft_ev2);
        CloseTrace(g_ft_cons);
    }
}

static void test_9f513e00(void)
{
    static const GUID p = {0x61110004, 0x2222, 0x4333, {0x84, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x04}};
    TRACE_PROPS tp;
    init_props(&tp, 0x100, 16, 0, 1, nullptr); /* FlushTimer = 1s -> 2s batching */
    ULONGLONG sess = 0, reg = 0;
    check(StartTraceW(&sess, L"B9EtwFlush", &tp.p) == 0, "9f513e00 start FlushTimer=1 session");
    EnableTraceEx2(sess, &p, 1, 5, 0, 0, 0, nullptr);
    EventRegister(&p, nullptr, nullptr, &reg);

    g_ft_ev1 = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_ft_ev2 = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    EVENT_TRACE_LOGFILEW_ lf = {};
    lf.LoggerName = L"B9EtwFlush";
    lf.ProcessTraceMode = 0x10000100;
    lf.EventCallback = ft_cb;
    g_ft_cons = OpenTraceW(&lf);
    HANDLE th = CreateThread(nullptr, 0, proc_thread, &g_ft_cons, 0, nullptr);

    DWORD v = 1;
    EVENT_DATA ed = {(ULONG_PTR)&v, sizeof(v), 0};
    EVENT_DESC d1 = {201, 0, 0, 4, 0, 0, 1};
    ULONGLONG t0 = GetTickCount64();
    EventWrite(reg, &d1, 1, &ed);

    BOOL early = WaitForSingleObject(g_ft_ev1, 1200) == WAIT_OBJECT_0;
    check(!early, "9f513e00 FlushTimer=1 does NOT deliver before 1.2s");
    BOOL arrived = WaitForSingleObject(g_ft_ev1, 2500) == WAIT_OBJECT_0;
    ULONGLONG elapsed = g_ft_t1 - t0;
    check(arrived && elapsed >= 1800 && elapsed <= 3500, "9f513e00 FlushTimer=1 delivers at ~2*FlushTimer (2s)");

    /* Immediate FlushTraceW delivers second event well before 2s */
    EVENT_DESC d2 = {202, 0, 0, 4, 0, 0, 1};
    ULONGLONG t2_start = GetTickCount64();
    EventWrite(reg, &d2, 1, &ed);
    init_props(&tp, 0x100, 16, 0, 0, nullptr);
    check(FlushTraceW(sess, L"B9EtwFlush", &tp.p) == 0, "9f513e00 FlushTraceW succeeds");
    BOOL fast = WaitForSingleObject(g_ft_ev2, 800) == WAIT_OBJECT_0 && (g_ft_t2 - t2_start) < 800;
    check(fast, "9f513e00 FlushTraceW delivers pending event immediately");

    WaitForSingleObject(th, 3000);
    CloseHandle(th);
    CloseTrace(g_ft_cons);
    init_props(&tp, 0x100, 16, 0, 0, nullptr);
    StopTraceW(sess, L"B9EtwFlush", &tp.p);
    EventUnregister(reg);
    CloseHandle(g_ft_ev1);
    CloseHandle(g_ft_ev2);
}

/* ---- 5. 215bedcf & c7c29faf: MODE_BUFFERING, UpdateTrace, MODE_APPEND, MODE_NEWFILE rollover ---- */
static void test_215bedcf_c7c29faf(LPCWSTR dir)
{
    static const GUID p = {0x61110005, 0x2222, 0x4333, {0x84, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x05}};
    ULONGLONG reg = 0;
    EventRegister(&p, nullptr, nullptr, &reg);

    /* MODE_BUFFERING */
    WCHAR dummy_etl[260];
    _snwprintf(dummy_etl, ARRAYSIZE(dummy_etl), L"%ls\\buf_bad.etl", dir);
    TRACE_PROPS tp;
    init_props(&tp, 0x400, 4, 0, 0, dummy_etl);
    ULONGLONG bsess = 0;
    check(StartTraceW(&bsess, L"B9EtwBuf", &tp.p) == ERROR_INVALID_PARAMETER,
          "215bedcf MODE_BUFFERING rejects file path");
    init_props(&tp, 0x400 | 0x100, 4, 0, 0, nullptr);
    check(StartTraceW(&bsess, L"B9EtwBuf", &tp.p) == 0 && (tp.p.LogFileMode & 0x100) == 0,
          "215bedcf MODE_BUFFERING starts and clears REAL_TIME bit");
    init_props(&tp, 0x400, 4, 0, 0, nullptr);
    check(FlushTraceW(bsess, L"B9EtwBuf", &tp.p) == ERROR_FILE_NOT_FOUND,
          "215bedcf MODE_BUFFERING FlushTrace returns ERROR_FILE_NOT_FOUND");
    init_props(&tp, 0x400, 4, 0, 0, dummy_etl);
    check(UpdateTraceW(bsess, L"B9EtwBuf", &tp.p) == ERROR_INVALID_PARAMETER,
          "215bedcf MODE_BUFFERING UpdateTrace with file returns ERROR_INVALID_PARAMETER");
    init_props(&tp, 0x400, 4, 0, 3, nullptr);
    tp.p.MaximumBuffers = 12;
    check(UpdateTraceW(bsess, L"B9EtwBuf", &tp.p) == 0 && tp.p.FlushTimer == 3 && tp.p.MaximumBuffers == 12,
          "215bedcf UpdateTrace updates FlushTimer and MaximumBuffers");
    init_props(&tp, 0x400, 4, 0, 0, nullptr);
    check(QueryTraceW(bsess, L"B9EtwBuf", &tp.p) == 0 && tp.p.FlushTimer == 3 && tp.p.MaximumBuffers == 12,
          "215bedcf QueryTrace observes updated values");
    init_props(&tp, 0x400, 4, 0, 0, nullptr);
    StopTraceW(bsess, L"B9EtwBuf", &tp.p);

    /* MODE_APPEND */
    WCHAR app_etl[260];
    _snwprintf(app_etl, ARRAYSIZE(app_etl), L"%ls\\append.etl", dir);
    init_props(&tp, 0x1, 4, 0, 0, app_etl);
    ULONGLONG asess = 0;
    check(StartTraceW(&asess, L"B9EtwApp1", &tp.p) == 0, "215bedcf start initial sequential log");
    LONGLONG orig_start = tp.p.Wnode.TimeStamp;
    EnableTraceEx2(asess, &p, 1, 5, 0, 0, 0, nullptr);
    DWORD v = 1;
    EVENT_DATA ed = {(ULONG_PTR)&v, sizeof(v), 0};
    EVENT_DESC da1 = {101, 0, 0, 4, 0, 0, 1};
    EventWrite(reg, &da1, 1, &ed);
    init_props(&tp, 0x1, 4, 0, 0, nullptr);
    StopTraceW(asess, L"B9EtwApp1", &tp.p);

    Sleep(20);
    init_props(&tp, 0x4 | 0x1, 8, 0, 0, app_etl); /* intentionally different BufferSize=8: append must keep original 4KB */
    asess = 0;
    check(StartTraceW(&asess, L"B9EtwApp2", &tp.p) == 0 && tp.p.BufferSize == 4,
          "215bedcf MODE_APPEND preserves existing file BufferSize=4");
    EnableTraceEx2(asess, &p, 1, 5, 0, 0, 0, nullptr);
    EVENT_DESC da2 = {102, 0, 0, 4, 0, 0, 1};
    EventWrite(reg, &da2, 1, &ed);
    init_props(&tp, 0x4 | 0x1, 4, 0, 0, nullptr);
    StopTraceW(asess, L"B9EtwApp2", &tp.p);

    TRACE_LOGFILE_HEADER_ lh = {};
    ULONG cnt = read_etl_events(app_etl, &lh);
    check(cnt == 2 && g_file_ev_ids[0] == 101 && g_file_ev_ids[1] == 102 &&
          lh.StartTime == orig_start && lh.BuffersWritten == 3 && (lh.LogFileMode & 0x4) == 0,
          "215bedcf MODE_APPEND reads both 101+102 and preserves original header StartTime/Mode");

    /* Circular file rejects MODE_APPEND */
    WCHAR circ_etl[260];
    _snwprintf(circ_etl, ARRAYSIZE(circ_etl), L"%ls\\circ.etl", dir);
    init_props(&tp, 0x2 | 0x2000, 4, 16, 0, circ_etl);
    ULONGLONG csess = 0;
    check(StartTraceW(&csess, L"B9EtwCirc", &tp.p) == 0, "215bedcf start circular file");
    init_props(&tp, 0x2, 4, 0, 0, nullptr);
    StopTraceW(csess, L"B9EtwCirc", &tp.p);
    init_props(&tp, 0x4 | 0x1, 4, 0, 0, circ_etl);
    check(StartTraceW(&csess, L"B9EtwCircApp", &tp.p) == ERROR_INVALID_PARAMETER,
          "215bedcf MODE_APPEND rejects circular file");

    /* MODE_NEWFILE + c7c29faf rollover:
     * BufferSize=4KB, MaximumFileSize=8KB (MODE_KBYTES=0x2000):
     *   header = 4KB (FileOffset=4KB, FileBuffers=1)
     *   data block 1 = 4KB (FileOffset=8KB, FileBuffers=2) -> not yet >=8KB before write
     *   data block 2 = 4KB: FileOffset==8KB>=limit -> SwitchPending=1, STILL written to file 1! (FileOffset=12KB, FileBuffers=3)
     *   data block 3 = switches to file 2 first, writes into file 2! */
    WCHAR roll_tpl[260], roll1[260], roll2[260];
    _snwprintf(roll_tpl, ARRAYSIZE(roll_tpl), L"%ls\\roll_%%d.etl", dir);
    _snwprintf(roll1, ARRAYSIZE(roll1), L"%ls\\roll_1.etl", dir);
    _snwprintf(roll2, ARRAYSIZE(roll2), L"%ls\\roll_2.etl", dir);
    init_props(&tp, 0x8 | 0x2000, 4, 8, 0, roll_tpl);
    ULONGLONG rsess = 0;
    check(StartTraceW(&rsess, L"B9EtwRoll", &tp.p) == 0 && (tp.p.LogFileMode & 0x1) != 0,
          "215bedcf MODE_NEWFILE forces MODE_SEQUENTIAL");
    EnableTraceEx2(rsess, &p, 1, 5, 0, 0, 0, nullptr);

    BYTE big[3000];
    memset(big, 0xA5, sizeof(big));
    EVENT_DATA big_ed = {(ULONG_PTR)big, sizeof(big), 0};
    EVENT_DESC dr1 = {301, 0, 0, 4, 0, 0, 1};
    EVENT_DESC dr2 = {302, 0, 0, 4, 0, 0, 1};
    EVENT_DESC dr3 = {303, 0, 0, 4, 0, 0, 1};
    EventWrite(reg, &dr1, 1, &big_ed); /* staged in buf1 */
    EventWrite(reg, &dr2, 1, &big_ed); /* flushes buf1 (offset 4KB->8KB), stages buf2 */
    EventWrite(reg, &dr3, 1, &big_ed); /* flushes buf2 into file1 (offset 8KB->12KB, sets SwitchPending=1), stages buf3 */
    init_props(&tp, 0x8, 4, 0, 0, nullptr);
    /* Flushing buf3 triggers SwitchPending -> writes buf3 into roll_2.etl! */
    StopTraceW(rsess, L"B9EtwRoll", &tp.p);

    ULONG c1 = read_etl_events(roll1, &lh);
    check(c1 == 2 && g_file_ev_ids[0] == 301 && g_file_ev_ids[1] == 302 && lh.BuffersWritten == 3,
          "c7c29faf roll_1.etl keeps both 301 and limit-filling 302 (3 buffers)");
    ULONG c2 = read_etl_events(roll2, &lh);
    check(c2 == 1 && g_file_ev_ids[0] == 303 && lh.BuffersWritten == 2,
          "c7c29faf roll_2.etl receives next event 303 (2 buffers)");

    /* c7c29faf: StopTrace while SwitchPending creates the next empty file with header (1 buffer) */
    WCHAR stop_tpl[260], stop1[260], stop2[260];
    _snwprintf(stop_tpl, ARRAYSIZE(stop_tpl), L"%ls\\rstop_%%d.etl", dir);
    _snwprintf(stop1, ARRAYSIZE(stop1), L"%ls\\rstop_1.etl", dir);
    _snwprintf(stop2, ARRAYSIZE(stop2), L"%ls\\rstop_2.etl", dir);
    init_props(&tp, 0x8 | 0x2000, 4, 8, 0, stop_tpl);
    rsess = 0;
    StartTraceW(&rsess, L"B9EtwRStop", &tp.p);
    EnableTraceEx2(rsess, &p, 1, 5, 0, 0, 0, nullptr);
    EventWrite(reg, &dr1, 1, &big_ed);
    EventWrite(reg, &dr2, 1, &big_ed); /* flushes buf1 -> FileOffset=8KB, stages buf2 */
    init_props(&tp, 0x8, 4, 0, 0, nullptr);
    /* StopTrace flushes buf2 into rstop_1.etl (sets SwitchPending=1) and immediately creates rstop_2.etl! */
    StopTraceW(rsess, L"B9EtwRStop", &tp.p);
    check(tp.p.BuffersWritten == 1, "c7c29faf StopTrace after limit-filling buffer reports new file BuffersWritten=1");
    c1 = read_etl_events(stop1, &lh);
    check(c1 == 2 && lh.BuffersWritten == 3, "c7c29faf rstop_1.etl holds both buffers (3 total)");
    c2 = read_etl_events(stop2, &lh);
    check(c2 == 0 && lh.BuffersWritten == 1, "c7c29faf StopTrace creates rstop_2.etl with header (1 buffer)");

    /* CONTROL_INCREMENT_FILE (4) */
    WCHAR inc_tpl[260], inc1[260], inc2[260];
    _snwprintf(inc_tpl, ARRAYSIZE(inc_tpl), L"%ls\\inc_%%d.etl", dir);
    _snwprintf(inc1, ARRAYSIZE(inc1), L"%ls\\inc_1.etl", dir);
    _snwprintf(inc2, ARRAYSIZE(inc2), L"%ls\\inc_2.etl", dir);
    init_props(&tp, 0x8 | 0x2000, 4, 64, 0, inc_tpl);
    rsess = 0;
    StartTraceW(&rsess, L"B9EtwInc", &tp.p);
    EnableTraceEx2(rsess, &p, 1, 5, 0, 0, 0, nullptr);
    EventWrite(reg, &dr1, 1, &ed);
    init_props(&tp, 0x8, 4, 0, 0, nullptr);
    check(ControlTraceW(rsess, L"B9EtwInc", &tp.p, 4) == 0, "215bedcf CONTROL_INCREMENT_FILE succeeds");
    EventWrite(reg, &dr2, 1, &ed);
    init_props(&tp, 0x8, 4, 0, 0, nullptr);
    StopTraceW(rsess, L"B9EtwInc", &tp.p);
    c1 = read_etl_events(inc1, nullptr);
    USHORT inc1_id = g_file_ev_ids[0];
    c2 = read_etl_events(inc2, nullptr);
    USHORT inc2_id = g_file_ev_ids[0];
    check(c1 == 1 && inc1_id == 301 && c2 == 1 && inc2_id == 302,
          "215bedcf CONTROL_INCREMENT_FILE splits 301 into inc_1 and 302 into inc_2");

    EventUnregister(reg);
}

void mainCRTStartup(void)
{
    LPCWSTR cmd = GetCommandLineW();
    if (wcsstr(cmd, L"--child-private"))
        child_write_private();

    WCHAR tmp[260], dir[260];
    GetTempPathW(ARRAYSIZE(tmp), tmp);
    _snwprintf(dir, ARRAYSIZE(dir), L"%lsB9EtwFull_%lu", tmp, (unsigned long)GetCurrentProcessId());
    CreateDirectoryW(dir, nullptr);

    test_e8faea54();
    test_dcfb89c7(dir);
    test_5dc9cb5c();
    test_9f513e00();
    test_215bedcf_c7c29faf(dir);

    check(!g_failures, "BATCH9F ETW FULL CONTRACT REGRESSION PASS");
    ExitProcess(g_failures ? 1 : 0);
}
