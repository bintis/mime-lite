/* Regression test for odbc32 "SQL Server" fallback to installed ODBC Driver 17/18/13 / Native Client. */
#include <mime/win32/winbase.h>

typedef short SQLSMALLINT;
typedef unsigned short SQLUSMALLINT;
typedef int SQLINTEGER;
typedef unsigned int SQLUINTEGER;
typedef SQLSMALLINT SQLRETURN;
typedef void *SQLHANDLE;
typedef SQLHANDLE SQLHENV;
typedef SQLHANDLE SQLHDBC;
typedef void *SQLPOINTER;
typedef WCHAR SQLWCHAR;

#define SQL_HANDLE_ENV 1
#define SQL_HANDLE_DBC 2
#define SQL_NULL_HANDLE nullptr
#define SQL_ATTR_ODBC_VERSION 200
#define SQL_OV_ODBC3 ((SQLPOINTER)3)
#define SQL_NTS (-3)
#define SQL_DRIVER_NOPROMPT 0
#define SQL_SUCCESS 0
#define SQL_SUCCESS_WITH_INFO 1

typedef SQLRETURN(WINAPI *PFN_SQLAllocHandle)(SQLSMALLINT, SQLHANDLE, SQLHANDLE *);
typedef SQLRETURN(WINAPI *PFN_SQLFreeHandle)(SQLSMALLINT, SQLHANDLE);
typedef SQLRETURN(WINAPI *PFN_SQLSetEnvAttr)(SQLHENV, SQLINTEGER, SQLPOINTER, SQLINTEGER);
typedef SQLRETURN(WINAPI *PFN_SQLDriverConnectW)(SQLHDBC, HWND, SQLWCHAR *, SQLSMALLINT, SQLWCHAR *, SQLSMALLINT,
                                                 SQLSMALLINT *, SQLUSMALLINT);
typedef SQLRETURN(WINAPI *PFN_SQLGetDiagRecW)(SQLSMALLINT, SQLHANDLE, SQLSMALLINT, SQLWCHAR *, SQLINTEGER *, SQLWCHAR *,
                                              SQLSMALLINT, SQLSMALLINT *);
typedef SQLRETURN(WINAPI *PFN_SQLDisconnect)(SQLHDBC);

static unsigned failures;

static void out(const char *s)
{
    DWORD n = 0, written;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &written, nullptr);
}

