/*
 * Contract test for 9D 3b773b7f (MSI authored UI Dialog/Control/ControlEvent/ControlCondition/EventMapping)
 * and 9D 42ec318e (msiserver per-user cache, cross-SID overwrite/delete isolation, per-user icon folder, rollback).
 */
#include <mime/win32/msi.h>
#include <mime/win32/ole2.h>
#include <mime/win32/shlobj.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winsvc.h>
#include <mime/win32/winuser.h>

static unsigned failures;
static void check(BOOL ok, const char *s)
{
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(h, ok ? "PASS " : "FAIL ", 5, nullptr, nullptr);
    WriteFile(h, s, lstrlenA(s), nullptr, nullptr);
    WriteFile(h, "\r\n", 2, nullptr, nullptr);
    failures += !ok;
}

/* ------------------------------------------------------------------ minimal MSI compound builder */
static void encode_msi_name(PCWSTR name, BOOL table, WCHAR out_name[32])
{
    static const WCHAR alpha[] = L"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz._";
    ULONG count = 0;
    if (table)
        out_name[count++] = 0x4840;
    while (*name && count < 31) {
        int a = -1, b = -1;
        for (int i = 0; i < 64; i++)
            if (alpha[i] == *name) { a = i; break; }
        name++;
        if (*name)
            for (int i = 0; i < 64; i++)
                if (alpha[i] == *name) { b = i; break; }
        if (a < 0)
            out_name[count++] = name[-1];
        else if (b < 0)
            out_name[count++] = (WCHAR)(0x4800 + a);
        else {
            out_name[count++] = (WCHAR)(0x3800 + a + 64 * b);
            name++;
        }
    }
    out_name[count] = 0;
}

static BOOL write_stream(IStorage *stg, PCWSTR name, BOOL is_table, const void *bytes, ULONG size)
{
    WCHAR enc[32];
    encode_msi_name(name, is_table, enc);
    IStream *s = nullptr;
    if (FAILED(stg->lpVtbl->CreateStream(stg, enc, STGM_CREATE | STGM_WRITE | STGM_SHARE_EXCLUSIVE, 0, 0, &s)) || !s)
        return FALSE;
    ULONG wr = 0;
    HRESULT hr = s->lpVtbl->Write(s, bytes, size, &wr);
    s->lpVtbl->Release(s);
    return SUCCEEDED(hr) && wr == size;
}

typedef struct STRPOOL {
    const char *Items[256];
    USHORT Count;
} STRPOOL;

static USHORT sp_add(STRPOOL *p, const char *s)
{
    if (!s || !*s)
        return 0;
    for (USHORT i = 0; i < p->Count; i++)
        if (!lstrcmpA(p->Items[i], s))
            return (USHORT)(i + 1);
    p->Items[p->Count] = s;
    return ++p->Count;
}

static BOOL sp_write(IStorage *stg, const STRPOOL *p)
{
    BYTE pool[4 + 256 * 4];
    BYTE data[4096];
    ULONG doff = 0;
    pool[0] = 0xE4; pool[1] = 0x04; pool[2] = 0; pool[3] = 0;
    for (USHORT i = 0; i < p->Count; i++) {
        ULONG len = (ULONG)lstrlenA(p->Items[i]);
        memcpy(data + doff, p->Items[i], len);
        doff += len;
        pool[4 + i * 4 + 0] = (BYTE)(len & 0xFF);
        pool[4 + i * 4 + 1] = (BYTE)(len >> 8);
        pool[4 + i * 4 + 2] = 1;
        pool[4 + i * 4 + 3] = 0;
    }
    return write_stream(stg, L"_StringPool", TRUE, pool, 4 + (ULONG)p->Count * 4) &&
           write_stream(stg, L"_StringData", TRUE, data, doff);
}

typedef struct COL_DEF {
    const char *Table;
    USHORT Num;
    const char *Name;
    USHORT Type;
} COL_DEF;

/* Write column-major 2-byte/4-byte MSI table rows. Each cell is USHORT (or ULONG if width==4). */
static BOOL write_col_table(IStorage *stg, PCWSTR table_name, ULONG nrows, ULONG ncols,
                            const BYTE *widths, const ULONG *cells)
{
    BYTE buf[4096];
    ULONG pos = 0;
    for (ULONG c = 0; c < ncols; c++) {
        for (ULONG r = 0; r < nrows; r++) {
            ULONG v = cells[r * ncols + c];
            if (widths[c] == 2) {
                buf[pos++] = (BYTE)(v & 0xFF);
                buf[pos++] = (BYTE)((v >> 8) & 0xFF);
            } else {
                buf[pos++] = (BYTE)(v & 0xFF);
                buf[pos++] = (BYTE)((v >> 8) & 0xFF);
                buf[pos++] = (BYTE)((v >> 16) & 0xFF);
                buf[pos++] = (BYTE)((v >> 24) & 0xFF);
            }
        }
    }
    return write_stream(stg, table_name, TRUE, buf, pos);
}

static BOOL write_schema(IStorage *stg, STRPOOL *sp, const char *const *tables, ULONG ntables,
                         const COL_DEF *cols, ULONG ncols)
{
    USHORT tbl_ids[32];
    for (ULONG i = 0; i < ntables; i++)
        tbl_ids[i] = sp_add(sp, tables[i]);
    if (!write_stream(stg, L"_Tables", TRUE, tbl_ids, ntables * 2))
        return FALSE;
    USHORT col_buf[4 * 128];
    for (ULONG i = 0; i < ncols; i++) {
        col_buf[0 * ncols + i] = sp_add(sp, cols[i].Table);
        col_buf[1 * ncols + i] = (USHORT)(0x8000 | cols[i].Num);
        col_buf[2 * ncols + i] = sp_add(sp, cols[i].Name);
        col_buf[3 * ncols + i] = cols[i].Type;
    }
    return write_stream(stg, L"_Columns", TRUE, col_buf, ncols * 8);
}

