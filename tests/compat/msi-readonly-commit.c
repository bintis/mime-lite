/* Independent MSI read-only & active-session commit regression: no vendor MSI or registry edits. */
#include <mime/win32/msi.h>
#include <mime/win32/ole2.h>

#define MSIDBSTATE_READ 0
#define MSIDBSTATE_WRITE 1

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

static BOOL create_minimal_msi(PCWSTR path)
{
    static const CLSID clsid_msi = {0x000C1084, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
    static const BYTE string_pool[] = {
        0xE4, 0x04, 0x00, 0x00, /* codepage 1252 */
        0x08, 0x00, 0x01, 0x00, /* #1 "Property" */
        0x05, 0x00, 0x01, 0x00, /* #2 "Value" */
    };
    static const BYTE string_data[] = {'P', 'r', 'o', 'p', 'e', 'r', 't', 'y', 'V', 'a', 'l', 'u', 'e'};
    static const BYTE tables[] = {0x01, 0x00}; /* "Property" */
    static const BYTE columns[] = {
        0x01, 0x00, 0x01, 0x00, /* Table: Property, Property */
        0x01, 0x80, 0x02, 0x80, /* Number: 1, 2 */
        0x01, 0x00, 0x02, 0x00, /* Name: Property, Value */
        0x48, 0x8C, 0x00, 0x8C, /* Type: string(72) required, string nullable */
    };
    IStorage *stg = nullptr;
    HRESULT hr = StgCreateDocfile(path, STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE, 0, &stg);
    if (FAILED(hr) || !stg)
        return FALSE;
    BOOL ok = SUCCEEDED(stg->lpVtbl->SetClass(stg, &clsid_msi)) &&
              write_stream(stg, L"_StringPool", string_pool, sizeof(string_pool)) &&
              write_stream(stg, L"_StringData", string_data, sizeof(string_data)) &&
              write_stream(stg, L"_Tables", tables, sizeof(tables)) &&
              write_stream(stg, L"_Columns", columns, sizeof(columns));
    stg->lpVtbl->Commit(stg, STGC_DEFAULT);
    stg->lpVtbl->Release(stg);
    return ok;
}

void mainCRTStartup(void)
{
    WCHAR directory[MAX_PATH], msi_path[MAX_PATH], out_path[MAX_PATH];
    directory[0] = 0;
    msi_path[0] = 0;
    out_path[0] = 0;
    CHECK(OleInitialize(nullptr) == S_OK, "ole initialize");
    CHECK(GetTempPathW(RTL_NUMBER_OF(directory), directory) > 0, "temp dir");
    CHECK(GetTempFileNameW(directory, L"mrc", 0, msi_path) != 0, "temp msi name");
    CHECK(GetTempFileNameW(directory, L"mro", 0, out_path) != 0, "temp out name");
    DeleteFileW(out_path);
    CHECK(create_minimal_msi(msi_path), "create minimal msi");

    MSIHANDLE db = 0;
    CHECK(MsiOpenDatabaseW(msi_path, MSIDBOPEN_READONLY, &db) == ERROR_SUCCESS && db != 0, "open readonly");
    if (db) {
        CHECK(MsiGetDatabaseState(db) == MSIDBSTATE_READ, "readonly state is MSIDBSTATE_READ");
        CHECK(MsiDatabaseCommit(db) == ERROR_SUCCESS, "commit on readonly db returns ERROR_SUCCESS");
        MsiCloseHandle(db);
    }

    MSIHANDLE pkg = 0;
    CHECK(MsiOpenPackageExW(msi_path, MSIOPENPACKAGEFLAGS_IGNOREMACHINESTATE, &pkg) == ERROR_SUCCESS && pkg != 0,
          "open package");
    if (pkg) {
        MSIHANDLE active = MsiGetActiveDatabase(pkg);
        CHECK(active != 0, "active database handle");
        if (active) {
            CHECK(MsiGetDatabaseState(active) == MSIDBSTATE_READ, "active db state is MSIDBSTATE_READ");
            CHECK(MsiDatabaseCommit(active) == ERROR_SUCCESS, "commit on active db returns ERROR_SUCCESS");
            MsiCloseHandle(active);
        }
        MsiCloseHandle(pkg);
    }

    MSIHANDLE wdb = 0;
    CHECK(MsiOpenDatabaseW(msi_path, out_path, &wdb) == ERROR_SUCCESS && wdb != 0, "open output db");
    if (wdb) {
        CHECK(MsiGetDatabaseState(wdb) == MSIDBSTATE_WRITE, "writable state is MSIDBSTATE_WRITE");
        CHECK(MsiDatabaseCommit(wdb) == ERROR_SUCCESS, "commit writable output db succeeds");
        MsiCloseHandle(wdb);
    }

    DeleteFileW(out_path);
    DeleteFileW(msi_path);
    OleUninitialize();
    out(failures ? "MSI READONLY COMMIT REGRESSION FAIL\r\n" : "MSI READONLY COMMIT REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
