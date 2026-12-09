/* Regression test for applying localized TRANSFORMS (e.g. CP 936 onto CP 1252 MSI) without PID 16 0x20. */
#include <mime/win32/msi.h>
#include <mime/win32/ole2.h>

static unsigned failures;
static BOOL saw_zh_text;

static void out(const char *s)
{
    DWORD n = 0, written;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &written, nullptr);
}

#define CHECK(cond, label)                                                                                             \
    do {                                                                                                               \
        BOOL pass = !!(cond);                                                                                          \
        out(pass ? "PASS " : "FAIL ");                                                                                 \
        out(label);                                                                                                    \
        out("\r\n");                                                                                                   \
        if (!pass)                                                                                                     \
            failures++;                                                                                                \
    } while (0)

static void encode_table_name(PCWSTR name, WCHAR out_name[32])
{
    static const WCHAR alphabet[] = L"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz._";
    ULONG count = 0;
    out_name[count++] = 0x4840;
    while (*name && count < 31) {
        int a = -1, b = -1;
        for (int i = 0; i < 64; i++) {
            if (alphabet[i] == *name) {
                a = i;
                break;
            }
        }
        name++;
        if (*name) {
            for (int i = 0; i < 64; i++) {
                if (alphabet[i] == *name) {
                    b = i;
                    break;
                }
            }
        }
        if (a < 0) {
            out_name[count++] = name[-1];
        } else if (b < 0) {
            out_name[count++] = (WCHAR)(0x4800 + a);
        } else {
            out_name[count++] = (WCHAR)(0x3800 + a + 64 * b);
            name++;
        }
    }
    out_name[count] = 0;
}

static BOOL write_stream_raw(IStorage *stg, PCWSTR name, const void *bytes, ULONG size)
{
    IStream *stream = nullptr;
    HRESULT hr = stg->lpVtbl->CreateStream(stg, name, STGM_CREATE | STGM_WRITE | STGM_SHARE_EXCLUSIVE, 0, 0, &stream);
    if (FAILED(hr) || !stream)
        return FALSE;
    ULONG written = 0;
    hr = stream->lpVtbl->Write(stream, bytes, size, &written);
    stream->lpVtbl->Release(stream);
    return SUCCEEDED(hr) && written == size;
}

static BOOL write_stream(IStorage *stg, PCWSTR table, const void *bytes, ULONG size)
{
    WCHAR name[32];
    encode_table_name(table, name);
    return write_stream_raw(stg, name, bytes, size);
}

static void put32(BYTE *p, ULONG v)
{
    p[0] = (BYTE)(v);
    p[1] = (BYTE)(v >> 8);
    p[2] = (BYTE)(v >> 16);
    p[3] = (BYTE)(v >> 24);
}

typedef struct {
    ULONG id, type;
    int num;
    const char *str;
} SUM_PROP;

static BOOL write_summary_stream(IStorage *stg, const SUM_PROP *props, ULONG count)
{
    static const BYTE fmtid[] = {0xe0, 0x85, 0x9f, 0xf2, 0xf9, 0x4f, 0x68, 0x10,
                                 0xab, 0x91, 0x08, 0x00, 0x2b, 0x27, 0xb3, 0xd9};
    BYTE buf[512];
    for (size_t i = 0; i < sizeof(buf); i++)
        buf[i] = 0;
    buf[0] = 0xfe;
    buf[1] = 0xff;
    buf[4] = 5;
    buf[6] = 2;
    put32(buf + 24, 1);
    for (int i = 0; i < 16; i++)
        buf[28 + i] = fmtid[i];
    put32(buf + 44, 48);

    BYTE *sec = buf + 48;
    ULONG at = 8 + count * 8;
    put32(sec + 4, count);
    for (ULONG i = 0; i < count; i++) {
        put32(sec + 8 + i * 8, props[i].id);
        put32(sec + 12 + i * 8, at);
        put32(sec + at, props[i].type);
        if (props[i].type == 2) {
            sec[at + 4] = (BYTE)(props[i].num);
            sec[at + 5] = (BYTE)(props[i].num >> 8);
            at += 8;
        } else if (props[i].type == 3) {
            put32(sec + at + 4, (ULONG)props[i].num);
            at += 8;
        } else {
            ULONG slen = 0;
            while (props[i].str[slen])
                slen++;
            slen++;
            put32(sec + at + 4, slen);
            for (ULONG j = 0; j < slen; j++)
                sec[at + 8 + j] = (BYTE)props[i].str[j];
            at += 8 + ((slen + 3) & ~3u);
        }
    }
    put32(sec, at);
    return write_stream_raw(stg, L"\x0005SummaryInformation", buf, 48 + at);
}

