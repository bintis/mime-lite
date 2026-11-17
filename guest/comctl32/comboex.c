/* ComboBoxEx32 wraps a real combo box, retaining extended item data and drawing
 * the image list, indentation and text for both the selection and drop-down. */
#include "comctl32_private.h"

typedef struct EXITEM {
    PWSTR Text;
    int Image, SelectedImage, Overlay, Indent;
    LPARAM Param;
} EXITEM;

typedef struct COMBOEX {
    HWND Hwnd, Combo;
    CC_NOTIFY Notify;
    HIMAGELIST Images;
    DWORD Extended;
    BOOL Changed, Replacing;
} COMBOEX;

static EXITEM *item_at(COMBOEX *c, INT_PTR index)
{
    LRESULT p = SendMessageW(c->Combo, CB_GETITEMDATA, index, 0);
    return p == CB_ERR ? nullptr : (EXITEM *)p;
}

static void item_free(EXITEM *i)
{
    if (!i) return;
    if (!CcIsCallback(i->Text)) CcFree(i->Text);
    CcFree(i);
}

static void item_notify(COMBOEX *c, UINT code, INT_PTR index, EXITEM *i)
{
    NMCOMBOBOXEXW n = {};
    n.ceItem = (COMBOBOXEXITEMW){.mask = CBEIF_TEXT | CBEIF_IMAGE | CBEIF_SELECTEDIMAGE | CBEIF_OVERLAY |
                                       CBEIF_INDENT | CBEIF_LPARAM,
                               .iItem = index, .pszText = i->Text, .iImage = i->Image,
                               .iSelectedImage = i->SelectedImage, .iOverlay = i->Overlay,
                               .iIndent = i->Indent, .lParam = i->Param};
    char *ansi = nullptr;
    if (!c->Notify.Unicode && i->Text && !CcIsCallback(i->Text)) {
        int size = WideCharToMultiByte(CP_ACP, 0, i->Text, -1, nullptr, 0, nullptr, nullptr);
        ansi = CcAlloc(size);
        if (ansi) WideCharToMultiByte(CP_ACP, 0, i->Text, -1, ansi, size, nullptr, nullptr);
        n.ceItem.pszText = (PWSTR)ansi;
    }
    CcNotify(&c->Notify, code, &n.hdr);
    CcFree(ansi);
}

static void display(COMBOEX *c, INT_PTR index, EXITEM *i, COMBOBOXEXITEMW *out, WCHAR text[512])
{
    *out = (COMBOBOXEXITEMW){.mask = 0, .iItem = index, .pszText = i->Text,
                           .iImage = i->Image, .iSelectedImage = i->SelectedImage,
                           .iOverlay = i->Overlay, .iIndent = i->Indent, .lParam = i->Param};
    if (CcIsCallback(i->Text)) out->mask |= CBEIF_TEXT;
    if (i->Image == I_IMAGECALLBACK) out->mask |= CBEIF_IMAGE;
    if (i->SelectedImage == I_IMAGECALLBACK) out->mask |= CBEIF_SELECTEDIMAGE;
    if (i->Overlay == I_IMAGECALLBACK) out->mask |= CBEIF_OVERLAY;
    if (i->Indent == I_IMAGECALLBACK) out->mask |= CBEIF_INDENT;
    if (!out->mask) return;
    NMCOMBOBOXEXW n = {.ceItem = *out};
    char ansi[512] = {};
    text[0] = 0;
    if (out->mask & CBEIF_TEXT) {
        n.ceItem.pszText = c->Notify.Unicode ? text : (PWSTR)ansi;
        n.ceItem.cchTextMax = 512;
    }
    BOOL unicode = c->Notify.Unicode;
    CcNotify(&c->Notify, unicode ? CBEN_GETDISPINFOW : CBEN_GETDISPINFOA, &n.hdr);
    if (out->mask & CBEIF_TEXT) {
        if (unicode) CcCopyText(text, 512, n.ceItem.pszText);
        else MultiByteToWideChar(CP_ACP, 0, (PCSTR)n.ceItem.pszText, -1, text, 512);
        text[511] = 0;
        out->pszText = text;
    }
    if (out->mask & CBEIF_IMAGE) out->iImage = n.ceItem.iImage;
    if (out->mask & CBEIF_SELECTEDIMAGE) out->iSelectedImage = n.ceItem.iSelectedImage;
    if (out->mask & CBEIF_OVERLAY) out->iOverlay = n.ceItem.iOverlay;
    if (out->mask & CBEIF_INDENT) out->iIndent = n.ceItem.iIndent;
}

