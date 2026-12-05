/*
 * GetKerningPairsA and GetKerningPairsW: the pairs of the kern table of the font in the device context.
 */
#include "gdi32_private.h"
#include <mime/win32/wingdi.h>

typedef struct KERNINGPAIR_ {
    WORD wFirst;
    WORD wSecond;
    int iKernAmount;
} KERNINGPAIR_;

WINGDIAPI DWORD WINAPI GetKerningPairsW(HDC dc, DWORD count, KERNINGPAIR_ *pairs)
{
    return NtGdiGetKerningPairs(dc, count, pairs);
}

/* the characters of the pairs are the ones of the font's code page, the pairs that have none left out. */
WINGDIAPI DWORD WINAPI GetKerningPairsA(HDC dc, DWORD count, KERNINGPAIR_ *pairs)
{
    DWORD wide = NtGdiGetKerningPairs(dc, 0, nullptr);
    if (!wide)
        return 0;
    KERNINGPAIR_ *all = RtlAllocateHeap(NtCurrentPeb()->ProcessHeap, 0, wide * sizeof(*all));
    if (!all) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    wide = NtGdiGetKerningPairs(dc, wide, all);
    UINT charset = CP_ACP;
    DWORD total = 0;
    for (DWORD i = 0; i < wide; i++) {
        char first[4], second[4];
        WCHAR a = all[i].wFirst, b = all[i].wSecond;
        BOOL lost = FALSE;
        int n1 = WideCharToMultiByte(charset, 0, &a, 1, first, sizeof(first), nullptr, &lost);
        BOOL lost2 = FALSE;
        int n2 = WideCharToMultiByte(charset, 0, &b, 1, second, sizeof(second), nullptr, &lost2);
        if (n1 != 1 || n2 != 1 || lost || lost2)
            continue;
        if (pairs) {
            if (total >= count)
                break;
            pairs[total].wFirst = (BYTE)first[0];
            pairs[total].wSecond = (BYTE)second[0];
            pairs[total].iKernAmount = all[i].iKernAmount;
        }
        total++;
    }
    RtlFreeHeap(NtCurrentPeb()->ProcessHeap, 0, all);
    return total;
}
