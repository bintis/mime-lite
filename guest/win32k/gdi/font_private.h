/* font registry internals shared by the font engine and the font services. */
#ifndef MIME_WIN32K_FONT_PRIVATE_H
#define MIME_WIN32K_FONT_PRIVATE_H

#include "../win32k.h"
#include "ttf/ttf.h"
#include <mime/fonts.h>

typedef struct FONT_FILE {
    WCHAR Path[MAX_PATH]; /* nt path, empty for memory fonts. */
    PUCHAR Data;
    SIZE_T Size;
    PVOID WindowRef;  /* host window ref when Data is mapped directly without pool copy. */
    BOOLEAN Mapped;   /* Data points into ROM or a host file window, never freed with ExFreePool. */
    BOOLEAN Failed;
    BOOLEAN Memory;   /* AddFontMemResourceEx data, owned by the file. */
    BOOLEAN Removed;  /* unregistered, but faces stay alive for realized instances. */
    BOOLEAN Hidden;   /* not enumerable. */
    HANDLE OwnerPid;  /* private to this process, NULL when visible to everyone. */
    ULONG FirstFace;
    ULONG FaceCount;
} FONT_FILE;

typedef struct FNT_INFO {
    USHORT Version;
    USHORT Points;
    USHORT VertRes;
    USHORT HorizRes;
    USHORT Ascent;
    USHORT InternalLeading;
    USHORT ExternalLeading;
    USHORT Weight;
    USHORT PixWidth; /* 0 for a font of variable pitch. */
    USHORT PixHeight;
    USHORT AvgWidth;
    USHORT MaxWidth;
    UCHAR Italic;
    UCHAR Underline;
    UCHAR StrikeOut;
    UCHAR CharSet;
    UCHAR PitchAndFamily;
    UCHAR FirstChar;
    UCHAR LastChar;
    UCHAR DefaultChar; /* from the first character. */
    UCHAR BreakChar;
    ULONG Table; /* where the character table starts. */
    ULONG Size;
    char Face[LF_FACESIZE];
} FNT_INFO;

typedef struct FONT_FACE {
    FONT_FILE *File;
    ULONG FaceIndex;
    USHORT Instance; /* 1-based named variation, zero keeps the original default face. */
    ULONG DirOffset; /* table directory offset in the file. */
    WCHAR Family[LF_FACESIZE];
    WCHAR AltFamily[LF_FACESIZE];     /* localized CJK/non-English family name when distinct. */
    WCHAR TypoFamily[LF_FACESIZE]; /* name id 16 when present, for weight variants. */
    WCHAR AltTypoFamily[LF_FACESIZE];
    WCHAR FullName[LF_FULLFACESIZE];
    WCHAR AltFullName[LF_FULLFACESIZE];
    WCHAR Style[LF_FACESIZE];
    LONG Weight;
    BOOLEAN Italic;
    BOOLEAN Fixed;
    BOOLEAN Symbol;
    BOOLEAN Loaded;
    BOOLEAN Raster;
    BOOLEAN Signed; /* has a DSIG table. */
    BOOLEAN Postscript; /* OpenType face with CFF outlines. */
    FNT_INFO Fnt;
    USHORT UnitsPerEm;
    LONG WinAscent;
    LONG WinDescent;
    LONG AvgWidth;
    LONG MaxAdvance;
    LONG LineGap; /* hhea line gap plus the hhea vs win metrics difference, like windows computes leading. */
    UCHAR PitchFamily; /* FF_* guessed from the panose classification. */
    FONTSIGNATURE Signature;
    MimeTtfFont Ttf;
    MimeTtfMetrics Metrics;
    WCRANGE *Ranges; /* GetFontUnicodeRanges cache. */
    ULONG RangeCount;
    ULONG GlyphsSupported;
} FONT_FACE;

extern const MimeAllocator FontAllocator;
LONG FontFixMul(LONG scale,LONG units);

static inline LONG FontBoldSize(LONG em, int *bx, int *by)
{
    *by = em > 0 ? (int)((em * 20 - 10) / 1000) : 0;
    *bx = *by + 1;
    return em > 50 ? em - (LONG)((1310 * (int64_t)em) >> 16) : em;
}
static inline float FontGlyphShrink(const FONT_INSTANCE *fi)
{
    return fi->EmPixels > 0 ? (float)fi->GlyphPixels / fi->EmPixels : 1.0f;
}
static inline void FontBoldParams(const FONT_INSTANCE *fi, MimeTtfRenderParams *p)
{
    p->embolden = 0;
    if (fi->SimBold) { p->bold_x=fi->BoldX;p->bold_y=fi->BoldY;p->bold_alloc=&FontAllocator; }
}

FONT_FACE *FontMatchFace(const LOGFONTW *lf);
BOOLEAN FontLoadFace(FONT_FACE *f);
/* loads only the asked range from disk when the file is not loaded. tag 0 means the whole face. */
BOOLEAN FontReadTable(FONT_FACE *f, ULONG tag, ULONG offset, PVOID buffer, ULONG size, ULONG *table_size);
ULONG FontRegisterFile(PCWSTR path, HANDLE owner, BOOLEAN hidden);
ULONG FontRegisterMemory(PVOID data, SIZE_T size, HANDLE owner, FONT_FILE **file);
ULONG FontFaceCount(void);
FONT_FACE *FontFaceAt(ULONG index);
BOOLEAN FontFaceVisible(FONT_FACE *f);

ULONG FntList(const UCHAR *data,SIZE_T size,ULONG *offsets,ULONG *sizes,ULONG max);
BOOLEAN FntRead(const UCHAR *fnt,ULONG size,FNT_INFO *info);
BOOLEAN FntGlyph(const UCHAR *fnt,const FNT_INFO *info,ULONG code,ULONG *width,ULONG *bits);
BOOLEAN FntPixel(const UCHAR *fnt,const FNT_INFO *info,ULONG bits,ULONG x,ULONG y);
WCHAR FntToUnicode(UINT codepage,UCHAR c);
int FntFromUnicode(UINT codepage,WCHAR c);
#endif