/* ------------------------------------------------------------------ 3b773b7f UI Dialog test */

static volatile BOOL g_saw_disabled, g_saw_enabled, g_saw_finish_text, g_driver_done;

static HWND find_child_by_text(HWND dlg, PCWSTR prefix)
{
    for (HWND c = GetWindow(dlg, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        WCHAR txt[128] = {0};
        GetWindowTextW(c, txt, 128);
        if (wcsstr(txt, prefix))
            return c;
    }
    return nullptr;
}

static DWORD WINAPI ui_driver_thread(void *param)
{
    (void)param;
    /* Wait for WelcomeDlg ("MimeUIWelcome") */
    HWND welcome = nullptr;
    for (int i = 0; i < 300 && !welcome; i++) {
        welcome = FindWindowW(L"MsiDialogCloseClass", L"MimeUIWelcome");
        if (!welcome)
            Sleep(25);
    }
    if (welcome) {
        Sleep(100);
        HWND next_btn = find_child_by_text(welcome, L"NextStep");
        HWND chk = find_child_by_text(welcome, L"Accept License");
        if (next_btn && !IsWindowEnabled(next_btn))
            g_saw_disabled = TRUE;
        if (chk) {
            SendMessageW(chk, BM_CLICK, 0, 0);
            for (int i = 0; i < 100; i++) {
                if (next_btn && IsWindowEnabled(next_btn)) {
                    g_saw_enabled = TRUE;
                    break;
                }
                Sleep(20);
            }
        }
        if (next_btn && g_saw_enabled)
            SendMessageW(next_btn, BM_CLICK, 0, 0);
    }
    /* Wait for FinishDlg ("MimeUIFinish") */
    HWND fin = nullptr;
    for (int i = 0; i < 300 && !fin; i++) {
        fin = FindWindowW(L"MsiDialogCloseClass", L"MimeUIFinish");
        if (!fin)
            Sleep(25);
    }
    if (fin) {
        Sleep(100);
        if (find_child_by_text(fin, L"Final: FromDialogEvent"))
            g_saw_finish_text = TRUE;
        HWND done_btn = find_child_by_text(fin, L"FinishInstall");
        if (done_btn)
            SendMessageW(done_btn, BM_CLICK, 0, 0);
    }
    g_driver_done = TRUE;
    return 0;
}

static BOOL build_ui_msi(PCWSTR path)
{
    static const CLSID clsid_msi = {0x000C1084, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
    IStorage *stg = nullptr;
    if (FAILED(StgCreateDocfile(path, STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE, 0, &stg)) || !stg)
        return FALSE;
    stg->lpVtbl->SetClass(stg, &clsid_msi);

    STRPOOL sp = {{0}, 0};
    static const char *const tables[] = {
        "Property", "InstallUISequence", "InstallExecuteSequence", "Dialog", "Control",
        "ControlEvent", "ControlCondition", "EventMapping",
        "Directory", "Feature", "Component", "FeatureComponents", "Registry", "File",
    };
    /* Type codes: 0xAC48 = PK str(72), 0x8C48 = req str(72), 0x9CFF = null str(255),
       0x8102 = req i2, 0x9102 = null i2, 0x8104 = req i4, 0x9104 = null i4 */
    static const COL_DEF cols[] = {
        {"Property", 1, "Property", 0xAC48}, {"Property", 2, "Value", 0x9CFF},
        {"InstallUISequence", 1, "Action", 0xAC48}, {"InstallUISequence", 2, "Condition", 0x9CFF}, {"InstallUISequence", 3, "Sequence", 0x9102},
        {"InstallExecuteSequence", 1, "Action", 0xAC48}, {"InstallExecuteSequence", 2, "Condition", 0x9CFF}, {"InstallExecuteSequence", 3, "Sequence", 0x9102},
        {"Dialog", 1, "Dialog", 0xAC48}, {"Dialog", 2, "HCentering", 0x8102}, {"Dialog", 3, "VCentering", 0x8102},
        {"Dialog", 4, "Width", 0x8102}, {"Dialog", 5, "Height", 0x8102}, {"Dialog", 6, "Attributes", 0x9104},
        {"Dialog", 7, "Title", 0x9CFF}, {"Dialog", 8, "Control_First", 0x8C48}, {"Dialog", 9, "Control_Default", 0x9C48}, {"Dialog", 10, "Control_Cancel", 0x9C48},
        {"Control", 1, "Dialog_", 0xAC48}, {"Control", 2, "Control", 0xAC48}, {"Control", 3, "Type", 0x8C48},
        {"Control", 4, "X", 0x8102}, {"Control", 5, "Y", 0x8102}, {"Control", 6, "Width", 0x8102}, {"Control", 7, "Height", 0x8102},
        {"Control", 8, "Attributes", 0x9104}, {"Control", 9, "Property", 0x9C48}, {"Control", 10, "Text", 0x9CFF}, {"Control", 11, "Control_Next", 0x9C48}, {"Control", 12, "Help", 0x9CFF},
        {"ControlEvent", 1, "Dialog_", 0xAC48}, {"ControlEvent", 2, "Control_", 0xAC48}, {"ControlEvent", 3, "Event", 0xAC48},
        {"ControlEvent", 4, "Argument", 0xACFF}, {"ControlEvent", 5, "Condition", 0x9CFF}, {"ControlEvent", 6, "Ordering", 0x9102},
        {"ControlCondition", 1, "Dialog_", 0xAC48}, {"ControlCondition", 2, "Control_", 0xAC48}, {"ControlCondition", 3, "Action", 0xAC48}, {"ControlCondition", 4, "Condition", 0xACFF},
        {"EventMapping", 1, "Dialog_", 0xAC48}, {"EventMapping", 2, "Control_", 0xAC48}, {"EventMapping", 3, "Event", 0xAC48}, {"EventMapping", 4, "Attribute", 0x8C48},
        {"Directory", 1, "Directory", 0xAC48}, {"Directory", 2, "Directory_Parent", 0x9C48}, {"Directory", 3, "DefaultDir", 0x8CFF},
        {"Feature", 1, "Feature", 0xAC48}, {"Feature", 2, "Feature_Parent", 0x9C48}, {"Feature", 3, "Level", 0x8102}, {"Feature", 4, "Attributes", 0x8102},
        {"Component", 1, "Component", 0xAC48}, {"Component", 2, "ComponentId", 0x9C48}, {"Component", 3, "Directory_", 0x8C48}, {"Component", 4, "Attributes", 0x8102}, {"Component", 5, "Condition", 0x9CFF}, {"Component", 6, "KeyPath", 0x9C48},
        {"FeatureComponents", 1, "Feature_", 0xAC48}, {"FeatureComponents", 2, "Component_", 0xAC48},
        {"Registry", 1, "Registry", 0xAC48}, {"Registry", 2, "Root", 0x8102}, {"Registry", 3, "Key", 0x8CFF}, {"Registry", 4, "Name", 0x9CFF}, {"Registry", 5, "Value", 0x9CFF}, {"Registry", 6, "Component_", 0x8C48},
        {"File", 1, "File", 0xAC48}, {"File", 2, "Component_", 0x8C48}, {"File", 3, "FileName", 0x8CFF}, {"File", 4, "FileSize", 0x8104}, {"File", 5, "Version", 0x9C48}, {"File", 6, "Language", 0x9C14}, {"File", 7, "Attributes", 0x9102}, {"File", 8, "Sequence", 0x8102},
    };
    BOOL ok = write_schema(stg, &sp, tables, ARRAYSIZE(tables), cols, ARRAYSIZE(cols));

    /* Property */
    {
        BYTE w[] = {2, 2};
        ULONG rows[] = {
            sp_add(&sp, "ProductCode"), sp_add(&sp, "{A1B2C3D4-1111-2222-3333-444455556666}"),
            sp_add(&sp, "ProductLanguage"), sp_add(&sp, "1033"),
            sp_add(&sp, "ProductName"), sp_add(&sp, "MimeUiContract"),
            sp_add(&sp, "ProductVersion"), sp_add(&sp, "1.0.0"),
            sp_add(&sp, "Manufacturer"), sp_add(&sp, "MimeTest"),
            sp_add(&sp, "UI_PROP"), sp_add(&sp, "Initial"),
        };
        ok = ok && write_col_table(stg, L"Property", 6, 2, w, rows);
    }
    /* InstallUISequence */
    {
        BYTE w[] = {2, 2, 2};
        ULONG rows[] = {
            sp_add(&sp, "WelcomeDlg"), 0, 0x8000 + 100,
            sp_add(&sp, "ExecuteAction"), 0, 0x8000 + 200,
            sp_add(&sp, "FinishDlg"), 0, (USHORT)(0x8000 - 1),
        };
        ok = ok && write_col_table(stg, L"InstallUISequence", 3, 3, w, rows);
    }
    /* InstallExecuteSequence */
    {
        BYTE w[] = {2, 2, 2};
        ULONG rows[] = {
            sp_add(&sp, "CostInitialize"), 0, 0x8000 + 100,
            sp_add(&sp, "FileCost"), 0, 0x8000 + 200,
            sp_add(&sp, "CostFinalize"), 0, 0x8000 + 300,
            sp_add(&sp, "InstallValidate"), 0, 0x8000 + 400,
            sp_add(&sp, "InstallInitialize"), 0, 0x8000 + 500,
            sp_add(&sp, "WriteRegistryValues"), 0, 0x8000 + 600,
            sp_add(&sp, "InstallFinalize"), 0, 0x8000 + 700,
        };
        ok = ok && write_col_table(stg, L"InstallExecuteSequence", 7, 3, w, rows);
    }
    /* Dialog */
    {
        BYTE w[] = {2, 2, 2, 2, 2, 4, 2, 2, 2, 2};
        ULONG rows[] = {
            sp_add(&sp, "WelcomeDlg"), 0x8000 + 50, 0x8000 + 50, 0x8000 + 260, 0x8000 + 140, 0x80000003u,
            sp_add(&sp, "MimeUIWelcome"), sp_add(&sp, "AgreeChk"), sp_add(&sp, "NextBtn"), sp_add(&sp, "NextBtn"),
            sp_add(&sp, "FinishDlg"), 0x8000 + 50, 0x8000 + 50, 0x8000 + 260, 0x8000 + 140, 0x80000003u,
            sp_add(&sp, "MimeUIFinish"), sp_add(&sp, "DoneBtn"), sp_add(&sp, "DoneBtn"), sp_add(&sp, "DoneBtn"),
        };
        ok = ok && write_col_table(stg, L"Dialog", 2, 10, w, rows);
    }
    /* Control */
    {
        BYTE w[] = {2, 2, 2, 2, 2, 2, 2, 4, 2, 2, 2, 2};
        ULONG rows[] = {
            sp_add(&sp, "WelcomeDlg"), sp_add(&sp, "AgreeChk"), sp_add(&sp, "CheckBox"),
            0x8000 + 10, 0x8000 + 10, 0x8000 + 120, 0x8000 + 18, 0x80000003u, sp_add(&sp, "AGREE"), sp_add(&sp, "Accept License"), sp_add(&sp, "NextBtn"), 0,
            sp_add(&sp, "WelcomeDlg"), sp_add(&sp, "NextBtn"), sp_add(&sp, "PushButton"),
            0x8000 + 10, 0x8000 + 40, 0x8000 + 80, 0x8000 + 20, 0x80000003u, 0, sp_add(&sp, "NextStep"), sp_add(&sp, "AgreeChk"), 0,
            sp_add(&sp, "WelcomeDlg"), sp_add(&sp, "ProgBar"), sp_add(&sp, "ProgressBar"),
            0x8000 + 10, 0x8000 + 70, 0x8000 + 200, 0x8000 + 14, 0x80000003u, 0, sp_add(&sp, "Progress"), 0, 0,
            sp_add(&sp, "FinishDlg"), sp_add(&sp, "DoneTxt"), sp_add(&sp, "Text"),
            0x8000 + 10, 0x8000 + 10, 0x8000 + 220, 0x8000 + 20, 0x80000003u, 0, sp_add(&sp, "Final: [UI_PROP]"), 0, 0,
            sp_add(&sp, "FinishDlg"), sp_add(&sp, "DoneBtn"), sp_add(&sp, "PushButton"),
            0x8000 + 10, 0x8000 + 40, 0x8000 + 80, 0x8000 + 20, 0x80000003u, 0, sp_add(&sp, "FinishInstall"), sp_add(&sp, "DoneBtn"), 0,
        };
        ok = ok && write_col_table(stg, L"Control", 5, 12, w, rows);
    }
    /* ControlEvent */
    {
        BYTE w[] = {2, 2, 2, 2, 2, 2};
        ULONG rows[] = {
            sp_add(&sp, "WelcomeDlg"), sp_add(&sp, "NextBtn"), sp_add(&sp, "[UI_PROP]"), sp_add(&sp, "FromDialogEvent"), sp_add(&sp, "AGREE"), 0x8000 + 1,
            sp_add(&sp, "WelcomeDlg"), sp_add(&sp, "NextBtn"), sp_add(&sp, "EndDialog"), sp_add(&sp, "Return"), sp_add(&sp, "AGREE"), 0x8000 + 2,
            sp_add(&sp, "FinishDlg"), sp_add(&sp, "DoneBtn"), sp_add(&sp, "EndDialog"), sp_add(&sp, "Return"), sp_add(&sp, "1"), 0x8000 + 1,
        };
        ok = ok && write_col_table(stg, L"ControlEvent", 3, 6, w, rows);
    }
    /* ControlCondition */
    {
        BYTE w[] = {2, 2, 2, 2};
        ULONG rows[] = {
            sp_add(&sp, "WelcomeDlg"), sp_add(&sp, "NextBtn"), sp_add(&sp, "Disable"), sp_add(&sp, "NOT AGREE"),
            sp_add(&sp, "WelcomeDlg"), sp_add(&sp, "NextBtn"), sp_add(&sp, "Enable"), sp_add(&sp, "AGREE"),
        };
        ok = ok && write_col_table(stg, L"ControlCondition", 2, 4, w, rows);
    }
    /* EventMapping */
    {
        BYTE w[] = {2, 2, 2, 2};
        ULONG rows[] = {
            sp_add(&sp, "WelcomeDlg"), sp_add(&sp, "ProgBar"), sp_add(&sp, "SetProgress"), sp_add(&sp, "Progress"),
        };
        ok = ok && write_col_table(stg, L"EventMapping", 1, 4, w, rows);
    }
    /* Directory, Feature, Component, FeatureComponents, Registry */
    {
        BYTE w3[] = {2, 2, 2};
        ULONG dir[] = {sp_add(&sp, "TARGETDIR"), 0, sp_add(&sp, "SourceDir")};
        ok = ok && write_col_table(stg, L"Directory", 1, 3, w3, dir);

        BYTE w4[] = {2, 2, 2, 2};
        ULONG feat[] = {sp_add(&sp, "Main"), 0, 0x8000 + 1, 0x8000 + 0};
        ok = ok && write_col_table(stg, L"Feature", 1, 4, w4, feat);

        BYTE w6[] = {2, 2, 2, 2, 2, 2};
        ULONG comp[] = {sp_add(&sp, "C1"), sp_add(&sp, "{B1B2C3D4-1111-2222-3333-444455556666}"), sp_add(&sp, "TARGETDIR"), 0x8000 + 4, 0, sp_add(&sp, "R1")};
        ok = ok && write_col_table(stg, L"Component", 1, 6, w6, comp);

        BYTE w2[] = {2, 2};
        ULONG fc[] = {sp_add(&sp, "Main"), sp_add(&sp, "C1")};
        ok = ok && write_col_table(stg, L"FeatureComponents", 1, 2, w2, fc);

        ULONG reg[] = {
            sp_add(&sp, "R1"), 0x8000 + 1 /* HKCU */, sp_add(&sp, "Software\\MimeBatch9dUiTest"), sp_add(&sp, "FinalProp"), sp_add(&sp, "[UI_PROP]"), sp_add(&sp, "C1"),
            sp_add(&sp, "R2"), 0x8000 + 1 /* HKCU */, sp_add(&sp, "Software\\MimeBatch9dUiTest"), sp_add(&sp, "AgreeVal"), sp_add(&sp, "[AGREE]"), sp_add(&sp, "C1"),
        };
        ok = ok && write_col_table(stg, L"Registry", 2, 6, w6, reg);
        ok = ok && write_stream(stg, L"File", TRUE, "", 0);
    }
    ok = ok && sp_write(stg, &sp);
    stg->lpVtbl->Release(stg);
    return ok;
}

static void test_3b773b7f_ui(void)
{
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\MimeBatch9dUiTest");
    WCHAR tmp[MAX_PATH], msi[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf(msi, MAX_PATH, L"%lsbatch9d-ui-test.msi", tmp);
    DeleteFileW(msi);
    check(build_ui_msi(msi), "3b773b7f: build controlled MSI with Dialog/Control/Event/Condition/EventMapping");

    MsiSetInternalUI(INSTALLUILEVEL_FULL, nullptr);
    HANDLE th = CreateThread(nullptr, 0, ui_driver_thread, nullptr, 0, nullptr);
    UINT rc = MsiInstallProductW(msi, L"");
    if (th) {
        WaitForSingleObject(th, 10000);
        CloseHandle(th);
    }
    check(rc == ERROR_SUCCESS, "3b773b7f: MsiInstallProductW with full UI succeeds");
    check(g_saw_disabled, "3b773b7f: ControlCondition initially disables NextBtn (NOT AGREE)");
    check(g_saw_enabled, "3b773b7f: CheckBox toggles AGREE and ControlCondition enables NextBtn");
    check(g_saw_finish_text, "3b773b7f: ControlEvent sets UI_PROP and FinishDlg formats [UI_PROP]");

    WCHAR val[64] = {0}, agree[32] = {0};
    DWORD vsz = sizeof(val), asz = sizeof(agree);
    check(RegGetValueW(HKEY_CURRENT_USER, L"Software\\MimeBatch9dUiTest", L"FinalProp", RRF_RT_REG_SZ, nullptr, val, &vsz) == ERROR_SUCCESS &&
              !lstrcmpW(val, L"FromDialogEvent"),
          "3b773b7f: ExecuteAction persisted final UI_PROP=FromDialogEvent");
    check(RegGetValueW(HKEY_CURRENT_USER, L"Software\\MimeBatch9dUiTest", L"AgreeVal", RRF_RT_REG_SZ, nullptr, agree, &asz) == ERROR_SUCCESS &&
              !lstrcmpW(agree, L"1"),
          "3b773b7f: ExecuteAction persisted AGREE=1");

    /* Clean up */
    MsiSetInternalUI(INSTALLUILEVEL_NONE, nullptr);
    MsiInstallProductW(msi, L"REMOVE=ALL");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\MimeBatch9dUiTest");
    DeleteFileW(msi);
}

/* ------------------------------------------------------------------ 42ec318e per-user cache, SID isolation, icons, rollback */

#define MIME_MSI_SERVER_PIPE L"\\\\.\\pipe\\MsiServer"
enum { MIME_MSI_SERVER_CACHE = 1, MIME_MSI_SERVER_REMOVE = 2 };
typedef struct MIME_MSI_SERVER_REQUEST {
    DWORD Operation;
    WCHAR Product[33];
    WCHAR Source[1024];
} MIME_MSI_SERVER_REQUEST;

static DWORD call_msiserver(DWORD op, PCWSTR packed, PCWSTR source)
{
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm) {
        SC_HANDLE svc = OpenServiceW(scm, L"msiserver", SERVICE_START);
        if (svc) {
            StartServiceW(svc, 0, nullptr);
            CloseServiceHandle(svc);
        }
        CloseServiceHandle(scm);
    }
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 60 && pipe == INVALID_HANDLE_VALUE; i++) {
        pipe = CreateFileW(MIME_MSI_SERVER_PIPE, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           SECURITY_SQOS_PRESENT | SECURITY_IMPERSONATION, nullptr);
        if (pipe == INVALID_HANDLE_VALUE)
            Sleep(100);
    }
    if (pipe == INVALID_HANDLE_VALUE)
        return GetLastError();
    DWORD mode = PIPE_READMODE_MESSAGE;
    SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);
    MIME_MSI_SERVER_REQUEST req = {0};
    req.Operation = op;
    lstrcpynW(req.Product, packed, 33);
    if (source)
        lstrcpynW(req.Source, source, 1024);
    DWORD res = ERROR_GEN_FAILURE, done = 0;
    if (!WriteFile(pipe, &req, sizeof(req), &done, nullptr) ||
        !ReadFile(pipe, &res, sizeof(res), &done, nullptr) || done != sizeof(res))
        res = GetLastError();
    CloseHandle(pipe);
    return res;
}

