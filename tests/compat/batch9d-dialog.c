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
      check(c->lpVtbl->EnableOpenDropDown(c, 140) == E_UNEXPECTED,
            "only one open dropdown exists");
      CDCONTROLSTATEF state = 99;
      check(c->lpVtbl->GetControlState(c, 104, &state) == E_NOTIMPL &&
                c->lpVtbl->SetControlState(c, 104, CDCS_ENABLEDVISIBLE) == E_NOTIMPL,
            "open dropdown has no ordinary control state");
      check(c->lpVtbl->SetControlLabel(c, 104, L"drop") == E_NOTIMPL,
            "open dropdown label is not settable");
      check(c->lpVtbl->AddControlItem(c, 104, 1, L"first") == S_OK,
            "open dropdown item");
      DWORD drop = 0;
      check(c->lpVtbl->GetSelectedControlItem(c, 104, &drop) == S_OK && drop == 1,
            "open dropdown answers its first item");
      check(c->lpVtbl->SetSelectedControlItem(c, 104, 1) == E_NOTIMPL,
            "open dropdown has no selected item");

      check(c->lpVtbl->AddMenu(c, 110, L"menu") == S_OK, "add menu");
      check(c->lpVtbl->AddMenu(c, 110, L"again") == E_UNEXPECTED,
            "duplicate menu rejected");
      check(c->lpVtbl->AddMenu(c, 111, 0) == E_INVALIDARG,
            "menu needs a label");
      check(c->lpVtbl->AddControlItem(c, 110, 1, L"one") == S_OK &&
                c->lpVtbl->AddControlItem(c, 110, 2, L"two") == S_OK &&
                c->lpVtbl->AddControlItem(c, 110, 3, L"three") == S_OK,
            "menu items");
      check(c->lpVtbl->AddControlItem(c, 110, 2, L"duplicate") == E_INVALIDARG,
            "duplicate menu item rejected");
      check(c->lpVtbl->AddControlItem(c, 110, 4, 0) == E_INVALIDARG,
            "menu item needs a label");
      state = 0;
      check(c->lpVtbl->GetControlItemState(c, 110, 2, &state) == S_OK &&
                state == CDCS_ENABLEDVISIBLE,
            "menu item starts enabled and visible");
      check(c->lpVtbl->SetControlItemState(c, 110, 2, CDCS_ENABLEDVISIBLE) == S_OK,
            "menu item state settable");
      check(c->lpVtbl->GetControlItemState(c, 110, 2, 0) == E_INVALIDARG &&
                c->lpVtbl->GetControlItemState(c, 110, 9, &state) == E_INVALIDARG &&
                c->lpVtbl->SetControlItemState(c, 110, 9, CDCS_ENABLEDVISIBLE) == E_INVALIDARG,
            "missing menu item or state output rejected");
      check(c->lpVtbl->SetControlItemText(c, 110, 2, L"second") == S_OK,
            "menu item text settable");
      check(c->lpVtbl->SetControlItemText(c, 100, 7, L"combo") == E_NOTIMPL,
            "combo keeps the text it was added with");
      check(c->lpVtbl->SetControlItemText(c, 110, 2, 0) == E_INVALIDARG,
            "menu item text cannot be null");
      DWORD menu_selection = 99;
      check(c->lpVtbl->GetSelectedControlItem(c, 110, &menu_selection) == E_NOTIMPL,
            "menu has no selected item");
      check(c->lpVtbl->SetSelectedControlItem(c, 110, 2) == E_NOTIMPL,
            "menu selection is not settable");
      check(c->lpVtbl->RemoveControlItem(c, 110, 1) == S_OK,
            "menu drops one item");
      check(c->lpVtbl->RemoveControlItem(c, 110, 1) == E_INVALIDARG,
            "a dropped menu item is gone");
      check(c->lpVtbl->GetControlItemState(c, 110, 1, &state) == E_INVALIDARG,
            "dropped menu item has no state");
      check(c->lpVtbl->RemoveAllControlItems(c, 110) == E_NOTIMPL,
            "windows has no remove-all control items call");

      check(c->lpVtbl->RemoveControlItem(c, 100, 7) == S_OK,
            "remove selected combo item");
      check(c->lpVtbl->GetSelectedControlItem(c, 100, &selected) == E_FAIL,
            "removed selected combo item clears selection");
      check(c->lpVtbl->AddControlItem(c, 100, 7, L"seven") == S_OK &&
                c->lpVtbl->SetSelectedControlItem(c, 100, 7) == S_OK &&
                c->lpVtbl->GetSelectedControlItem(c, 100, &selected) == S_OK && selected == 7,
            "combo selection works after re-adding its item");

      check(c->lpVtbl->AddRadioButtonList(c, 150) == S_OK &&
                c->lpVtbl->AddControlItem(c, 150, 1, L"one") == S_OK &&
                c->lpVtbl->AddControlItem(c, 150, 2, L"two") == S_OK,
            "radio list with items");
      check(c->lpVtbl->SetSelectedControlItem(c, 150, 2) == S_OK,
            "select active radio item");
      check(c->lpVtbl->RemoveControlItem(c, 150, 2) == S_OK,
            "remove active radio item");
      DWORD radio = 0;
      check(c->lpVtbl->GetSelectedControlItem(c, 150, &radio) == E_FAIL,
            "removed active radio item clears selection");
      check(c->lpVtbl->AddControlItem(c, 150, 3, L"three") == S_OK &&
                c->lpVtbl->SetSelectedControlItem(c, 150, 3) == S_OK &&
                c->lpVtbl->GetSelectedControlItem(c, 150, &radio) == S_OK && radio == 3,
            "radio selection moves to a surviving item");

      check(c->lpVtbl->AddEditBox(c, 120, L"text") == S_OK, "add edit box");
      check(c->lpVtbl->AddEditBox(c, 121, 0) == E_INVALIDARG,
            "edit box needs initial text");
      WCHAR *edit = 0;
      check(c->lpVtbl->GetEditBoxText(c, 120, &edit) == S_OK && edit && !lstrcmpW(edit, L"text"),
            "edit box text read");
      if (edit)
        CoTaskMemFree(edit);
      edit = 0;
      check(c->lpVtbl->SetEditBoxText(c, 120, L"changed") == S_OK &&
                c->lpVtbl->GetEditBoxText(c, 120, &edit) == S_OK && edit && !lstrcmpW(edit, L"changed"),
            "edit box text changed");
      if (edit)
        CoTaskMemFree(edit);
      check(c->lpVtbl->GetEditBoxText(c, 120, 0) == E_INVALIDARG &&
                c->lpVtbl->SetEditBoxText(c, 120, 0) == E_INVALIDARG,
            "null edit box text or output rejected");
      check(c->lpVtbl->GetEditBoxText(c, 100, &edit) == E_NOTIMPL &&
                c->lpVtbl->SetEditBoxText(c, 100, L"x") == E_NOTIMPL,
            "edit calls on another control are not implemented");

      check(c->lpVtbl->AddCheckButton(c, 130, L"check", TRUE) == S_OK, "add check button");
      check(c->lpVtbl->AddCheckButton(c, 131, 0, FALSE) == E_INVALIDARG,
            "check button needs a label");
      BOOL checked = FALSE;
      check(c->lpVtbl->GetCheckButtonState(c, 130, &checked) == S_OK && checked,
            "check button starts checked");
      check(c->lpVtbl->SetCheckButtonState(c, 130, FALSE) == S_OK &&
                c->lpVtbl->GetCheckButtonState(c, 130, &checked) == S_OK && !checked,
            "check button state changes");
      check(c->lpVtbl->GetCheckButtonState(c, 130, 0) == E_INVALIDARG,
            "check button needs an output");
      check(c->lpVtbl->SetCheckButtonState(c, 100, FALSE) == E_NOTIMPL &&
                c->lpVtbl->GetCheckButtonState(c, 100, &checked) == E_NOTIMPL,
            "check calls on another control are not implemented");

      check(c->lpVtbl->AddText(c, 160, L"text") == S_OK &&
                c->lpVtbl->AddText(c, 161, 0) == E_INVALIDARG,
            "text control and null text");
      check(c->lpVtbl->AddSeparator(c, 162) == S_OK, "separator");
      check(c->lpVtbl->StartVisualGroup(c, 170, L"group") == S_OK,
            "open group");
      check(c->lpVtbl->StartVisualGroup(c, 171, L"nested") == E_UNEXPECTED,
            "nested group still rejected");
      check(c->lpVtbl->EndVisualGroup(c) == S_OK &&
                c->lpVtbl->EndVisualGroup(c) == E_UNEXPECTED,
            "group end and absent group end");
      check(c->lpVtbl->StartVisualGroup(c, 172, 0) == E_INVALIDARG,
            "group needs a label");

      check(c->lpVtbl->MakeProminent(c, 110) == S_OK, "make menu prominent");
      check(c->lpVtbl->MakeProminent(c, 162) == E_UNEXPECTED,
            "only one control may be prominent");
      check(c->lpVtbl->MakeProminent(c, 999) == E_INVALIDARG,
            "missing prominent control rejected");
      check(c->lpVtbl->SetControlLabel(c, 110, L"renamed") == S_OK,
            "control label changed");
      check(c->lpVtbl->SetControlLabel(c, 110, 0) == E_INVALIDARG &&
                c->lpVtbl->SetControlLabel(c, 999, L"missing") == E_INVALIDARG,
            "null label and missing control rejected");
      check(c->lpVtbl->GetControlState(c, 999, &state) == E_INVALIDARG &&
                c->lpVtbl->SetControlState(c, 999, CDCS_ENABLEDVISIBLE) == E_INVALIDARG &&
                c->lpVtbl->GetControlState(c, 110, 0) == E_INVALIDARG,
            "ordinary control state errors");
      check(c->lpVtbl->GetSelectedControlItem(c, 110, 0) == E_INVALIDARG,
            "selected item needs an output");
      check(c->lpVtbl->GetControlItemState(c, 999, 1, &state) == E_INVALIDARG &&
                c->lpVtbl->AddControlItem(c, 999, 1, L"item") == E_INVALIDARG,
            "missing item holder rejected");
      c->lpVtbl->Release(c);
    }
    check(d->lpVtbl->GetFileName(d, 0) == E_INVALIDARG,
          "null filename output rejected");
    HRESULT cancel = (HRESULT)0x800704c7;
    check(d->lpVtbl->Close(d, E_ACCESSDENIED) == S_OK,
          "close request before Show");
    check(d->lpVtbl->Close(d, cancel) == S_OK,
          "a later close request replaces the pending result");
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
