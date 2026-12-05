#include <mime/win32/shlwapi.h>
#include <mime/win32/shobjidl.h>
#include <mime/win32/winuser.h>
static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
void mainCRTStartup(void) {
  CoInitializeEx(0, COINIT_APARTMENTTHREADED);
  IFileDialog *d = 0;
  HRESULT h = CoCreateInstance(&CLSID_FileOpenDialog, 0, CLSCTX_INPROC_SERVER,
                               &IID_IFileOpenDialog, (void **)&d);
  check(h == S_OK && d, "FileOpenDialog STA activation");
  if (d) {
    IFileDialogCustomize *c = 0;
    check(d->lpVtbl->QueryInterface(d, &IID_IFileDialogCustomize,
                                    (void **)&c) == S_OK &&
              c,
          "customize interface");
    if (c) {
      check(c->lpVtbl->AddComboBox(c, 100) == S_OK, "add combo");
      check(c->lpVtbl->AddComboBox(c, 100) == E_UNEXPECTED,
            "duplicate control rejected");
      DWORD selected = 99;
      check(c->lpVtbl->GetSelectedControlItem(c, 100, &selected) == E_FAIL,
            "combo has no implicit selection");
      check(c->lpVtbl->AddControlItem(c, 100, 7, L"seven") == S_OK, "add item");
      check(c->lpVtbl->AddControlItem(c, 100, 7, L"duplicate") == E_INVALIDARG,
            "duplicate item rejected");
      check(c->lpVtbl->SetSelectedControlItem(c, 100, 7) == S_OK,
            "select item");
      check(c->lpVtbl->GetSelectedControlItem(c, 100, &selected) == S_OK &&
                selected == 7,
            "selected value");
      check(c->lpVtbl->SetSelectedControlItem(c, 100, 8) == E_INVALIDARG,
            "missing item rejected");
      check(c->lpVtbl->AddPushButton(c, 101, L"button") == S_OK, "add button");
      check(c->lpVtbl->AddControlItem(c, 101, 1, L"bad") == E_NOINTERFACE,
            "non-container rejects item");
      check(c->lpVtbl->StartVisualGroup(c, 102, L"group") == S_OK,
            "open group");
      check(c->lpVtbl->StartVisualGroup(c, 103, L"nested") == E_UNEXPECTED,
            "nested group rejected");
      check(c->lpVtbl->EndVisualGroup(c) == S_OK, "end group");
      check(c->lpVtbl->EndVisualGroup(c) == E_UNEXPECTED,
            "end absent group rejected");
      check(c->lpVtbl->EnableOpenDropDown(c, 104) == S_OK, "open dropdown");
      check(c->lpVtbl->EnableOpenDropDown(c, 105) == E_UNEXPECTED,
            "duplicate open dropdown rejected");
      c->lpVtbl->Release(c);
    }
    check(d->lpVtbl->GetFileName(d, 0) == E_INVALIDARG,
          "null filename output rejected");
    HRESULT cancel = (HRESULT)0x800704c7;
    check(d->lpVtbl->Close(d, cancel) == S_OK, "close request before Show");
    check(d->lpVtbl->Show(d, 0) == cancel, "Show consumes pending close");
    d->lpVtbl->Release(d);
  }
  IShellItem *i = 0;
  WIN32_FIND_DATAW data = {0};
  data.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
  lstrcpyW(
      data.cFileName,
      L"batch9-nonexistent.txt"); /* missing shell item is represented only when
                                     explicitly requested by its parser */
  check(SHCreateItemFromParsingName(L"C:\\batch9-missing-item.txt", 0,
                                    &IID_IShellItem, (void **)&i) != S_OK ||
            i,
        "shell missing path returns consistent output");
  if (i)
    i->lpVtbl->Release(i);
  CoUninitialize();
  check(!failures, "BATCH9D DIALOG REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