static BOOL update_item(EXITEM *i, const COMBOBOXEXITEMW *in, BOOL ansi)
{
    if ((in->mask & CBEIF_TEXT) && !(ansi ? CcSetTextA(&i->Text, (PCSTR)in->pszText)
                                                       : CcSetText(&i->Text, in->pszText))) return FALSE;
    if (in->mask & CBEIF_IMAGE) i->Image = in->iImage;
    if (in->mask & CBEIF_SELECTEDIMAGE) i->SelectedImage = in->iSelectedImage;
    if (in->mask & CBEIF_OVERLAY) i->Overlay = in->iOverlay;
    if (in->mask & CBEIF_INDENT) i->Indent = in->iIndent;
    if (in->mask & CBEIF_LPARAM) i->Param = in->lParam;
    return TRUE;
}

static LRESULT insert_item(COMBOEX *c, const COMBOBOXEXITEMW *in, BOOL ansi)
{
    if (!in || in->iItem < -1 || in->iItem > SendMessageW(c->Combo, CB_GETCOUNT, 0, 0)) return CB_ERR;
    EXITEM *i = CcAlloc(sizeof(*i));
    if (!i) return CB_ERRSPACE;
    i->Image = i->SelectedImage = I_IMAGENONE;
    if (!update_item(i, in, ansi)) { item_free(i); return CB_ERRSPACE; }
    LRESULT index = SendMessageW(c->Combo, CB_INSERTSTRING, in->iItem, (LPARAM)(CcIsCallback(i->Text) ? L"" : i->Text));
    if (index < 0) { item_free(i); return index; }
    SendMessageW(c->Combo, CB_SETITEMDATA, index, (LPARAM)i);
    item_notify(c, CBEN_INSERTITEM, index, i);
    return index;
}

