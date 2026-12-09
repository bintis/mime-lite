#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>

#ifndef NTM_PS_OPENTYPE
#define NTM_PS_OPENTYPE 0x00020000u
#endif
#ifndef NTM_TT_OPENTYPE
#define NTM_TT_OPENTYPE 0x00040000u
#endif
#ifndef NTM_DSIG
#define NTM_DSIG 0x00200000u
#endif
#ifndef FR_PRIVATE
#define FR_PRIVATE 0x10u
#endif

static unsigned failures;

static void check(BOOL ok, const char *label)
{
    DWORD n = 0, written;
    while (label[n])
        n++;
    WriteFile(GetStdHandle((DWORD)-11), ok ? "PASS " : "FAIL ", 5, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), label, n, &written, 0);
    WriteFile(GetStdHandle((DWORD)-11), "\r\n", 2, &written, 0);
    failures += !ok;
}

typedef struct ENUM_STATE {
    BOOL found_ttf;
    BOOL ttf_ok;
    BOOL found_cff;
    BOOL cff_ok;
    WCHAR cff_face[LF_FACESIZE];
} ENUM_STATE;

static int CALLBACK enum_fonts_proc(const LOGFONTW *lf, const TEXTMETRICW *tm_raw, DWORD font_type, LPARAM lparam)
{
    ENUM_STATE *st = (ENUM_STATE *)lparam;
    const NEWTEXTMETRICEXW *ntm = (const NEWTEXTMETRICEXW *)tm_raw;
    if (font_type & TRUETYPE_FONTTYPE) {
        if (!st->found_ttf && lf->lfFaceName[0] != L'@') {
            st->found_ttf = TRUE;
            BOOL pitch_ok = (ntm->ntmTm.tmPitchAndFamily & TMPF_TRUETYPE) != 0 &&
                            (ntm->ntmTm.tmPitchAndFamily & TMPF_DEVICE) == 0;
            BOOL flags_ok = (ntm->ntmTm.ntmFlags & NTM_PS_OPENTYPE) == 0;
            st->ttf_ok = pitch_ok && flags_ok;
        }
    } else if (font_type & DEVICE_FONTTYPE) {
        if (!st->found_cff && lf->lfFaceName[0] != L'@' && (ntm->ntmTm.ntmFlags & NTM_PS_OPENTYPE)) {
            st->found_cff = TRUE;
            lstrcpynW(st->cff_face, lf->lfFaceName, LF_FACESIZE);
            BOOL pitch_ok = (ntm->ntmTm.tmPitchAndFamily & TMPF_DEVICE) != 0 &&
                            (ntm->ntmTm.tmPitchAndFamily & TMPF_TRUETYPE) == 0 &&
                            (ntm->ntmTm.tmPitchAndFamily & TMPF_VECTOR) != 0;
            st->cff_ok = pitch_ok;
        }
    }
    return 1;
}

static PCWSTR parse_arg_after(PCWSTR prefix)
{
    PCWSTR p = GetCommandLineW();
    while (*p && *p != L' ' && *p != L'\t') {
        if (*p++ == L'"')
            while (*p && *p++ != L'"')
                ;
    }
    while (*p) {
        while (*p == L' ' || *p == L'\t')
            p++;
        if (!*p)
            break;
        PCWSTR tok = p;
        while (*p && *p != L' ' && *p != L'\t')
            p++;
        int plen = lstrlenW(prefix);
        BOOL match = TRUE;
        for (int i = 0; i < plen; i++) {
            if (tok[i] != prefix[i]) {
                match = FALSE;
                break;
            }
        }
        if (match && tok[plen] == L'=')
            return tok + plen + 1;
    }
    return 0;
}

