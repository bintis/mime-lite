#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>
static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
static void path(WCHAR *out, const WCHAR *name) {
  GetModuleFileNameW(0, out, 1024);
  WCHAR *p = out + lstrlenW(out);
  while (p > out && p[-1] != L'\\')
    p--;
  lstrcpyW(p, name);
}
static const WCHAR *families[] = {
    L"Batch9 Variable 100", L"Batch9 Variable 250", L"Batch9 Variable 400",
    L"Batch9 Variable 650", L"Batch9 Variable 900"};
static const WCHAR *references[] = {
    L"Batch9 Reference 0", L"Batch9 Reference 1", L"Batch9 Reference 2",
    L"Batch9 Reference 3", L"Batch9 Reference 4"};
static const WCHAR *files[] = {L"variable-ref0.ttf", L"variable-ref1.ttf",
                               L"variable-ref2.ttf", L"variable-ref3.ttf",
                               L"variable-ref4.ttf"};
static const int advances[] = {560, 590, 620, 680, 740};
static BOOL draw(HDC dc, const WCHAR *name, int height, SIZE *extent) {
  HFONT font =
      CreateFontW(-height, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                  NONANTIALIASED_QUALITY, 0, name);
  if (!font)
    return FALSE;
  HGDIOBJ old = SelectObject(dc, font);
  BOOL ok = GetTextExtentPoint32W(dc, L"A", 1, extent);
  if (height == 40)
    ok = ok && TextOutW(dc, 10, 15, L"AB", 2);
  SelectObject(dc, old);
  DeleteObject(font);
  return ok;
}

static void check_italic_face(HDC dc) {
  WCHAR file[1024];
  path(file, L"variable-italic.ttf");
  BOOL added = AddFontResourceExW(file, 0x10, 0) > 0;
  check(added, "load private italic face");
  if (!added)
    return;
  const WCHAR requested[] = L"batch9 Static ITALIC";
  HFONT font = CreateFontW(-20, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           0, 0, NONANTIALIASED_QUALITY, 0, requested);
  HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
  WCHAR face[LF_FACESIZE];
  TEXTMETRICW metrics;
  check(old && GetTextFaceW(dc, RTL_NUMBER_OF(face), face) && !lstrcmpW(face, requested),
        "GetTextFace preserves the spelling of a requested full name");
  check(old && GetTextMetricsW(dc, &metrics) && metrics.tmItalic,
        "a named italic face reports italic without a synthetic italic request");
  if (old)
    SelectObject(dc, old);
  if (font)
    DeleteObject(font);
  RemoveFontResourceExW(file, 0x10, 0);
}

void mainCRTStartup(void) {
  WCHAR name[1024];
  path(name, L"variable.ttf");
  int count = AddFontResourceExW(name, 0x10, 0);
  check(count > 0, "load private variable font");
  HDC a = CreateCompatibleDC(0), b = CreateCompatibleDC(0);
  BITMAPINFO info = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER),
                                   .biWidth = 128,
                                   .biHeight = -96,
                                   .biPlanes = 1,
                                   .biBitCount = 32,
                                   .biCompression = BI_RGB}};
  BYTE *pa = 0, *pb = 0;
  HBITMAP ba = CreateDIBSection(a, &info, DIB_RGB_COLORS, (void **)&pa, 0, 0),
          bb = CreateDIBSection(b, &info, DIB_RGB_COLORS, (void **)&pb, 0, 0);
  HGDIOBJ oa = SelectObject(a, ba), ob = SelectObject(b, bb);
  SetTextColor(a, 0);
  SetTextColor(b, 0);
  SetBkColor(a, RGB(255, 255, 255));
  SetBkColor(b, RGB(255, 255, 255));
  check(a && b && ba && bb && pa && pb, "create comparison surfaces");
  if (count > 0 && pa && pb)
    for (unsigned i = 0; i < 5; i++) {
      WCHAR file[1024];
      path(file, files[i]);
      BOOL added = AddFontResourceExW(file, 0x10, 0) > 0;
      check(added, "load independent static reference");
      SIZE ea = {0}, eb = {0};
      check(draw(a, families[i], 1000, &ea) && ea.cx == advances[i],
            "named instance advance in font units");
      for (unsigned j = 0; j < 128 * 96 * 4; j++)
        pa[j] = pb[j] = 255;
      BOOL ok =
          draw(a, families[i], 40, &ea) && draw(b, references[i], 40, &eb);
      GdiFlush();
      BOOL same = ea.cx == eb.cx;
      for (unsigned j = 0; j < 128 * 96 * 4; j++)
        if (pa[j] != pb[j])
          same = FALSE;
      check(ok && same, "named instance pixels match static reference");
      if (added)
        RemoveFontResourceExW(file, 0x10, 0);
    }
  if (a)
    check_italic_face(a);
  SelectObject(a, oa);
  SelectObject(b, ob);
  DeleteObject(ba);
  DeleteObject(bb);
  DeleteDC(a);
  DeleteDC(b);
  if (count > 0)
    RemoveFontResourceExW(name, 0x10, 0);
  check(!failures, "BATCH9E FONT INSTANCE REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
