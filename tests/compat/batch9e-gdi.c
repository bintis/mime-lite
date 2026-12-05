#include <mime/ntuser.h>
#include <mime/win32/commctrl.h>
#include <mime/win32/gdiplus.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>
DECLSPEC_IMPORT BOOL WINAPI MaskBlt(HDC,int,int,int,int,HDC,int,int,HBITMAP,int,int,DWORD);
static unsigned failures;
static unsigned brushes;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM a, LPARAM b) {
  if (m == WM_CTLCOLORSTATIC) {
    brushes++;
    SetTextColor((HDC)a, RGB(20, 30, 40));
    return (LRESULT)GetStockObject(WHITE_BRUSH);
  }
  return DefWindowProcW(w, m, a, b);
}

static void menu_item_width(HWND window, HDC dc) {
  const int bitmap_width = 13;
  HBITMAP bitmap = CreateCompatibleBitmap(dc, bitmap_width, 8);
  HMENU menu = CreateMenu();
  MENUITEMINFOW item = {.cbSize = sizeof(item),
                        .fMask = MIIM_ID | MIIM_STRING,
                        .wID = 100,
                        .dwTypeData = L"&Menu"};
  BOOL inserted = bitmap && menu && InsertMenuItemW(menu, 0, TRUE, &item);
  item.fMask |= MIIM_BITMAP;
  item.wID++;
  item.hbmpItem = bitmap;
  inserted = inserted && InsertMenuItemW(menu, 1, TRUE, &item) && SetMenu(window, menu);
  RECT text, mixed;
  check(inserted && GetMenuItemRect(window, menu, 0, &text) && GetMenuItemRect(window, menu, 1, &mixed) &&
            mixed.right - mixed.left == text.right - text.left + bitmap_width + 4,
        "menu bar preserves shared padding plus required four-pixel bitmap/text gap");
  if (inserted)
    SetMenu(window, nullptr);
  if (menu)
    DestroyMenu(menu);
  if (bitmap)
    DeleteObject(bitmap);
}

void mainCRTStartup(void) {
  WNDCLASSW cls = {.lpfnWndProc = proc,
                   .hInstance = GetModuleHandleW(0),
                   .lpszClassName = L"Batch9Gdi"};
  RegisterClassW(&cls);
  HWND w = CreateWindowExW(0, cls.lpszClassName, L"Batch9",
                           WS_OVERLAPPEDWINDOW | WS_HSCROLL, 20, 20, 400, 300,
                           0, 0, cls.hInstance, 0);
  check(w != 0, "window creation");
  SetLastError(0);
  check(!PrintWindow((HWND)(ULONG_PTR)0x1234, 0, 0) &&
            GetLastError() == ERROR_INVALID_WINDOW_HANDLE,
        "PrintWindow invalid HWND");
  SetLastError(0);
  check(!PrintWindow(w, 0, 4) && GetLastError() == ERROR_INVALID_PARAMETER,
        "PrintWindow invalid flags");
  check(PrintWindow(w, 0, 0), "PrintWindow empty DC");
  SetScrollRange(w, SB_HORZ, 0, 100, FALSE);
  SetScrollPos(w, SB_HORZ, 5, FALSE);
  check(SetScrollPos(w, SB_HORZ, 20, FALSE) == 5 &&
            GetScrollPos(w, SB_HORZ) == 20,
        "window scrollbar previous position");
  HWND scroll = CreateWindowExW(0, L"SCROLLBAR", 0, WS_CHILD, 0, 0, 100, 20, w,
                                0, cls.hInstance, 0);
  SetScrollRange(scroll, SB_CTL, 0, 100, FALSE);
  SetScrollPos(scroll, SB_CTL, 5, FALSE);
  check(SetScrollPos(scroll, SB_CTL, 20, FALSE) == 5 &&
            GetScrollPos(scroll, SB_CTL) == 20,
        "control scrollbar previous position");
  check(GetKeyboardType(0) == 4 && GetKeyboardType(1) == 0 &&
            GetKeyboardType(2) == 12 && !GetKeyboardType(-1) &&
            !GetKeyboardType(99),
        "keyboard type boundaries");
  HDC dc = CreateCompatibleDC(0);
  BITMAPINFO bi = {
      .bmiHeader = {sizeof(BITMAPINFOHEADER), 8, -8, 1, 32, BI_RGB}};
  void *bits = 0;
  HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, 0, 0),
          old = SelectObject(dc, bm);
  PatBlt(dc, 0, 0, 8, 8, WHITENESS);
  COLORREF before = GetPixel(dc, 1, 1);
  check(!MaskBlt(dc, 0, 0, 8, 8, dc, 0, 0, bm, 0, 0, 0xaacc0020) &&
            GetPixel(dc, 1, 1) == before,
        "color mask refused without pixel side effect");
  RASTERIZER_STATUS rs = {0};
  check(GetRasterizerCaps(&rs, sizeof(rs)) && (rs.wFlags & TT_AVAILABLE),
        "rasterizer capability");
  check(!PolyTextOutW(dc, 0, 1) && PolyTextOutW(dc, 0, 0),
        "PolyTextOut invalid and zero count");
  check(EmfPlusRecordTypeSetInterpolationMode == 0x4021 &&
            EmfPlusRecordTypeSetPageTransform == 0x4030,
        "EMF+ independent record numbers");
  SelectObject(dc, old);
  DeleteObject(bm);
  DeleteDC(dc);
  INITCOMMONCONTROLSEX cc = {sizeof(cc), ICC_LINK_CLASS};
  InitCommonControlsEx(&cc);
  HWND link = CreateWindowExW(0, L"SysLink", L"prefix<a>two words</a>suffix",
                              WS_CHILD | WS_VISIBLE, 0, 0, 300, 50, w, 0,
                              cls.hInstance, 0);
  ShowWindow(w, SW_SHOW);
  UpdateWindow(w);
  HDC menu_dc = GetDC(w);
  menu_item_width(w, menu_dc);
  ReleaseDC(w, menu_dc);
  if (link) {
    RedrawWindow(link, 0, 0, RDW_INVALIDATE | RDW_UPDATENOW);
    check(brushes > 0, "SysLink requests parent color brush");
  } else
    check(FALSE, "SysLink creation");
  DestroyWindow(w);
  check(!failures, "BATCH9E GDI REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