static void extract_token(PCWSTR src, WCHAR *dst, int cap)
{
    int i = 0;
    while (src[i] && src[i] != L' ' && src[i] != L'\t' && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static void write_bmp_32(PCWSTR path, int width, int height, const DWORD *bgra)
{
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
    if (f == INVALID_HANDLE_VALUE)
        return;
    DWORD img_bytes = (DWORD)(width * height * 4);
    BYTE hdr[54];
    for (unsigned i = 0; i < sizeof(hdr); i++)
        hdr[i] = 0;
    hdr[0] = 'B';
    hdr[1] = 'M';
    DWORD file_size = 54 + img_bytes;
    hdr[2] = (BYTE)(file_size & 0xFF);
    hdr[3] = (BYTE)((file_size >> 8) & 0xFF);
    hdr[4] = (BYTE)((file_size >> 16) & 0xFF);
    hdr[5] = (BYTE)((file_size >> 24) & 0xFF);
    hdr[10] = 54;
    hdr[14] = 40;
    hdr[18] = (BYTE)(width & 0xFF);
    hdr[19] = (BYTE)((width >> 8) & 0xFF);
    int neg_h = -height;
    hdr[22] = (BYTE)(neg_h & 0xFF);
    hdr[23] = (BYTE)((neg_h >> 8) & 0xFF);
    hdr[24] = (BYTE)((neg_h >> 16) & 0xFF);
    hdr[25] = (BYTE)((neg_h >> 24) & 0xFF);
    hdr[26] = 1;
    hdr[28] = 32;
    DWORD written = 0;
    WriteFile(f, hdr, sizeof(hdr), &written, 0);
    WriteFile(f, bgra, img_bytes, &written, 0);
    CloseHandle(f);
}

static WCHAR extra_font[MAX_PATH];
static WCHAR dump_path[MAX_PATH];
static ENUM_STATE g_st;

void mainCRTStartup(void)
{
    PCWSTR farg = parse_arg_after(L"--font");
    if (farg)
        extract_token(farg, extra_font, MAX_PATH);
    PCWSTR darg = parse_arg_after(L"--dump");
    if (darg)
        extract_token(darg, dump_path, MAX_PATH);

    BOOL loaded_extra = FALSE;
    if (extra_font[0]) {
        int added = AddFontResourceExW(extra_font, FR_PRIVATE, 0);
        check(added > 0, "AddFontResourceExW loads CFF OpenType fixture");
        loaded_extra = added > 0;
    }

    HDC dc = CreateCompatibleDC(0);
    check(dc != 0, "create memory DC for font enumeration and glyph readback");
    if (!dc)
        ExitProcess(1);

    LOGFONTW query;
    for (unsigned i = 0; i < sizeof(query); i++)
        ((BYTE *)&query)[i] = 0;
    query.lfCharSet = DEFAULT_CHARSET;
    EnumFontFamiliesExW(dc, &query, enum_fonts_proc, (LPARAM)&g_st, 0);

    /* Fallback: if no CFF font is already installed in C:\Windows\Fonts, try host gsfonts CFF via Z: drive. */
    if (!g_st.found_cff && !loaded_extra) {
        static const WCHAR host_cff[] = L"Z:\\usr\\share\\fonts\\gsfonts\\C059-Roman.otf";
        if (AddFontResourceExW(host_cff, FR_PRIVATE, 0) > 0) {
            lstrcpyW(extra_font, host_cff);
            loaded_extra = TRUE;
            EnumFontFamiliesExW(dc, &query, enum_fonts_proc, (LPARAM)&g_st, 0);
        }
    }

    check(g_st.found_ttf && g_st.ttf_ok, "TrueType font enumerates with TRUETYPE_FONTTYPE and TMPF_TRUETYPE");
    check(g_st.found_cff && g_st.cff_ok,
          "CFF OpenType font enumerates with DEVICE_FONTTYPE, TMPF_DEVICE, and NTM_PS_OPENTYPE");

    if (g_st.found_cff) {
        BITMAPINFO bmi;
        for (unsigned i = 0; i < sizeof(bmi); i++)
            ((BYTE *)&bmi)[i] = 0;
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = 256;
        bmi.bmiHeader.biHeight = -64; /* top-down */
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        DWORD *bits = 0;
        HBITMAP dib = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, (void **)&bits, 0, 0);
        check(dib != 0 && bits != 0, "create 256x64 DIBSection for CFF glyph pixel readback");
        if (dib && bits) {
            HGDIOBJ old_bmp = SelectObject(dc, dib);
            for (int i = 0; i < 256 * 64; i++)
                bits[i] = 0x00FFFFFF; /* white background */

            LOGFONTW lf;
            for (unsigned i = 0; i < sizeof(lf); i++)
                ((BYTE *)&lf)[i] = 0;
            lf.lfHeight = -32;
            lf.lfWeight = FW_NORMAL;
            lf.lfCharSet = DEFAULT_CHARSET;
            lstrcpynW(lf.lfFaceName, g_st.cff_face, LF_FACESIZE);
            HFONT hf = CreateFontIndirectW(&lf);
            check(hf != 0, "create CFF GDI font handle");
            if (hf) {
                HGDIOBJ old_font = SelectObject(dc, hf);
                TEXTMETRICW tm;
                for (unsigned i = 0; i < sizeof(tm); i++)
                    ((BYTE *)&tm)[i] = 0;
                BOOL got_tm = GetTextMetricsW(dc, &tm);
                check(got_tm && tm.tmHeight > 0 && tm.tmAscent > 0 &&
                          (tm.tmPitchAndFamily & TMPF_DEVICE) != 0 &&
                          (tm.tmPitchAndFamily & TMPF_TRUETYPE) == 0,
                      "GetTextMetricsW classifies CFF font as TMPF_DEVICE with valid metrics");

                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, 0x00000000);
                BOOL drew = TextOutW(dc, 8, 12, L"ABC 123", 7);
                check(drew, "TextOutW renders CFF glyphs into DIBSection");

                unsigned ink_pixels = 0;
                int min_x = 256, max_x = -1, min_y = 64, max_y = -1;
                for (int y = 0; y < 64; y++) {
                    for (int x = 0; x < 256; x++) {
                        DWORD c = bits[y * 256 + x] & 0x00FFFFFF;
                        if (c != 0x00FFFFFF) {
                            ink_pixels++;
                            if (x < min_x) min_x = x;
                            if (x > max_x) max_x = x;
                            if (y < min_y) min_y = y;
                            if (y > max_y) max_y = y;
                        }
                    }
                }
                check(ink_pixels >= 100 && max_x > min_x + 40 && max_y > min_y + 10,
                      "CFF glyph pixel readback produces expected non-empty bounding box");

                if (dump_path[0])
                    write_bmp_32(dump_path, 256, 64, bits);

                SelectObject(dc, old_font);
                DeleteObject(hf);
            }
            SelectObject(dc, old_bmp);
            DeleteObject(dib);
        }
    }

    DeleteDC(dc);
    if (loaded_extra && extra_font[0])
        RemoveFontResourceExW(extra_font, FR_PRIVATE, 0);

    check(!failures, "BATCH12 CFF FONT CONTRACT REGRESSION PASS");
    ExitProcess(failures ? 1 : 0);
}
