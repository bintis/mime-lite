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
    static const USHORT pool[] = {1252, 0, 8, 1, 5, 1, 9, 1, 16, 1, 10, 1, 7, 1, 14, 1, 9, 1, 9, 1, 10, 1, 3, 1, 4, 1, 4, 1, 5, 1, 1, 1, 2, 1, 34, 1, 5, 1, 9, 1};
    static const char data[] = "PropertyValueDirectoryDirectory_ParentDefaultDirFeatureFeature_ParentTARGETDIRSourceDirINSTALLDIROldLANGlangALIAS.ZHSHORT|chinese-simplified:source-zhOTHERUnrelated";
    static const USHORT tables[] = {0x1, 0x3, 0x6};
    static const USHORT columns[] = {0x1, 0x1, 0x3, 0x3, 0x3, 0x6, 0x6, 0x8001, 0x8002, 0x8001, 0x8002, 0x8003, 0x8001, 0x8002, 0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7, 0xac48, 0x9c00, 0xac48, 0x9c48, 0x8cff, 0xac26, 0x9c26};
    static const USHORT dirs[] = {0x8, 0xa, 0xc, 0xe, 0x10, 0x12, 0x0, 0x8, 0xa, 0xc, 0xe, 0x8, 0x9, 0xb, 0xd, 0xf, 0x11, 0x13};
    IStorage *stg = nullptr;
    if (FAILED(StgCreateDocfile(path, STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE, 0, &stg))) return FALSE;
    BOOL ok = SUCCEEDED(stg->lpVtbl->SetClass(stg, &clsid_msi)) &&
        write_stream(stg, L"_StringPool", pool, sizeof(pool)) &&
        write_stream(stg, L"_StringData", data, sizeof(data)-1) &&
        write_stream(stg, L"_Tables", tables, sizeof(tables)) &&
        write_stream(stg, L"_Columns", columns, sizeof(columns)) &&
        write_stream(stg, L"Directory", dirs, sizeof(dirs));
    stg->lpVtbl->Commit(stg, STGC_DEFAULT); stg->lpVtbl->Release(stg); return ok;
}
static void path_is(MSIHANDLE pkg, PCWSTR name, PCWSTR expected)
{
    WCHAR path[260]; DWORD size = RTL_NUMBER_OF(path);
    UINT e = MsiGetTargetPathW(pkg, name, path, &size);
    BOOL same = !e;
    for (unsigned i = 0; same; i++) {
        if (path[i] != expected[i]) { same = FALSE; break; }
        if (!path[i]) break;
    }
    CHECK(same, "resolved target matches expected hierarchy");
}
void mainCRTStartup(void)
{
    WCHAR temp[260], file[260];
    OleInitialize(nullptr);
    GetTempPathW(260, temp); GetTempFileNameW(temp, L"mtr", 0, file);
    CHECK(create_minimal_msi(file), "create msi");
    MSIHANDLE db = 0, pkg = 0;
    CHECK(MsiOpenPackageExW(file, MSIOPENPACKAGEFLAGS_IGNOREMACHINESTATE, &pkg) == 0, "open package");
    if (pkg) {
        CHECK(MsiDoActionW(pkg, L"CostInitialize") == 0, "cost initialize");
        /* Reproduce the directory properties cached by CostFinalize. */
        MsiSetPropertyW(pkg, L"INSTALLDIR", L"C:\\Old\\");
        MsiSetPropertyW(pkg, L"LANG", L"C:\\Old\\lang\\");
        MsiSetPropertyW(pkg, L"ALIAS", L"C:\\Old\\lang\\");
        MsiSetPropertyW(pkg, L"ZH", L"C:\\Old\\lang\\chinese-simplified\\");
        MsiSetPropertyW(pkg, L"OTHER", L"C:\\Unrelated\\");
        path_is(pkg, L"ZH", L"C:\\Old\\lang\\chinese-simplified\\");
        CHECK(MsiSetPropertyW(pkg, L"INSTALLDIR", L"C:\\New") == 0, "set property before target");
        CHECK(MsiSetTargetPathW(pkg, L"INSTALLDIR", L"C:\\New") == 0, "retarget prechanged property");
        path_is(pkg, L"ZH", L"C:\\New\\lang\\chinese-simplified\\");
        path_is(pkg, L"ALIAS", L"C:\\New\\lang\\");
        path_is(pkg, L"OTHER", L"C:\\Unrelated\\");
        CHECK(MsiSetTargetPathW(pkg, L"INSTALLDIR", L"C:\\Again") == 0, "retarget normally");
        path_is(pkg, L"ZH", L"C:\\Again\\lang\\chinese-simplified\\");
        CHECK(MsiSetTargetPathW(pkg, L"INSTALLDIR", L"C:\\Again") == 0, "retarget same path");
        path_is(pkg, L"ZH", L"C:\\Again\\lang\\chinese-simplified\\");
        CHECK(MsiSetTargetPathW(pkg, L"ABSENT", L"C:\\No") != 0, "unknown directory rejected");
        MsiCloseHandle(pkg);
    }
    DeleteFileW(file); OleUninitialize();
    out(failures ? "REGRESSION FAIL\r\n" : "REGRESSION PASS\r\n"); ExitProcess(!!failures);
}
