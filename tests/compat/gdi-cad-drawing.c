/* Verify engineering drawing primitives on an off-screen DIB. */
#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>

enum { WIDTH = 128, HEIGHT = 96 };
static const DWORD blue = 0x000000FF;
static const DWORD black = 0x00000000;
static const DWORD red = 0x00FF0000;
static DWORD *pixels;
static unsigned failures;

static void check(BOOL ok, const char *message)
{
    DWORD length = 0, written;
    while (message[length])
        length++;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, message, length, &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

static DWORD pixel(int x, int y)
{
    return pixels[y * WIDTH + x] & 0x00FFFFFF;
}

static void clear(void)
{
    for (unsigned i = 0; i < WIDTH * HEIGHT; i++)
        pixels[i] = blue;
}

static void test_hatch(HDC dc)
{
    HBRUSH brush = CreateHatchBrush(HS_BDIAGONAL, RGB(0, 0, 0));
    LOGBRUSH info = {};
    check(brush && GetObjectW(brush, sizeof(info), &info) == sizeof(info) &&
              info.lbStyle == BS_HATCHED && info.lbHatch == HS_BDIAGONAL,
          "CreateHatchBrush retains the diagonal pattern");
    HGDIOBJ previous = SelectObject(dc, brush);
    SetBkMode(dc, TRANSPARENT);
    SetBkColor(dc, RGB(255, 0, 0));
    clear();
    SetBrushOrgEx(dc, 0, 0, nullptr);
    BOOL filled = PatBlt(dc, 0, 0, 16, 16, PATCOPY);
    unsigned lines = 0, gaps = 0;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            lines += pixel(x, y) == black;
            gaps += pixel(x, y) == blue;
        }
    check(filled && lines == 32 && gaps == 224, "transparent hatch preserves the underlying pixels");
    SetBrushOrgEx(dc, 1, 0, nullptr);
    SetBkMode(dc, OPAQUE);
    PatBlt(dc, 0, 0, 16, 16, PATCOPY);
    check(pixel(0, 0) == black && pixel(7, 0) == red, "opaque hatch follows the brush origin");
    SelectObject(dc, previous);
    DeleteObject(brush);
}

static void test_line(HDC dc, DWORD style, const DWORD *pattern, DWORD count, const char *description)
{
    LOGBRUSH ink = {BS_SOLID, RGB(0, 0, 0), 0};
    HPEN pen = ExtCreatePen(PS_COSMETIC | style, 1, &ink, count, pattern);
    HGDIOBJ previous = SelectObject(dc, pen);
    const POINT joined[] = {{4, 8}, {17, 8}, {37, 8}, {68, 8}};
    const POINT straight[] = {{4, 16}, {68, 16}};
    clear();
    SetBkMode(dc, TRANSPARENT);
    BOOL drawn = Polyline(dc, joined, 4) && Polyline(dc, straight, 2);
    unsigned ink_count = 0;
    BOOL same = TRUE;
    for (int x = 4; x < 68; x++) {
        ink_count += pixel(x, 8) == black;
        same &= pixel(x, 8) == pixel(x, 16);
    }
    check(pen && drawn && same && ink_count > 0 && ink_count < 64, description);
    if (pen) {
        SelectObject(dc, previous);
        DeleteObject(pen);
    }
}

static void test_text(HDC dc)
{
    LOGFONTW lf = {.lfHeight = -18, .lfEscapement = 900, .lfOrientation = 900, .lfFaceName = L"Arial"};
    HFONT font = CreateFontIndirectW(&lf);
    HGDIOBJ previous = SelectObject(dc, font);
    SetTextColor(dc, RGB(0, 0, 0));
    SetTextAlign(dc, TA_LEFT | TA_BASELINE);
    clear();
    BOOL drawn = ExtTextOutW(dc, 32, 84, 0, nullptr, L"12345", 5, nullptr);
    int left = WIDTH, top = HEIGHT, right = -1, bottom = -1;
    for (int y = 0; y < HEIGHT; y++)
        for (int x = 0; x < WIDTH; x++) {
            if (pixel(x, y) == blue)
                continue;
            if (x < left) left = x;
            if (x > right) right = x;
            if (y < top) top = y;
            if (y > bottom) bottom = y;
        }
    check(font && drawn && right >= left && bottom - top > 2 * (right - left),
          "90 degree escapement draws a vertical dimension label");

    clear();
    BOOL recorded = BeginPath(dc) && ExtTextOutW(dc, 32, 84, 0, nullptr, L"CAD", 3, nullptr) && EndPath(dc);
    check(recorded && GetPath(dc, nullptr, nullptr, 0) > 0, "path records TrueType contours");
    BOOL unchanged = TRUE;
    for (unsigned i = 0; i < WIDTH * HEIGHT; i++)
        unchanged &= (pixels[i] & 0x00FFFFFF) == blue;
    check(unchanged, "recording glyph contours leaves the surface untouched");
    AbortPath(dc);
    SelectObject(dc, previous);
    DeleteObject(font);

    LOGFONTW chinese = {.lfHeight = -18, .lfCharSet = GB2312_CHARSET,
                       .lfFaceName = L"\u6c49\u4eea\u957f\u4eff\u5b8b\u4f53"};
    font = CreateFontIndirectW(&chinese);
    previous = SelectObject(dc, font);
    WORD glyph = 0xFFFF;
    check(font && GetGlyphIndicesW(dc, L"\u5256", 1, &glyph, GGI_MARK_NONEXISTING_GLYPHS) == 1 && glyph != 0xFFFF,
          "missing GB2312 engineering font resolves a Chinese glyph");
    SelectObject(dc, previous);
    DeleteObject(font);
}

void mainCRTStartup(void)
{
    BITMAPINFO info = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER),
                                   .biWidth = WIDTH, .biHeight = -HEIGHT,
                                   .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB}};
    HDC dc = CreateCompatibleDC(nullptr);
    void *bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dc || !bitmap || !bits) {
        check(FALSE, "create the drawing surface");
        ExitProcess(1);
    }
    pixels = bits;
    HGDIOBJ previous = SelectObject(dc, bitmap);
    test_hatch(dc);
    test_line(dc, PS_DASHDOT, nullptr, 0, "dash-dot phase continues across polyline segments");
    test_line(dc, PS_DASHDOTDOT, nullptr, 0, "dash-dot-dot phase continues across polyline segments");
    const DWORD pattern[] = {7, 3, 2, 5};
    test_line(dc, PS_USERSTYLE, pattern, 4, "custom dash phase continues across polyline segments");
    test_text(dc);
    SelectObject(dc, previous);
    DeleteObject(bitmap);
    DeleteDC(dc);
    if (!failures)
        check(TRUE, "REGRESSION PASS");
    ExitProcess(failures != 0);
}