static void resize(COMBOEX *c)
{
    if (!c->Combo) return;
    RECT r; GetClientRect(c->Hwnd, &r);
    SetWindowPos(c->Combo, nullptr, 0, 0, r.right, r.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
}

static LRESULT draw_item(COMBOEX *c, DRAWITEMSTRUCT *d)
{
    if (!d) return FALSE;
    BOOL selected = !!(d->itemState & ODS_SELECTED);
    int bg = selected ? COLOR_HIGHLIGHT : COLOR_WINDOW;
    int fg = d->itemState & ODS_DISABLED ? COLOR_GRAYTEXT : selected ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT;
    FillRect(d->hDC, &d->rcItem, GetSysColorBrush(bg));
    EXITEM *i = d->itemID == (UINT)-1 ? nullptr : item_at(c, d->itemID);
    if (i) {
        WCHAR text[512]; COMBOBOXEXITEMW item;
        display(c, d->itemID, i, &item, text);
        RECT r = d->rcItem;
        r.left += CcScale(c->Hwnd, 3) + (item.iIndent > 0 ? item.iIndent * CcScale(c->Hwnd, 10) : 0);
        int width = 0, height = 0;
        BOOL edit = !!(d->itemState & ODS_COMBOBOXEDIT);
        if (c->Images && !(edit && (c->Extended & CBES_EX_NOEDITIMAGEINDENT))) {
            ImageList_GetIconSize(c->Images, &width, &height);
            int image = selected && item.iSelectedImage >= 0 ? item.iSelectedImage : item.iImage;
            if (image >= 0 && !(edit && (c->Extended & CBES_EX_NOEDITIMAGE)))
                ImageList_Draw(c->Images, image, d->hDC, r.left, r.top + (r.bottom - r.top - height) / 2,
                               ILD_TRANSPARENT | (item.iOverlay > 0 ? INDEXTOOVERLAYMASK(item.iOverlay) : 0));
            r.left += width + CcScale(c->Hwnd, 3);
        }
        SetBkMode(d->hDC, TRANSPARENT); SetTextColor(d->hDC, GetSysColor(fg));
        DrawTextW(d->hDC, item.pszText ? item.pszText : L"", -1, &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }
    if (d->itemState & ODS_FOCUS) DrawFocusRect(d->hDC, &d->rcItem);
    return TRUE;
}

LRESULT CALLBACK ComboExProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    COMBOEX *c = (COMBOEX *)GetWindowLongPtrW(hwnd, 0);
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW *cs = (void *)lp;
        c = CcAlloc(sizeof(*c)); if (!c) return FALSE;
        c->Hwnd = hwnd; SetWindowLongPtrW(hwnd, 0, (LONG_PTR)c);
        CcNotifyInit(&c->Notify, hwnd, cs->hwndParent);
        return TRUE;
    }
    if (!c) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_CREATE: {
        CREATESTRUCTW *cs = (void *)lp;
        DWORD style = (cs->style & (0xffff | WS_DISABLED | WS_VSCROLL)) & ~(CBS_SORT | CBS_OWNERDRAWVARIABLE);
        style |= WS_CHILD | WS_VISIBLE | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS;
        c->Combo = CreateWindowExW(0, L"ComboBox", L"", style, 0, 0, cs->cx, cs->cy, hwnd, (HMENU)1001,
                                   Comctl32Instance, nullptr);
        return c->Combo ? 0 : -1;
    }
    case WM_NCDESTROY:
        /* The child has already sent WM_DELETEITEM for its items. */
        SetWindowLongPtrW(hwnd, 0, 0); CcFree(c);
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_SIZE: resize(c); return 0;
    case WM_SETFOCUS: if (c->Combo) SetFocus(c->Combo); return 0;
    case WM_ENABLE: if (c->Combo) EnableWindow(c->Combo, !!wp); return 0;
    case WM_SETFONT: case WM_GETFONT: case WM_GETTEXT: case WM_GETTEXTLENGTH: case WM_SETTEXT:
    case WM_GETDLGCODE: case WM_KEYDOWN: case WM_CHAR: case WM_SYSKEYDOWN:
        return c->Combo ? SendMessageW(c->Combo, msg, wp, lp) : 0;
    case WM_MEASUREITEM: {
        MEASUREITEMSTRUCT *m = (void *)lp;
        int h = CcScale(hwnd, 18), iw = 0, ih = 0;
        if (c->Images) ImageList_GetIconSize(c->Images, &iw, &ih);
        if (m) m->itemHeight = ih + 2 > h ? ih + 2 : h;
        return TRUE;
    }
    case WM_DRAWITEM: return draw_item(c, (DRAWITEMSTRUCT *)lp);
    case WM_DELETEITEM: {
        DELETEITEMSTRUCT *d = (void *)lp;
        if (d && d->itemData && !c->Replacing) {
            EXITEM *i = (void *)d->itemData;
            item_notify(c, CBEN_DELETEITEM, d->itemID, i); item_free(i);
        }
        return TRUE;
    }
    case WM_COMMAND:
        if ((HWND)lp == c->Combo) {
            if (HIWORD(wp) == CBN_EDITCHANGE) c->Changed = TRUE;
            if (HIWORD(wp) == CBN_DROPDOWN) CcNotifyHdr(&c->Notify, CBEN_BEGINEDIT);
            return SendMessageW(GetParent(hwnd), WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(hwnd), HIWORD(wp)), (LPARAM)hwnd);
        }
        break;
    case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: case WM_CTLCOLORSTATIC:
        return SendMessageW(GetParent(hwnd), msg, wp, lp);
    case WM_NOTIFYFORMAT: return CcNotifyFormat(&c->Notify, (HWND)wp, lp);
    case CCM_SETUNICODEFORMAT: { BOOL old = c->Notify.Unicode; c->Notify.Unicode = !!wp; return old; }
    case CCM_GETUNICODEFORMAT: return c->Notify.Unicode;
    case CCM_SETWINDOWTHEME: return SetWindowTheme(hwnd, nullptr, (PCWSTR)lp);
    case CBEM_GETCOMBOCONTROL: return (LRESULT)c->Combo;
    case CBEM_GETEDITCONTROL: {
        COMBOBOXINFO info = {sizeof(info)};
        return GetComboBoxInfo(c->Combo, &info) && info.hwndItem != c->Combo ? (LRESULT)info.hwndItem : 0;
    }
    case CBEM_HASEDITCHANGED: return c->Changed;
    case CBEM_GETIMAGELIST: return (LRESULT)c->Images;
    case CBEM_SETIMAGELIST: {
        HIMAGELIST old = c->Images; c->Images = (HIMAGELIST)lp;
        int w = 0, h = 0;
        if (c->Images) ImageList_GetIconSize(c->Images, &w, &h);
        if (h < CcScale(hwnd, 16)) h = CcScale(hwnd, 16);
        SendMessageW(c->Combo, CB_SETITEMHEIGHT, 0, h + 2);
        SendMessageW(c->Combo, CB_SETITEMHEIGHT, (WPARAM)-1, h + 2);
        InvalidateRect(c->Combo, nullptr, TRUE); return (LRESULT)old;
    }
    case CBEM_GETEXTENDEDSTYLE: return c->Extended;
    case CBEM_SETEXSTYLE: case CBEM_SETEXTENDEDSTYLE: {
        DWORD old = c->Extended, mask = msg == CBEM_SETEXSTYLE || !wp ? 0xffffffffu : (DWORD)wp;
        c->Extended = (old & ~mask) | ((DWORD)lp & mask);
        InvalidateRect(c->Combo, nullptr, TRUE); return old;
    }
    case CBEM_INSERTITEMA: case CBEM_INSERTITEMW:
        return insert_item(c, (void *)lp, msg == CBEM_INSERTITEMA);
    case CBEM_GETITEMA: case CBEM_GETITEMW: {
        COMBOBOXEXITEMW *out = (void *)lp;
        if (!out) return FALSE;
        EXITEM *i = item_at(c, out->iItem); if (!i) return FALSE;
        WCHAR text[512]; COMBOBOXEXITEMW item; display(c, out->iItem, i, &item, text);
        if (out->mask & CBEIF_TEXT) {
            if (msg == CBEM_GETITEMA) CcCopyTextA((PSTR)out->pszText, out->cchTextMax, item.pszText);
            else CcCopyText(out->pszText, out->cchTextMax, item.pszText);
        }
        if (out->mask & CBEIF_IMAGE) out->iImage = item.iImage;
        if (out->mask & CBEIF_SELECTEDIMAGE) out->iSelectedImage = item.iSelectedImage;
        if (out->mask & CBEIF_OVERLAY) out->iOverlay = item.iOverlay;
        if (out->mask & CBEIF_INDENT) out->iIndent = item.iIndent;
        if (out->mask & CBEIF_LPARAM) out->lParam = item.lParam;
        return TRUE;
    }
    case CBEM_SETITEMA: case CBEM_SETITEMW: {
        COMBOBOXEXITEMW *in = (void *)lp;
        if (!in) return FALSE;
        EXITEM *i = item_at(c, in->iItem); if (!i) return FALSE;
        if (!update_item(i, in, msg == CBEM_SETITEMA)) return FALSE;
        if (in->mask & CBEIF_TEXT) {
            LRESULT selected = SendMessageW(c->Combo, CB_GETCURSEL, 0, 0);
            c->Replacing = TRUE;
            SendMessageW(c->Combo, CB_DELETESTRING, in->iItem, 0);
            LRESULT index = SendMessageW(c->Combo, CB_INSERTSTRING, in->iItem, (LPARAM)(CcIsCallback(i->Text) ? L"" : i->Text));
            c->Replacing = FALSE;
            if (index < 0) { item_free(i); return FALSE; }
            SendMessageW(c->Combo, CB_SETITEMDATA, index, (LPARAM)i);
            SendMessageW(c->Combo, CB_SETCURSEL, selected, 0);
        }
        InvalidateRect(c->Combo, nullptr, TRUE); return TRUE;
    }
    case CB_GETITEMDATA: { EXITEM *i = item_at(c, wp); return i ? i->Param : CB_ERR; }
    case CB_SETITEMDATA: { EXITEM *i = item_at(c, wp); if (!i) return CB_ERR; i->Param = lp; return 0; }
    case CB_ADDSTRING: case CB_INSERTSTRING: {
        COMBOBOXEXITEMW in = {.mask = CBEIF_TEXT, .iItem = msg == CB_ADDSTRING ? -1 : (INT_PTR)wp, .pszText = (PWSTR)lp};
        return insert_item(c, &in, FALSE);
    }
    }
    if (msg >= CB_GETEDITSEL && msg <= CB_GETCOMBOBOXINFO)
        return c->Combo ? SendMessageW(c->Combo, msg, wp, lp) : CB_ERR;
    return DefWindowProcW(hwnd, msg, wp, lp);
}