static BOOL create_msi_1252(PCWSTR path)
{
    static const CLSID clsid_msi = {0x000C1084, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
    /*
     * 1:Property(8) 2:Value(5) 3:InstallExecuteSequence(22) 4:Action(6) 5:Condition(9) 6:Sequence(8)
     * 7:LaunchCondition(15) 8:Description(11) 9:LaunchConditions(16) 10:0(1) 11:BaseFail(8)
     * 12:ProductCode(11) 13:{88888888-4444-4444-4444-121212121212}(38) 14:ProductLanguage(15) 15:1033(4)
     * 16:ProductName(11) 17:T(1) 18:ProductVersion(14) 19:1.0(3) 20:Manufacturer(12)
     */
    static const BYTE string_pool[] = {
        0xE4, 0x04, 0x00, 0x00, /* CP 1252 */
        8,  0, 1, 0, 5,  0, 1, 0, 22, 0, 1, 0, 6,  0, 1, 0, 9, 0, 1, 0,
        8,  0, 1, 0, 15, 0, 1, 0, 11, 0, 1, 0, 16, 0, 1, 0, 1, 0, 1, 0,
        8,  0, 1, 0, 11, 0, 1, 0, 38, 0, 1, 0, 15, 0, 1, 0, 4, 0, 1, 0,
        11, 0, 1, 0, 1,  0, 1, 0, 14, 0, 1, 0, 3,  0, 1, 0, 12, 0, 1, 0,
    };
    static const BYTE string_data[] =
        "PropertyValueInstallExecuteSequenceActionConditionSequenceLaunchConditionDescriptionLaunchConditions0BaseFail"
        "ProductCode{88888888-4444-4444-4444-121212121212}ProductLanguage1033ProductNameTProductVersion1.0Manufacturer";
    static const BYTE tables[] = {1, 0, 3, 0, 7, 0};
    static const BYTE columns[] = {
        1, 0, 1, 0, 3, 0, 3, 0, 3, 0, 7, 0, 7, 0,
        1, 0x80, 2, 0x80, 1, 0x80, 2, 0x80, 3, 0x80, 1, 0x80, 2, 0x80,
        1, 0, 2, 0, 4, 0, 5, 0, 6, 0, 5, 0, 8, 0,
        0x48, 0xAC, 0x00, 0x9C, 0x48, 0xAC, 0xFF, 0x9C, 0x02, 0x91, 0xFF, 0xAC, 0xFF, 0x8C,
    };
    static const BYTE prop_rows[] = {
        12, 0, 14, 0, 16, 0, 18, 0, 20, 0,
        13, 0, 15, 0, 17, 0, 19, 0, 17, 0,
    };
    static const BYTE ies_rows[] = {9, 0, 0, 0, 100, 0x80};
    static const BYTE lc_rows[] = {10, 0, 11, 0};
    static const SUM_PROP sum_props[] = {
        {1, 2, 0, nullptr},
        {7, 30, 0, "x64;1033"},
        {9, 30, 0, "{99999999-4444-4444-4444-121212121212}"},
        {14, 3, 200, nullptr},
    };

    IStorage *stg = nullptr;
    HRESULT hr = StgCreateDocfile(path, STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE, 0, &stg);
    if (FAILED(hr) || !stg)
        return FALSE;
    BOOL ok = SUCCEEDED(stg->lpVtbl->SetClass(stg, &clsid_msi)) &&
              write_stream(stg, L"_StringPool", string_pool, sizeof(string_pool)) &&
              write_stream(stg, L"_StringData", string_data, sizeof(string_data) - 1) &&
              write_stream(stg, L"_Tables", tables, sizeof(tables)) &&
              write_stream(stg, L"_Columns", columns, sizeof(columns)) &&
              write_stream(stg, L"Property", prop_rows, sizeof(prop_rows)) &&
              write_stream(stg, L"InstallExecuteSequence", ies_rows, sizeof(ies_rows)) &&
              write_stream(stg, L"LaunchCondition", lc_rows, sizeof(lc_rows)) &&
              write_summary_stream(stg, sum_props, RTL_NUMBER_OF(sum_props));
    stg->lpVtbl->Commit(stg, STGC_DEFAULT);
    stg->lpVtbl->Release(stg);
    return ok;
}

static BOOL create_mst_936(PCWSTR path)
{
    static const CLSID clsid_mst = {0x000C1082, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
    /* Strings: 1:"0"(1), 2:"中文"(GBK: D6 D0 CE C4, 4 bytes) */
    static const BYTE string_pool[] = {
        0xA8, 0x03, 0x00, 0x00, /* CP 936 */
        1, 0, 1, 0,
        4, 0, 1, 0,
    };
    static const BYTE string_data[] = {0x30, 0xD6, 0xD0, 0xCE, 0xC4};
    /* Update LaunchCondition row where Condition="0" (#1) -> set column 1 Description (#2): mask = 0x0002 */
    static const BYTE lc_diff[] = {0x02, 0x00, 0x01, 0x00, 0x02, 0x00};
    /* PID 16 = 0x1 (MSITRANSFORM_ERROR_ADDEXISTINGROW only, matching InstallShield 2052.mst) */
    static const SUM_PROP sum_props[] = {
        {1, 2, 936, nullptr},
        {7, 30, 0, "x64;2052"},
        {8, 30, 0, "x64;2052"},
        {9, 30, 0, "{88888888-4444-4444-4444-121212121212}1.0;{88888888-4444-4444-4444-121212121212}1.0;{99999999-4444-4444-4444-121212121212}"},
        {14, 3, 200, nullptr},
        {16, 3, 1, nullptr},
    };

    IStorage *stg = nullptr;
    HRESULT hr = StgCreateDocfile(path, STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE, 0, &stg);
    if (FAILED(hr) || !stg)
        return FALSE;
    BOOL ok = SUCCEEDED(stg->lpVtbl->SetClass(stg, &clsid_mst)) &&
              write_stream(stg, L"_StringPool", string_pool, sizeof(string_pool)) &&
              write_stream(stg, L"_StringData", string_data, sizeof(string_data)) &&
              write_stream(stg, L"LaunchCondition", lc_diff, sizeof(lc_diff)) &&
              write_summary_stream(stg, sum_props, RTL_NUMBER_OF(sum_props));
    stg->lpVtbl->Commit(stg, STGC_DEFAULT);
    stg->lpVtbl->Release(stg);
    return ok;
}

static INT WINAPI ui_callback(LPVOID ctx, UINT type, LPCWSTR msg)
{
    (void)ctx;
    (void)type;
    if (msg) {
        for (PCWSTR p = msg; p[0] && p[1]; p++) {
            if (p[0] == 0x4E2D && p[1] == 0x6587) {
                saw_zh_text = TRUE;
                break;
            }
        }
    }
    return 1;
}

static void join_path(PWSTR out_path, PCWSTR dir, PCWSTR file)
{
    int i = 0;
    while (dir[i] && i < MAX_PATH - 40) {
        out_path[i] = dir[i];
        i++;
    }
    int j = 0;
    while (file[j] && i < MAX_PATH - 2)
        out_path[i++] = file[j++];
    out_path[i] = 0;
}

void mainCRTStartup(void)
{
    WCHAR dir[MAX_PATH], msi_path[MAX_PATH], mst_path[MAX_PATH], cmd[MAX_PATH + 32];
    dir[0] = 0;
    CHECK(OleInitialize(nullptr) == S_OK, "ole-init");
    CHECK(GetTempPathW(RTL_NUMBER_OF(dir), dir) > 0, "temp-dir");
    join_path(msi_path, dir, L"mime-cp-base.msi");
    join_path(mst_path, dir, L"mime-cp-2052.mst");

    CHECK(create_msi_1252(msi_path), "create-1252-msi");
    CHECK(create_mst_936(mst_path), "create-936-mst");

    MSIHANDLE db = 0;
    CHECK(MsiOpenDatabaseW(msi_path, (LPCWSTR)(ULONG_PTR)0 /* MSIDBOPEN_READONLY */, &db) == ERROR_SUCCESS, "open-db");
    if (db) {
        CHECK(MsiDatabaseApplyTransformW(db, mst_path, 0) == ERROR_FUNCTION_FAILED, "direct-apply-without-flag-fails");
        CHECK(MsiDatabaseApplyTransformW(db, mst_path, MSITRANSFORM_ERROR_CHANGECODEPAGE) == ERROR_SUCCESS,
              "direct-apply-with-flag-succeeds");
        MsiCloseHandle(db);
    }

    MsiSetInternalUI(INSTALLUILEVEL_NONE, nullptr);
    MsiSetExternalUIW(ui_callback, 0x1FFF /* FATALEXIT..VERBOSE */, nullptr);

    static const WCHAR prefix[] = L"TRANSFORMS=\"";
    int n = 0;
    while (prefix[n]) {
        cmd[n] = prefix[n];
        n++;
    }
    for (int j = 0; mst_path[j]; j++)
        cmd[n++] = mst_path[j];
    cmd[n++] = L'"';
    cmd[n] = 0;

    UINT rc = MsiInstallProductW(msi_path, cmd);
    CHECK(rc == ERROR_INSTALL_FAILURE, "install-transforms-does-not-1624");
    CHECK(saw_zh_text, "install-transforms-decoded-936-zh");

    DeleteFileW(mst_path);
    DeleteFileW(msi_path);
    OleUninitialize();
    out(failures ? "REGRESSION FAIL\r\n" : "REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
