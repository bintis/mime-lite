/*
 * MaskBlt and PlgBlt, made of the copies win32k does: a mask picks per pixel between the foreground and the
 * background raster operation, and a parallelogram is drawn by taking each of its pixels from the source rectangle.
 */
#include "gdi32_private.h"
#include <mime/win32/wingdi.h>

#define ROP_DSNA 0x00220326 /* the destination and not the source. */

static BOOL is_monochrome(HBITMAP bitmap)
{
    BITMAP info;
    return GetObjectW(bitmap, sizeof(info), &info) && info.bmPlanes == 1 && info.bmBitsPixel == 1;
}

/* a raster operation with a foreground in bits 16 to 23 and a background in bits 24 to 31, as a plain one. */
static DWORD fore_rop(DWORD rop4)
{
    return rop4 & 0x00FF0000u;
}

static DWORD back_rop(DWORD rop4)
{
    return (rop4 >> 8) & 0x00FF0000u;
}

/* a copy of the destination to draw on, with the brush the destination draws patterns with. */
static HDC scratch(HDC like, int width, int height, HBITMAP *bitmap, HBITMAP *old, HDC dst, int x, int y)
{
    HDC dc = CreateCompatibleDC(like);
    if (!dc)
        return nullptr;
    *bitmap = CreateCompatibleBitmap(like, width, height);
    if (!*bitmap) {
        DeleteDC(dc);
        return nullptr;
    }
    *old = SelectObject(dc, *bitmap);
    SelectObject(dc, GetCurrentObject(dst, OBJ_BRUSH));
    POINT origin;
    if (GetBrushOrgEx(dst, &origin))
        SetBrushOrgEx(dc, origin.x - x, origin.y - y, nullptr);
    SetTextColor(dc, RGB(0, 0, 0));
    SetBkColor(dc, RGB(255, 255, 255));
    return dc;
}

static void drop(HDC dc, HBITMAP bitmap, HBITMAP old)
{
    if (dc) {
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
    }
}

WINGDIAPI BOOL WINAPI MaskBlt(HDC dst, int x, int y, int width, int height, HDC src, int src_x, int src_y,
                              HBITMAP mask, int mask_x, int mask_y, DWORD rop)
{
    if (MfActive(dst)) {
        SetLastError(ERROR_NOT_SUPPORTED);
        return FALSE;
    }
    if (!mask)
        return BitBlt(dst, x, y, width, height, src, src_x, src_y, fore_rop(rop));
    if (!is_monochrome(mask) || width <= 0 || height <= 0) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    HBITMAP fore_bitmap = nullptr, back_bitmap = nullptr, fore_old = nullptr, back_old = nullptr;
    HDC fore = scratch(dst, width, height, &fore_bitmap, &fore_old, dst, x, y);
    HDC back = fore ? scratch(dst, width, height, &back_bitmap, &back_old, dst, x, y) : nullptr;
    HDC pattern = CreateCompatibleDC(dst);
    HBITMAP pattern_old = pattern ? SelectObject(pattern, mask) : nullptr;
    BOOL ok = fore && back && pattern;
    /* each starts as the destination, takes its operation, and keeps its pixels of the mask. */
    ok = ok && BitBlt(fore, 0, 0, width, height, dst, x, y, SRCCOPY) && BitBlt(back, 0, 0, width, height, dst, x, y, SRCCOPY);
    ok = ok && BitBlt(fore, 0, 0, width, height, src, src_x, src_y, fore_rop(rop)) &&
         BitBlt(back, 0, 0, width, height, src, src_x, src_y, back_rop(rop));
    ok = ok && BitBlt(fore, 0, 0, width, height, pattern, mask_x, mask_y, SRCAND) &&
         BitBlt(back, 0, 0, width, height, pattern, mask_x, mask_y, ROP_DSNA) &&
         BitBlt(fore, 0, 0, width, height, back, 0, 0, SRCPAINT) && BitBlt(dst, x, y, width, height, fore, 0, 0, SRCCOPY);
    DWORD error = GetLastError();
    if (pattern) {
        SelectObject(pattern, pattern_old);
        DeleteDC(pattern);
    }
    drop(back, back_bitmap, back_old);
    drop(fore, fore_bitmap, fore_old);
    if (!ok)
        SetLastError(error);
    return ok;
}

/*
 * PlgBlt: the source rectangle lands on the parallelogram of three corners, upper left, upper right and lower left.
 */
WINGDIAPI BOOL WINAPI PlgBlt(HDC dst, const POINT *corners, HDC src, int src_x, int src_y, int width, int height,
                             HBITMAP mask, int mask_x, int mask_y)
{
    if (MfActive(dst)) {
        SetLastError(ERROR_NOT_SUPPORTED);
        return FALSE;
    }
    return NtGdiPlgBlt(dst, corners, src, src_x, src_y, width, height, mask, mask_x, mask_y, 0);
}
