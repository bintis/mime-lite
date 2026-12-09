/* Regression test for large subkey (AVL tree) and value (hash table) scaling without journal bloat. */
#include <mime/win32/winbase.h>

#define ERROR_NO_MORE_ITEMS 259L

static unsigned failures;

static void out(const char *s)
{
    DWORD n = 0, w;
    while (s[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), s, n, &w, nullptr);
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

static void fmt_key(PWSTR out_name, int idx)
{
    /* Insert out-of-order: reverse/interleaved order to exercise AVL rotations. */
    out_name[0] = L'K';
    out_name[1] = (WCHAR)(L'0' + (idx / 1000) % 10);
    out_name[2] = (WCHAR)(L'0' + (idx / 100) % 10);
    out_name[3] = (WCHAR)(L'0' + (idx / 10) % 10);
    out_name[4] = (WCHAR)(L'0' + idx % 10);
    out_name[5] = 0;
}

static BOOL wcs_eq(PCWSTR a, PCWSTR b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

void mainCRTStartup(void)
{
    HKEY root = nullptr;
    DWORD disp = 0;
    LSTATUS rc = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\__mime_reg_scale", 0, nullptr, REG_OPTION_VOLATILE,
                                 KEY_ALL_ACCESS, nullptr, &root, &disp);
    CHECK(rc == ERROR_SUCCESS && root != nullptr, "create-volatile-root");
    if (rc != ERROR_SUCCESS)
        ExitProcess(1);

    const int NKEYS = 2000;
    const int NVALS = 1000;
    WCHAR name[32];

    for (int i = 0; i < NKEYS; i++) {
        int id = (i * 7919) % NKEYS; /* coprime stride: pseudorandom permutation */
        fmt_key(name, id);
        HKEY sub = nullptr;
        rc = RegCreateKeyExW(root, name, 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &sub, &disp);
        if (rc != ERROR_SUCCESS) {
            CHECK(FALSE, "create-2000-subkeys");
            break;
        }
        RegCloseKey(sub);
    }
    CHECK(rc == ERROR_SUCCESS, "create-2000-subkeys");

    for (int i = 0; i < NVALS; i++) {
        fmt_key(name, (i * 997) % NVALS);
        DWORD val = (DWORD)((i * 997) % NVALS);
        rc = RegSetValueExW(root, name, 0, 4 /* REG_DWORD */, (const BYTE *)&val, sizeof(val));
        if (rc != ERROR_SUCCESS) {
            CHECK(FALSE, "set-1000-values");
            break;
        }
    }
    CHECK(rc == ERROR_SUCCESS, "set-1000-values");

    DWORD subkeys = 0, max_sub = 0, vals = 0, max_vname = 0, max_vdata = 0;
    rc = RegQueryInfoKeyW(root, nullptr, nullptr, nullptr, &subkeys, &max_sub, nullptr, &vals, &max_vname, &max_vdata,
                          nullptr, nullptr);
    CHECK(rc == ERROR_SUCCESS && subkeys == NKEYS && max_sub == 5 && vals == NVALS && max_vname == 5 &&
              max_vdata == sizeof(DWORD),
          "query-info-counts");

    /* Check sorted subkey enumeration at boundary and midpoint indices. */
    WCHAR enum_buf[32], expected[32];
    DWORD len = 32;
    BOOL enum_ok = TRUE;
    int check_indices[] = {0, 1, 777, 1500, 1999};
    for (size_t k = 0; k < sizeof(check_indices) / sizeof(check_indices[0]); k++) {
        int idx = check_indices[k];
        len = 32;
        fmt_key(expected, idx);
        if (RegEnumKeyExW(root, (DWORD)idx, enum_buf, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS ||
            !wcs_eq(enum_buf, expected)) {
            enum_ok = FALSE;
            break;
        }
    }
    len = 32;
    if (RegEnumKeyExW(root, NKEYS, enum_buf, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_NO_MORE_ITEMS)
        enum_ok = FALSE;
    CHECK(enum_ok, "sorted-subkey-enum");

    /* Verify value lookup, update, and deletion. */
    BOOL val_ok = TRUE;
    for (int i = 0; i < NVALS; i += 7) {
        fmt_key(name, i);
        DWORD got = 0, sz = sizeof(got), type = 0;
        if (RegQueryValueExW(root, name, nullptr, &type, (BYTE *)&got, &sz) != ERROR_SUCCESS || got != (DWORD)i) {
            val_ok = FALSE;
            break;
        }
    }
    CHECK(val_ok, "query-hashed-values");

    for (int i = 0; i < NVALS; i += 2) {
        fmt_key(name, i);
        if (RegDeleteValueW(root, name) != ERROR_SUCCESS) {
            CHECK(FALSE, "delete-half-values");
            goto cleanup;
        }
    }
    CHECK(TRUE, "delete-half-values");

    BOOL remain_ok = TRUE;
    for (int i = 0; i < NVALS; i += 11) {
        fmt_key(name, i);
        DWORD got = 0, sz = sizeof(got);
        LSTATUS q = RegQueryValueExW(root, name, nullptr, nullptr, (BYTE *)&got, &sz);
        if ((i % 2 == 0 && q == ERROR_SUCCESS) || (i % 2 != 0 && (q != ERROR_SUCCESS || got != (DWORD)i))) {
            remain_ok = FALSE;
            break;
        }
    }
    CHECK(remain_ok, "verify-deleted-and-kept-values");

cleanup:
    /* Delete half the subkeys in mixed order to exercise AVL deletion rebalancing. */
    BOOL del_ok = TRUE;
    for (int i = 0; i < NKEYS; i += 2) {
        fmt_key(name, (i * 7919) % NKEYS);
        if (RegDeleteKeyW(root, name) != ERROR_SUCCESS) {
            del_ok = FALSE;
            break;
        }
    }
    CHECK(del_ok, "delete-half-subkeys");

    for (int i = 1; i < NKEYS; i += 2) {
        fmt_key(name, (i * 7919) % NKEYS);
        if (RegDeleteKeyW(root, name) != ERROR_SUCCESS) {
            del_ok = FALSE;
            break;
        }
    }
    CHECK(del_ok, "delete-remaining-subkeys");

    RegCloseKey(root);
    CHECK(RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\__mime_reg_scale") == ERROR_SUCCESS, "delete-root");

    out(failures ? "REGRESSION FAIL\r\n" : "REGRESSION PASS\r\n");
    ExitProcess(failures ? 1 : 0);
}
