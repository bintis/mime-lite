/* Independent MSI per-table cursor revision regression: no vendor MSI or registry edits. */
#include <mime/win32/msi.h>
#include <mime/win32/ole2.h>

#define MSIMODIFY_INSERT_TEMPORARY 7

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

static BOOL write_stream(IStorage *stg, PCWSTR table, const void *bytes, ULONG size)
{
    WCHAR name[32];
    encode_table_name(table, name);
    IStream *stream = nullptr;
    HRESULT hr = stg->lpVtbl->CreateStream(stg, name, STGM_CREATE | STGM_WRITE | STGM_SHARE_EXCLUSIVE, 0, 0, &stream);
    if (FAILED(hr) || !stream)
        return FALSE;
    ULONG written = 0;
    hr = stream->lpVtbl->Write(stream, bytes, size, &written);
    stream->lpVtbl->Release(stream);
    return SUCCEEDED(hr) && written == size;
}

static BOOL create_two_table_msi(PCWSTR path)
{
    static const CLSID clsid_msi = {0x000C1084, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
    /* Strings: #1 Property, #2 Value, #3 Extra, #4 Id, #5 Data, #6 P1, #7 V1, #8 P2, #9 V2, #10 E1, #11 D1 */
    static const BYTE string_pool[] = {
        0xE4, 0x04, 0x00, 0x00,
        8, 0, 1, 0,  5, 0, 1, 0,  5, 0, 1, 0,  2, 0, 1, 0,  4, 0, 1, 0,
        2, 0, 1, 0,  2, 0, 1, 0,  2, 0, 1, 0,  2, 0, 1, 0,  2, 0, 1, 0,  2, 0, 1, 0,
    };
    static const BYTE string_data[] =
        "PropertyValueExtraIdDataP1V1P2V2E1D1";
    static const BYTE tables[] = {
        1, 0, /* #1 Property */
        3, 0, /* #3 Extra */
    };
    /* Column-major storage for 4 rows in _Columns: Table[4], Number[4], Name[4], Type[4] */
    static const BYTE columns[] = {
        1, 0, 1, 0, 3, 0, 3, 0,             /* Table: Property, Property, Extra, Extra */
        1, 0x80, 2, 0x80, 1, 0x80, 2, 0x80, /* Number: 1, 2, 1, 2 */
        1, 0, 2, 0, 4, 0, 5, 0,             /* Name: Property, Value, Id, Data */
        0x48, 0xAC, 0x00, 0x9C, 0x48, 0xAC, 0x00, 0x9C,
    };
    /* Property: 2 rows, column-major: P1, P2, V1, V2 */
    static const BYTE prop_rows[] = {6, 0, 8, 0, 7, 0, 9, 0};
    /* Extra: 1 row: E1, D1 */
    static const BYTE extra_rows[] = {10, 0, 11, 0};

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
              write_stream(stg, L"Extra", extra_rows, sizeof(extra_rows));
    stg->lpVtbl->Commit(stg, STGC_DEFAULT);
    stg->lpVtbl->Release(stg);
    return ok;
}

static BOOL wcs_eq(PCWSTR a, PCWSTR b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static BOOL rec_text(MSIHANDLE rec, UINT field, PCWSTR expected)
{
    WCHAR buf[32];
    DWORD len = RTL_NUMBER_OF(buf);
    return MsiRecordGetStringW(rec, field, buf, &len) == ERROR_SUCCESS && wcs_eq(buf, expected);
}

void mainCRTStartup(void)
{
    WCHAR directory[MAX_PATH], msi_path[MAX_PATH];
    directory[0] = 0;
    msi_path[0] = 0;
    CHECK(OleInitialize(nullptr) == S_OK, "ole initialize");
    CHECK(GetTempPathW(RTL_NUMBER_OF(directory), directory) > 0, "temp dir");
    CHECK(GetTempFileNameW(directory, L"mvr", 0, msi_path) != 0, "temp msi name");
    CHECK(create_two_table_msi(msi_path), "create two-table msi");

    MSIHANDLE pkg = 0;
    CHECK(MsiOpenPackageExW(msi_path, MSIOPENPACKAGEFLAGS_IGNOREMACHINESTATE, &pkg) == ERROR_SUCCESS && pkg != 0,
          "open package");
    MSIHANDLE db = pkg ? MsiGetActiveDatabase(pkg) : 0;
    CHECK(db != 0, "active database");

    if (db) {
        MSIHANDLE va = 0, vb = 0, vc = 0, vins = 0;
        CHECK(MsiDatabaseOpenViewW(db, L"SELECT `Property`, `Value` FROM `Property`", &va) == ERROR_SUCCESS,
              "open Property view A");
        CHECK(MsiDatabaseOpenViewW(db, L"SELECT `Id`, `Data` FROM `Extra`", &vb) == ERROR_SUCCESS, "open Extra view B");
        CHECK(MsiViewExecute(va, 0) == ERROR_SUCCESS, "execute view A");
        CHECK(MsiViewExecute(vb, 0) == ERROR_SUCCESS, "execute view B");

        MSIHANDLE r1 = 0;
        CHECK(MsiViewFetch(va, &r1) == ERROR_SUCCESS && rec_text(r1, 1, L"P1"), "fetch row 1 from Property");
        if (r1)
            MsiCloseHandle(r1);

        MSIHANDLE ins = MsiCreateRecord(2);
        CHECK(ins != 0 && !MsiRecordSetStringW(ins, 1, L"E2") && !MsiRecordSetStringW(ins, 2, L"D2"),
              "build Extra temp record");
        CHECK(MsiViewModify(vb, MSIMODIFY_INSERT_TEMPORARY, ins) == ERROR_SUCCESS,
              "insert temporary row into Extra");
        if (ins)
            MsiCloseHandle(ins);

        MSIHANDLE r2 = 0, r3 = 0;
        CHECK(MsiViewFetch(va, &r2) == ERROR_SUCCESS && rec_text(r2, 1, L"P2"),
              "Property cursor survives modification to Extra");
        if (r2)
            MsiCloseHandle(r2);
        CHECK(MsiViewFetch(va, &r3) == ERROR_NO_MORE_ITEMS, "Property cursor reaches EOF with ERROR_NO_MORE_ITEMS");
        if (r3)
            MsiCloseHandle(r3);

        CHECK(MsiViewExecute(va, 0) == ERROR_SUCCESS, "re-execute Property view A");
        CHECK(MsiViewFetch(va, &r1) == ERROR_SUCCESS, "fetch row 1 before SQL INSERT on Extra");
        if (r1)
            MsiCloseHandle(r1);
        CHECK(MsiDatabaseOpenViewW(db, L"INSERT INTO `Extra` (`Id`, `Data`) VALUES ('E3', 'D3') TEMPORARY", &vins) ==
                  ERROR_SUCCESS &&
                  MsiViewExecute(vins, 0) == ERROR_SUCCESS,
              "SQL INSERT TEMPORARY on Extra");
        if (vins)
            MsiCloseHandle(vins);
        CHECK(MsiViewFetch(va, &r2) == ERROR_SUCCESS && rec_text(r2, 1, L"P2"),
              "Property cursor survives SQL INSERT on Extra");
        if (r2)
            MsiCloseHandle(r2);

        CHECK(MsiDatabaseOpenViewW(db, L"SELECT `Property`, `Value` FROM `Property`", &vc) == ERROR_SUCCESS &&
                  MsiViewExecute(vc, 0) == ERROR_SUCCESS,
              "open and execute Property view C");
        CHECK(MsiViewExecute(va, 0) == ERROR_SUCCESS && MsiViewFetch(va, &r1) == ERROR_SUCCESS,
              "position Property view A before same-table write");
        if (r1)
            MsiCloseHandle(r1);
        ins = MsiCreateRecord(2);
        CHECK(ins != 0 && !MsiRecordSetStringW(ins, 1, L"P3") && !MsiRecordSetStringW(ins, 2, L"V3") &&
                  MsiViewModify(vc, MSIMODIFY_INSERT_TEMPORARY, ins) == ERROR_SUCCESS,
              "insert temporary row into Property via view C");
        if (ins)
            MsiCloseHandle(ins);
        CHECK(MsiViewFetch(va, &r2) == ERROR_FUNCTION_FAILED,
              "same-table write invalidates other Property cursor A");
        if (r2)
            MsiCloseHandle(r2);
        CHECK(MsiViewFetch(vc, &r1) == ERROR_SUCCESS, "modifying view C stays valid");
        if (r1)
            MsiCloseHandle(r1);

        if (vc)
            MsiCloseHandle(vc);
        if (vb)
            MsiCloseHandle(vb);
        if (va)
            MsiCloseHandle(va);
        MsiCloseHandle(db);
    }
    if (pkg)
        MsiCloseHandle(pkg);

    DeleteFileW(msi_path);
    OleUninitialize();
    out(failures ? "MSI VIEW REVISION REGRESSION FAIL\r\n" : "MSI VIEW REVISION REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