static void out_w(PCWSTR s)
{
    char buf[128];
    int i = 0;
    while (s[i] && i < 120) {
        buf[i] = (s[i] >= 0x20 && s[i] < 0x7f) ? (char)s[i] : '?';
        i++;
    }
    buf[i] = 0;
    out(buf);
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

static BOOL eq_w(PCWSTR a, PCWSTR b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static BOOL has_driver_entry(PCWSTR name)
{
    WCHAR path[300];
    int n = 0;
    PCWSTR prefix = L"SOFTWARE\\ODBC\\ODBCINST.INI\\";
    while (prefix[n]) {
        path[n] = prefix[n];
        n++;
    }
    int j = 0;
    while (name[j] && n < 298)
        path[n++] = name[j++];
    path[n] = 0;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return FALSE;
    WCHAR val[MAX_PATH];
    DWORD sz = sizeof(val), type = 0;
    LONG rc = RegQueryValueExW(key, L"Driver", nullptr, &type, (BYTE *)val, &sz);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS;
}

static PFN_SQLAllocHandle pAlloc;
static PFN_SQLFreeHandle pFree;
static PFN_SQLSetEnvAttr pSetEnv;
static PFN_SQLDriverConnectW pConnectW;
static PFN_SQLGetDiagRecW pDiagW;
static PFN_SQLDisconnect pDisconnect;

static SQLRETURN probe_sql_server(SQLHENV env, WCHAR state[6])
{
    state[0] = 0;
    SQLHDBC dbc = nullptr;
    if (pAlloc(SQL_HANDLE_DBC, env, &dbc) < 0)
        return -1;
    SQLRETURN rc = pConnectW(dbc, nullptr, L"Driver={SQL Server};Server=127.0.0.1,1;LoginTimeout=1;", SQL_NTS, nullptr,
                             0, nullptr, SQL_DRIVER_NOPROMPT);
    SQLINTEGER native = 0;
    SQLSMALLINT len = 0;
    WCHAR msg[256];
    msg[0] = 0;
    if (pDiagW(SQL_HANDLE_DBC, dbc, 1, state, &native, msg, 256, &len) >= 0) {
        state[5] = 0;
        out("DIAG state=");
        out_w(state);
        out(" msg=");
        out_w(msg);
        out("\r\n");
    }
    if (rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO)
        pDisconnect(dbc);
    pFree(SQL_HANDLE_DBC, dbc);
    return rc;
}

void mainCRTStartup(void)
{
    HMODULE odbc = LoadLibraryW(L"odbc32.dll");
    CHECK(odbc != nullptr, "load-odbc32");
    if (!odbc)
        ExitProcess(1);

    pAlloc = (PFN_SQLAllocHandle)GetProcAddress(odbc, "SQLAllocHandle");
    pFree = (PFN_SQLFreeHandle)GetProcAddress(odbc, "SQLFreeHandle");
    pSetEnv = (PFN_SQLSetEnvAttr)GetProcAddress(odbc, "SQLSetEnvAttr");
    pConnectW = (PFN_SQLDriverConnectW)GetProcAddress(odbc, "SQLDriverConnectW");
    pDiagW = (PFN_SQLGetDiagRecW)GetProcAddress(odbc, "SQLGetDiagRecW");
    pDisconnect = (PFN_SQLDisconnect)GetProcAddress(odbc, "SQLDisconnect");
    CHECK(pAlloc && pFree && pSetEnv && pConnectW && pDiagW && pDisconnect, "odbc-exports");
    if (failures)
        ExitProcess(1);

    SQLHENV env = nullptr;
    CHECK(pAlloc(SQL_HANDLE_ENV, SQL_NULL_HANDLE, &env) == SQL_SUCCESS, "alloc-env");
    CHECK(pSetEnv(env, SQL_ATTR_ODBC_VERSION, SQL_OV_ODBC3, 0) == SQL_SUCCESS, "set-odbc3");

    static const PCWSTR fallbacks[] = {
        L"ODBC Driver 17 for SQL Server",
        L"ODBC Driver 18 for SQL Server",
        L"ODBC Driver 13 for SQL Server",
        L"SQL Server Native Client 11.0",
    };
    BOOL has_legacy = has_driver_entry(L"SQL Server");
    BOOL has_fallback = FALSE;
    for (size_t i = 0; i < sizeof(fallbacks) / sizeof(fallbacks[0]); i++) {
        if (has_driver_entry(fallbacks[i]))
            has_fallback = TRUE;
    }

    WCHAR state[6];
    state[0] = 0;
    if (has_legacy || has_fallback) {
        probe_sql_server(env, state);
        CHECK(!eq_w(state, L"IM002") && !eq_w(state, L"IM003"), "installed-driver-resolves-and-loads");
    } else {
        probe_sql_server(env, state);
        CHECK(eq_w(state, L"IM002"), "missing-driver-reports-IM002");

        HKEY key = nullptr;
        DWORD disp = 0;
        LONG rc = RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ODBC\\ODBCINST.INI\\ODBC Driver 17 for SQL Server",
                                  0, nullptr, 0, KEY_WRITE, nullptr, &key, &disp);
        if (rc == ERROR_ACCESS_DENIED) {
            out("SKIP temp-fallback-reg-needs-admin\r\n");
        } else {
            CHECK(rc == ERROR_SUCCESS, "create-temp-fallback-key");
            if (rc == ERROR_SUCCESS) {
                static const WCHAR dummy[] = L"C:\\__mime_missing_odbc17__.dll";
                CHECK(RegSetValueExW(key, L"Driver", 0, REG_SZ, (const BYTE *)dummy, sizeof(dummy)) == ERROR_SUCCESS,
                      "set-temp-fallback-driver");
                RegCloseKey(key);

                probe_sql_server(env, state);
                CHECK(eq_w(state, L"IM003"), "fallback-resolves-to-ODBC17-IM003");

                if (disp == REG_CREATED_NEW_KEY)
                    RegDeleteKeyW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ODBC\\ODBCINST.INI\\ODBC Driver 17 for SQL Server");
            }
        }
    }

    pFree(SQL_HANDLE_ENV, env);
    out(failures ? "REGRESSION FAIL\r\n" : "REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