static BOOL build_peruser_icon_msi(PCWSTR path, PCWSTR prod_guid, BOOL force_fail_rollback)
{
    static const CLSID clsid_msi = {0x000C1084, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
    IStorage *stg = nullptr;
    if (FAILED(StgCreateDocfile(path, STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE, 0, &stg)) || !stg)
        return FALSE;
    stg->lpVtbl->SetClass(stg, &clsid_msi);
    STRPOOL sp = {{0}, 0};
    static const char *const tables[] = {
        "Property", "InstallExecuteSequence", "Directory", "Feature", "Component", "FeatureComponents", "CustomAction", "File",
    };
    static const COL_DEF cols[] = {
        {"Property", 1, "Property", 0xAC48}, {"Property", 2, "Value", 0x9CFF},
        {"InstallExecuteSequence", 1, "Action", 0xAC48}, {"InstallExecuteSequence", 2, "Condition", 0x9CFF}, {"InstallExecuteSequence", 3, "Sequence", 0x9102},
        {"Directory", 1, "Directory", 0xAC48}, {"Directory", 2, "Directory_Parent", 0x9C48}, {"Directory", 3, "DefaultDir", 0x8CFF},
        {"Feature", 1, "Feature", 0xAC48}, {"Feature", 2, "Feature_Parent", 0x9C48}, {"Feature", 3, "Level", 0x8102}, {"Feature", 4, "Attributes", 0x8102},
        {"Component", 1, "Component", 0xAC48}, {"Component", 2, "ComponentId", 0x9C48}, {"Component", 3, "Directory_", 0x8C48}, {"Component", 4, "Attributes", 0x8102}, {"Component", 5, "Condition", 0x9CFF}, {"Component", 6, "KeyPath", 0x9C48},
        {"FeatureComponents", 1, "Feature_", 0xAC48}, {"FeatureComponents", 2, "Component_", 0xAC48},
        {"CustomAction", 1, "Action", 0xAC48}, {"CustomAction", 2, "Type", 0x8102}, {"CustomAction", 3, "Source", 0x9C48}, {"CustomAction", 4, "Target", 0x9CFF},
        {"File", 1, "File", 0xAC48}, {"File", 2, "Component_", 0x8C48}, {"File", 3, "FileName", 0x8CFF}, {"File", 4, "FileSize", 0x8104}, {"File", 5, "Version", 0x9C48}, {"File", 6, "Language", 0x9C14}, {"File", 7, "Attributes", 0x9102}, {"File", 8, "Sequence", 0x8102},
    };
    BOOL ok = write_schema(stg, &sp, tables, ARRAYSIZE(tables), cols, ARRAYSIZE(cols));
    char prod_a[64] = {0};
    for (int i = 0; prod_guid[i] && i < 63; i++) prod_a[i] = (char)prod_guid[i];
    {
        BYTE w[] = {2, 2};
        ULONG rows[] = {
            sp_add(&sp, "ProductCode"), sp_add(&sp, prod_a),
            sp_add(&sp, "ProductLanguage"), sp_add(&sp, "1033"),
            sp_add(&sp, "ProductName"), sp_add(&sp, "MimePerUserIcon"),
            sp_add(&sp, "ProductVersion"), sp_add(&sp, "1.0.0"),
            sp_add(&sp, "Manufacturer"), sp_add(&sp, "MimeTest"),
            sp_add(&sp, "ARPPRODUCTICON"), sp_add(&sp, "app.ico"),
        };
        ok = ok && write_col_table(stg, L"Property", 6, 2, w, rows);
    }
    {
        BYTE w[] = {2, 2, 2};
        ULONG rows[] = {
            sp_add(&sp, "CostInitialize"), 0, 0x8000 + 100,
            sp_add(&sp, "FileCost"), 0, 0x8000 + 200,
            sp_add(&sp, "CostFinalize"), 0, 0x8000 + 300,
            sp_add(&sp, "InstallValidate"), 0, 0x8000 + 400,
            sp_add(&sp, "InstallInitialize"), 0, 0x8000 + 500,
            sp_add(&sp, "RegisterProduct"), 0, 0x8000 + 600,
            sp_add(&sp, "FailAction"), force_fail_rollback ? sp_add(&sp, "1") : sp_add(&sp, "0"), 0x8000 + 650,
            sp_add(&sp, "InstallFinalize"), 0, 0x8000 + 700,
        };
        ok = ok && write_col_table(stg, L"InstallExecuteSequence", 8, 3, w, rows);
    }
    {
        BYTE w3[] = {2, 2, 2};
        ULONG dir[] = {sp_add(&sp, "TARGETDIR"), 0, sp_add(&sp, "SourceDir")};
        ok = ok && write_col_table(stg, L"Directory", 1, 3, w3, dir);
        BYTE w4[] = {2, 2, 2, 2};
        ULONG feat[] = {sp_add(&sp, "Main"), 0, 0x8000 + 1, 0x8000 + 0};
        ok = ok && write_col_table(stg, L"Feature", 1, 4, w4, feat);
        BYTE w6[] = {2, 2, 2, 2, 2, 2};
        ULONG comp[] = {sp_add(&sp, "C1"), sp_add(&sp, "{C1B2C3D4-1111-2222-3333-444455556666}"), sp_add(&sp, "TARGETDIR"), 0x8000 + 0, 0, 0};
        ok = ok && write_col_table(stg, L"Component", 1, 6, w6, comp);
        BYTE w2[] = {2, 2};
        ULONG fc[] = {sp_add(&sp, "Main"), sp_add(&sp, "C1")};
        ok = ok && write_col_table(stg, L"FeatureComponents", 1, 2, w2, fc);
        /* Type 19 = error custom action -> forces rollback! */
        ULONG ca[] = {sp_add(&sp, "FailAction"), 0x8000 + 19, 0, sp_add(&sp, "ForcedRollback")};
        ok = ok && write_col_table(stg, L"CustomAction", 1, 4, w4, ca);
        ok = ok && write_stream(stg, L"File", TRUE, "", 0);
    }
    static const BYTE dummy_ico[] = {0, 0, 1, 0, 1, 0, 16, 16, 0, 0, 1, 0, 32, 0, 4, 0, 0, 0, 22, 0, 0, 0, 'I', 'C', 'O', '1'};
    ok = ok && write_stream(stg, L"Icon.app.ico", FALSE, dummy_ico, sizeof(dummy_ico));
    ok = ok && sp_write(stg, &sp);
    stg->lpVtbl->Release(stg);
    return ok;
}

static void test_42ec318e_peruser(void)
{
    WCHAR tmp[MAX_PATH], appdata[MAX_PATH], windir[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    SHGetFolderPathW(nullptr, CSIDL_APPDATA | CSIDL_FLAG_CREATE, nullptr, SHGFP_TYPE_CURRENT, appdata);
    GetWindowsDirectoryW(windir, MAX_PATH);

    /* Part A: Per-user icon folder (%APPDATA%\Microsoft\Installer\<ProductCode>\app.ico) */
    WCHAR msi_ok[MAX_PATH], user_icon[MAX_PATH], mach_icon[MAX_PATH];
    const WCHAR *prod_a = L"{D1D2D3D4-1234-5678-9ABC-DEF012345678}";
    _snwprintf(msi_ok, MAX_PATH, L"%lsbatch9d-peruser-ok.msi", tmp);
    _snwprintf(user_icon, MAX_PATH, L"%ls\\Microsoft\\Installer\\%ls\\app.ico", appdata, prod_a);
    _snwprintf(mach_icon, MAX_PATH, L"%ls\\Installer\\%ls\\app.ico", windir, prod_a);
    DeleteFileW(msi_ok);
    DeleteFileW(user_icon);
    DeleteFileW(mach_icon);

    check(build_peruser_icon_msi(msi_ok, prod_a, FALSE), "42ec318e: build per-user MSI with Icon.app.ico");
    MsiSetInternalUI(INSTALLUILEVEL_NONE, nullptr);
    check(MsiInstallProductW(msi_ok, L"") == ERROR_SUCCESS, "42ec318e: per-user MSI install succeeds");
    check(GetFileAttributesW(user_icon) != INVALID_FILE_ATTRIBUTES, "42ec318e: per-user icon placed in %APPDATA%\\Microsoft\\Installer\\<ProductCode>");
    check(GetFileAttributesW(mach_icon) == INVALID_FILE_ATTRIBUTES, "42ec318e: per-user icon NOT placed in Windows\\Installer");
    check(MsiInstallProductW(msi_ok, L"REMOVE=ALL") == ERROR_SUCCESS, "42ec318e: per-user MSI uninstall succeeds");
    check(GetFileAttributesW(user_icon) == INVALID_FILE_ATTRIBUTES, "42ec318e: per-user icon removed on uninstall");

    /* Part B: Rollback cleans up per-user icon and cached package */
    WCHAR msi_rb[MAX_PATH], rb_icon[MAX_PATH];
    const WCHAR *prod_rb = L"{E1E2E3E4-1234-5678-9ABC-DEF012345678}";
    _snwprintf(msi_rb, MAX_PATH, L"%lsbatch9d-peruser-rb.msi", tmp);
    _snwprintf(rb_icon, MAX_PATH, L"%ls\\Microsoft\\Installer\\%ls\\app.ico", appdata, prod_rb);
    DeleteFileW(msi_rb);
    DeleteFileW(rb_icon);
    check(build_peruser_icon_msi(msi_rb, prod_rb, TRUE), "42ec318e: build failing per-user MSI for rollback");
    UINT rb_rc = MsiInstallProductW(msi_rb, L"");
    check(rb_rc != ERROR_SUCCESS, "42ec318e: failing custom action aborts install and rolls back");
    check(GetFileAttributesW(rb_icon) == INVALID_FILE_ATTRIBUTES, "42ec318e: rollback leaves no per-user icon behind");

    /* Part C: msiserver pipe per-SID cache, remove, and cross-SID overwrite/delete negative tests */
    const WCHAR *p_own = L"11112222333344445555666677778888";
    const WCHAR *p_other = L"AABBCCDD11223344556677889900EEFF";
    WCHAR own_cached[MAX_PATH], other_cached[MAX_PATH], other_src[MAX_PATH];
    _snwprintf(own_cached, MAX_PATH, L"%ls\\Installer\\%ls.msi", windir, p_own);
    _snwprintf(other_cached, MAX_PATH, L"%ls\\Installer\\%ls.msi", windir, p_other);
    _snwprintf(other_src, MAX_PATH, L"%lsbatch9d-attacker.msi", tmp);
    {
        HANDLE f = CreateFileW(other_src, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        DWORD wr = 0;
        if (f != INVALID_HANDLE_VALUE) { WriteFile(f, "ATTACKER_OVERWRITE", 18, &wr, nullptr); CloseHandle(f); }
    }
    /* C1: Own SID cache & remove via msiserver */
    check(call_msiserver(MIME_MSI_SERVER_CACHE, p_own, msi_ok) == ERROR_SUCCESS, "42ec318e: msiserver caches package for caller SID");
    check(GetFileAttributesW(own_cached) != INVALID_FILE_ATTRIBUTES, "42ec318e: cached package exists in Windows\\Installer");
    check(call_msiserver(MIME_MSI_SERVER_REMOVE, p_own, nullptr) == ERROR_SUCCESS, "42ec318e: msiserver removes package for owning SID");
    check(GetFileAttributesW(own_cached) == INVALID_FILE_ATTRIBUTES, "42ec318e: cached package deleted after owning SID remove");

    /* C2: Real different SID (S-1-5-18 via SYSTEM service) caches p_other -> caller SID MUST be denied overwrite & delete! */
    WCHAR sys_src[MAX_PATH], svc_done[MAX_PATH], self_exe[MAX_PATH], svc_exe[MAX_PATH], wtemp[MAX_PATH];
    _snwprintf(wtemp, MAX_PATH, L"%ls\\Temp", windir);
    CreateDirectoryW(wtemp, nullptr);
    _snwprintf(sys_src, MAX_PATH, L"%ls\\batch9d-sys-owner.msi", wtemp);
    _snwprintf(svc_done, MAX_PATH, L"%ls\\batch9d-sys-svc.done", wtemp);
    _snwprintf(svc_exe, MAX_PATH, L"%ls\\batch9d-msi-svc.exe", wtemp);
    GetModuleFileNameW(nullptr, self_exe, MAX_PATH);
    DeleteFileW(svc_done);
    DeleteFileW(svc_exe);
    BOOL cp_ok = CopyFileW(self_exe, svc_exe, FALSE);
    DWORD cp_err = cp_ok ? 0 : GetLastError();
    {
        HANDLE f = CreateFileW(sys_src, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        DWORD wr = 0;
        if (f != INVALID_HANDLE_VALUE) { WriteFile(f, "OTHER_SID_OWNED_MSI", 19, &wr, nullptr); CloseHandle(f); }
    }
    BOOL sys_cached = FALSE;
    DWORD dbg_scm = 0, dbg_svc = 0, dbg_start = 0, dbg_rc = 9999;
    {
        SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
        if (!scm) dbg_scm = GetLastError();
        if (scm) {
            WCHAR cmd[MAX_PATH * 2];
            _snwprintf(cmd, ARRAYSIZE(cmd), L"\"%ls\" --sys-cache", svc_exe);
            SC_HANDLE svc = CreateServiceW(scm, L"MimeBatch9dMsiSid", L"MimeBatch9dMsiSid", SERVICE_ALL_ACCESS,
                                           SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                           cmd, nullptr, nullptr, nullptr, nullptr, nullptr);
            if (!svc) dbg_svc = GetLastError();
            if (svc) {
                if (!StartServiceW(svc, 0, nullptr)) dbg_start = GetLastError();
                for (int i = 0; i < 100 && !sys_cached; i++) {
                    Sleep(100);
                    HANDLE df = CreateFileW(svc_done, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
                    if (df != INVALID_HANDLE_VALUE) {
                        char b[8] = {0}; DWORD got = 0;
                        ReadFile(df, b, 8, &got, nullptr);
                        CloseHandle(df);
                        if (got >= 8) memcpy(&dbg_rc, b + 4, 4);
                        sys_cached = (got >= 4 && !memcmp(b, "OK00", 4));
                        if (got >= 4 && !sys_cached) break;
                    }
                }
                DeleteService(svc);
                CloseServiceHandle(svc);
            }
            CloseServiceHandle(scm);
        }
    }
    {
        char dmsg[160];
        wsprintfA(dmsg, "42ec318e: real different SID (S-1-5-18) caches p_other (cp=%lu scm=%lu svc=%lu st=%lu rc=%lu)",
                  cp_err, dbg_scm, dbg_svc, dbg_start, dbg_rc);
        check(sys_cached, dmsg);
    }
    check(call_msiserver(MIME_MSI_SERVER_CACHE, p_other, other_src) == ERROR_ACCESS_DENIED,
          "42ec318e: different SID cannot overwrite another SID's cached MSI (ERROR_ACCESS_DENIED)");
    check(call_msiserver(MIME_MSI_SERVER_REMOVE, p_other, nullptr) == ERROR_ACCESS_DENIED,
          "42ec318e: different SID cannot delete another SID's cached MSI (ERROR_ACCESS_DENIED)");
    /* Verify other SID's bytes are completely untouched */
    char verify_buf[32] = {0};
    DWORD rd = 0;
    HANDLE vf = CreateFileW(other_cached, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    BOOL intact = vf != INVALID_HANDLE_VALUE && ReadFile(vf, verify_buf, 19, &rd, nullptr) && rd == 19 && !memcmp(verify_buf, "OTHER_SID_OWNED_MSI", 19);
    if (vf != INVALID_HANDLE_VALUE) CloseHandle(vf);
    check(intact, "42ec318e: other SID's cached MSI content remains intact after cross-SID attacks");

    /* Ask S-1-5-18 service to clean up its own cached p_other */
    DeleteFileW(svc_done);
    {
        SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
        if (scm) {
            WCHAR cmd[MAX_PATH * 2];
            _snwprintf(cmd, ARRAYSIZE(cmd), L"\"%ls\" --sys-remove", svc_exe);
            SC_HANDLE svc = CreateServiceW(scm, L"MimeBatch9dMsiSidRm", L"MimeBatch9dMsiSidRm", SERVICE_ALL_ACCESS,
                                           SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                           cmd, nullptr, nullptr, nullptr, nullptr, nullptr);
            if (svc) {
                StartServiceW(svc, 0, nullptr);
                for (int i = 0; i < 80; i++) {
                    if (GetFileAttributesW(svc_done) != INVALID_FILE_ATTRIBUTES) break;
                    Sleep(100);
                }
                DeleteService(svc);
                CloseServiceHandle(svc);
            }
            CloseServiceHandle(scm);
        }
    }
    check(GetFileAttributesW(other_cached) == INVALID_FILE_ATTRIBUTES, "42ec318e: owning SID (S-1-5-18) cleanly removes its cached MSI");

    DeleteFileW(svc_done);
    DeleteFileW(svc_exe);
    DeleteFileW(sys_src);
    DeleteFileW(other_src);
    DeleteFileW(msi_ok);
    DeleteFileW(msi_rb);
}

void mainCRTStartup(void)
{
    const WCHAR *cmd = GetCommandLineW();
    if (wcsstr(cmd, L"--sys-cache") || wcsstr(cmd, L"--sys-remove")) {
        WCHAR windir[MAX_PATH], sys_src[MAX_PATH], svc_done[MAX_PATH];
        GetWindowsDirectoryW(windir, MAX_PATH);
        _snwprintf(sys_src, MAX_PATH, L"%ls\\Temp\\batch9d-sys-owner.msi", windir);
        _snwprintf(svc_done, MAX_PATH, L"%ls\\Temp\\batch9d-sys-svc.done", windir);
        const WCHAR *p_other = L"AABBCCDD11223344556677889900EEFF";
        DWORD rc = wcsstr(cmd, L"--sys-cache")
                       ? call_msiserver(MIME_MSI_SERVER_CACHE, p_other, sys_src)
                       : call_msiserver(MIME_MSI_SERVER_REMOVE, p_other, nullptr);
        HANDLE df = CreateFileW(svc_done, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (df != INVALID_HANDLE_VALUE) {
            DWORD wr = 0;
            WriteFile(df, rc == ERROR_SUCCESS ? "OK00" : "FAIL", 4, &wr, nullptr);
            WriteFile(df, &rc, sizeof(rc), &wr, nullptr);
            CloseHandle(df);
        }
        ExitProcess(0);
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    test_3b773b7f_ui();
    test_42ec318e_peruser();
    CoUninitialize();
    check(!failures, "BATCH9D MSI CONTRACT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
