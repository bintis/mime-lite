/* Independent MSI shared-offset / same-target cabinet extraction regression: no vendor MSI or registry edits. */
#include <mime/win32/msi.h>
#include <mime/win32/ole2.h>

static unsigned failures;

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

static void encode_name(PCWSTR name, BOOL table, WCHAR out_name[32])
{
    static const WCHAR alphabet[] = L"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz._";
    ULONG count = 0;
    if (table)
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

static BOOL write_raw_stream(IStorage *stg, PCWSTR name, const void *bytes, ULONG size)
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

static BOOL write_table(IStorage *stg, PCWSTR table, const void *bytes, ULONG size)
{
    WCHAR name[32];
    encode_name(table, TRUE, name);
    return write_raw_stream(stg, name, bytes, size);
}

static BOOL write_binary(IStorage *stg, PCWSTR binary, const void *bytes, ULONG size)
{
    WCHAR name[32];
    encode_name(binary, FALSE, name);
    return write_raw_stream(stg, name, bytes, size);
}

/*
 * Builds a minimal MSI package whose embedded #Data.cab stores two files (f1, f2) in folder 0 both at uoff=0,
 * and both targeting the identical destination file ("same.txt") in TARGETDIR.
 */
static BOOL create_overlap_cab_msi(PCWSTR path)
{
    static const CLSID clsid_msi = {0x000C1084, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
    static const char *const strs[] = {
        /* 1 */ "Property", /* 2 */ "Value", /* 3 */ "Directory", /* 4 */ "Directory_Parent",
        /* 5 */ "DefaultDir", /* 6 */ "Feature", /* 7 */ "Level", /* 8 */ "Attributes",
        /* 9 */ "Component", /* 10 */ "ComponentId", /* 11 */ "Directory_", /* 12 */ "KeyPath",
        /* 13 */ "FeatureComponents", /* 14 */ "Feature_", /* 15 */ "Component_", /* 16 */ "Media",
        /* 17 */ "DiskId", /* 18 */ "LastSequence", /* 19 */ "Cabinet", /* 20 */ "File",
        /* 21 */ "FileName", /* 22 */ "FileSize", /* 23 */ "Sequence", /* 24 */ "InstallExecuteSequence",
        /* 25 */ "Action", /* 26 */ "ProductCode", /* 27 */ "{22222222-2222-2222-2222-222222222222}",
        /* 28 */ "ProductLanguage", /* 29 */ "1033", /* 30 */ "ProductName", /* 31 */ "CabOverlap",
        /* 32 */ "ProductVersion", /* 33 */ "1.0.0", /* 34 */ "Manufacturer", /* 35 */ "Test",
        /* 36 */ "TARGETDIR", /* 37 */ "SourceDir", /* 38 */ "F1", /* 39 */ "C1",
        /* 40 */ "{33333333-3333-3333-3333-333333333333}", /* 41 */ "f1", /* 42 */ "f2",
        /* 43 */ "same.txt", /* 44 */ "#Data.cab", /* 45 */ "CostInitialize", /* 46 */ "FileCost",
        /* 47 */ "CostFinalize", /* 48 */ "InstallValidate", /* 49 */ "InstallInitialize",
        /* 50 */ "InstallFiles", /* 51 */ "InstallFinalize",
        /* 52 */ "Feature_Parent", /* 53 */ "Condition",
        /* 54 */ "Version", /* 55 */ "Language",
    };
    BYTE pool[4 + 55 * 4];
    BYTE data[1024];
    ULONG doff = 0;
    pool[0] = 0xE4;
    pool[1] = 0x04;
    pool[2] = 0;
    pool[3] = 0;
    for (ULONG i = 0; i < 55; i++) {
        ULONG len = 0;
        while (strs[i][len]) {
            data[doff++] = (BYTE)strs[i][len];
            len++;
        }
        pool[4 + i * 4 + 0] = (BYTE)(len & 0xff);
        pool[4 + i * 4 + 1] = (BYTE)(len >> 8);
        pool[4 + i * 4 + 2] = 1;
        pool[4 + i * 4 + 3] = 0;
    }

    static const USHORT tables[] = {1, 3, 6, 9, 13, 16, 20, 24};
    /* _Columns: 31 columns across the 8 tables, stored column-major. */
    static const USHORT col_table[31] = {
        1, 1,
        3, 3, 3,
        6, 6, 6, 6,
        9, 9, 9, 9, 9, 9,
        13, 13,
        16, 16, 16,
        20, 20, 20, 20, 20, 20, 20, 20,
        24, 24, 24,
    };
    static const USHORT col_num[31] = {
        0x8001, 0x8002,
        0x8001, 0x8002, 0x8003,
        0x8001, 0x8002, 0x8003, 0x8004,
        0x8001, 0x8002, 0x8003, 0x8004, 0x8005, 0x8006,
        0x8001, 0x8002,
        0x8001, 0x8002, 0x8003,
        0x8001, 0x8002, 0x8003, 0x8004, 0x8005, 0x8006, 0x8007, 0x8008,
        0x8001, 0x8002, 0x8003,
    };
    static const USHORT col_name[31] = {
        1, 2,
        3, 4, 5,
        6, 52, 7, 8,
        9, 10, 11, 53, 12, 8,
        14, 15,
        17, 18, 19,
        20, 15, 21, 22, 54, 55, 8, 23,
        25, 53, 23,
    };
    static const USHORT col_type[31] = {
        0xAC48, 0x9C00,
        0xAC48, 0x9C48, 0x8CFF,
        0xAC26, 0x9C26, 0x8102, 0x8102,
        0xAC48, 0x9C26, 0x8C48, 0x9CFF, 0x9C48, 0x8102,
        0xAC26, 0xAC48,
        0xA102, 0x8102, 0x9CFF,
        0xAC48, 0x8C48, 0x8CFF, 0x8102, 0x9C48, 0x9C14, 0x9102, 0x8102,
        0xAC48, 0x9CFF, 0x9102,
    };
    USHORT cols_buf[31 * 4];
    for (ULONG i = 0; i < 31; i++) {
        cols_buf[i] = col_table[i];
        cols_buf[31 + i] = col_num[i];
        cols_buf[62 + i] = col_name[i];
        cols_buf[93 + i] = col_type[i];
    }

    static const USHORT prop_rows[10] = {26, 28, 30, 32, 34, 27, 29, 31, 33, 35};
    static const USHORT dir_rows[3] = {36, 0, 37};
    static const USHORT feat_rows[4] = {38, 0, 0x8001, 0x8000};
    static const USHORT comp_rows[6] = {39, 40, 36, 0, 41, 0x8000};
    static const USHORT fc_rows[2] = {38, 39};
    static const USHORT media_rows[3] = {0x8001, 0x8002, 44};
    /* File: 2 rows, column-major across 8 columns */
    static const USHORT file_rows[16] = {
        41, 42,             /* File: f1, f2 */
        39, 39,             /* Component_: C1, C1 */
        43, 43,             /* FileName: same.txt, same.txt */
        0x8005, 0x8005,     /* FileSize: 5, 5 */
        0, 0,               /* Version: NULL, NULL */
        0, 0,               /* Language: NULL, NULL */
        0xC000, 0xC000,     /* Attributes: 16384 (msidbFileAttributesCompressed) ^ 0x8000 */
        0x8001, 0x8002,     /* Sequence: 1, 2 */
    };
    static const USHORT seq_rows[21] = {
        45, 46, 47, 48, 49, 50, 51,
        0, 0, 0, 0, 0, 0, 0,
        0x8000 + 800, 0x8000 + 900, 0x8000 + 1000, 0x8000 + 1400, 0x8000 + 1500, 0x8000 + 4000, 0x8000 + 6600,
    };

    /* Minimal uncompressed CAB: 36-byte CFHEADER + 8-byte CFFOLDER + 2 * 19-byte CFFILE + 13-byte CFDATA("HELLO") */
    static const BYTE cab[] = {
        'M', 'S', 'C', 'F', 0, 0, 0, 0,
        95, 0, 0, 0,        /* cbCabinet = 95 */
        0, 0, 0, 0,
        44, 0, 0, 0,        /* coffFiles = 44 */
        0, 0, 0, 0,
        3, 1,               /* versionMinor=3, versionMajor=1 */
        1, 0,               /* cFolders = 1 */
        2, 0,               /* cFiles = 2 */
        0, 0,               /* flags = 0 */
        1, 0,               /* setID = 1 */
        0, 0,               /* iCabinet = 0 */
        /* CFFOLDER */
        82, 0, 0, 0,        /* coffCabStart = 82 */
        1, 0,               /* cCFData = 1 */
        0, 0,               /* typeCompress = 0 (NONE) */
        /* CFFILE 1: f1 at uoff=0 */
        5, 0, 0, 0,         /* cbFile = 5 */
        0, 0, 0, 0,         /* uoffFolderStart = 0 */
        0, 0,               /* iFolder = 0 */
        0, 0, 0, 0, 0, 0,   /* date, time, attribs */
        'f', '1', 0,
        /* CFFILE 2: f2 ALSO at uoff=0 */
        5, 0, 0, 0,
        0, 0, 0, 0,
        0, 0,
        0, 0, 0, 0, 0, 0,
        'f', '2', 0,
        /* CFDATA */
        0, 0, 0, 0,         /* csum = 0 */
        5, 0,               /* cbData = 5 */
        5, 0,               /* cbUncomp = 5 */
        'H', 'E', 'L', 'L', 'O',
    };

    IStorage *stg = nullptr;
    HRESULT hr = StgCreateDocfile(path, STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE, 0, &stg);
    if (FAILED(hr) || !stg)
        return FALSE;
    BOOL ok = SUCCEEDED(stg->lpVtbl->SetClass(stg, &clsid_msi)) &&
              write_table(stg, L"_StringPool", pool, sizeof(pool)) &&
              write_table(stg, L"_StringData", data, doff) &&
              write_table(stg, L"_Tables", tables, sizeof(tables)) &&
              write_table(stg, L"_Columns", cols_buf, sizeof(cols_buf)) &&
              write_table(stg, L"Property", prop_rows, sizeof(prop_rows)) &&
              write_table(stg, L"Directory", dir_rows, sizeof(dir_rows)) &&
              write_table(stg, L"Feature", feat_rows, sizeof(feat_rows)) &&
              write_table(stg, L"Component", comp_rows, sizeof(comp_rows)) &&
              write_table(stg, L"FeatureComponents", fc_rows, sizeof(fc_rows)) &&
              write_table(stg, L"Media", media_rows, sizeof(media_rows)) &&
              write_table(stg, L"File", file_rows, sizeof(file_rows)) &&
              write_table(stg, L"InstallExecuteSequence", seq_rows, sizeof(seq_rows)) &&
              write_binary(stg, L"Data.cab", cab, sizeof(cab));
    stg->lpVtbl->Commit(stg, STGC_DEFAULT);
    stg->lpVtbl->Release(stg);
    return ok;
}

static void wcs_cat(PWSTR dst, PCWSTR src)
{
    while (*dst)
        dst++;
    while (*src)
        *dst++ = *src++;
    *dst = 0;
}

void mainCRTStartup(void)
{
    WCHAR temp_dir[MAX_PATH], msi_path[MAX_PATH], target_dir[MAX_PATH], out_file[MAX_PATH], cmd[MAX_PATH + 32];
    temp_dir[0] = 0;
    msi_path[0] = 0;
    CHECK(OleInitialize(nullptr) == S_OK, "ole initialize");
    CHECK(GetTempPathW(RTL_NUMBER_OF(temp_dir), temp_dir) > 0, "temp dir");
    CHECK(GetTempFileNameW(temp_dir, L"mco", 0, msi_path) != 0, "temp msi name");
    target_dir[0] = 0;
    wcs_cat(target_dir, temp_dir);
    wcs_cat(target_dir, L"mco_dest");
    CHECK(CreateDirectoryW(target_dir, nullptr) || GetLastError() == ERROR_ALREADY_EXISTS, "create target dir");
    CHECK(create_overlap_cab_msi(msi_path), "create overlap cab msi");

    cmd[0] = 0;
    wcs_cat(cmd, L"TARGETDIR=\"");
    wcs_cat(cmd, target_dir);
    wcs_cat(cmd, L"\"");
    MsiSetInternalUI(INSTALLUILEVEL_NONE, nullptr);
    UINT rc = MsiInstallProductW(msi_path, cmd);
    if (rc) {
        char msg[32] = "rc=";
        int p = 3;
        for (int shift = 28; shift >= 0; shift -= 4)
            msg[p++] = "0123456789abcdef"[(rc >> shift) & 15];
        msg[p++] = '\r'; msg[p++] = '\n'; msg[p] = 0;
        out(msg);
    }
    CHECK(rc == ERROR_SUCCESS, "install overlapping cab msi");

    out_file[0] = 0;
    wcs_cat(out_file, target_dir);
    wcs_cat(out_file, L"\\same.txt");
    HANDLE f = CreateFileW(out_file, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(f != INVALID_HANDLE_VALUE, "open extracted same.txt");
    if (f != INVALID_HANDLE_VALUE) {
        char buf[16] = {};
        DWORD got = 0;
        CHECK(ReadFile(f, buf, sizeof(buf), &got, nullptr) && got == 5 &&
                  buf[0] == 'H' && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'L' && buf[4] == 'O',
              "extracted payload matches HELLO");
        CloseHandle(f);
        DeleteFileW(out_file);
    }

    RemoveDirectoryW(target_dir);
    DeleteFileW(msi_path);
    OleUninitialize();
    out(failures ? "MSI CAB OVERLAP REGRESSION FAIL\r\n" : "MSI CAB OVERLAP REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
