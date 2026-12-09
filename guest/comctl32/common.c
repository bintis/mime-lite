/*
 * helpers the controls share: memory, strings, parent notifications and off screen painting.
 */
#include "comctl32_private.h"

void *CcAlloc(SIZE_T size)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size ? size : 1);
}

void *CcReAlloc(void *p, SIZE_T size)
{
    if (!p)
        return CcAlloc(size);
    return HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, p, size ? size : 1);
}

void CcFree(void *p)
{
    if (p)
        HeapFree(GetProcessHeap(), 0, p);
}

LPWSTR CcStrDupW(LPCWSTR s)
{
    if (!s)
        return nullptr;
    SIZE_T n = wcslen(s) + 1;
    LPWSTR d = CcAlloc(n * sizeof(WCHAR));
    if (d)
        memcpy(d, s, n * sizeof(WCHAR));
    return d;
}

LPWSTR CcStrDupAtoW(LPCSTR s)
{
    if (!s)
        return nullptr;
    int n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
    LPWSTR d = CcAlloc((SIZE_T)(n > 0 ? n : 1) * sizeof(WCHAR));
    if (d && n > 0)
        MultiByteToWideChar(CP_ACP, 0, s, -1, d, n);
    return d;
}

BOOL CcSetText(LPWSTR *slot, LPCWSTR text)
{
    LPWSTR copy = nullptr;
    if (text == LPSTR_TEXTCALLBACKW)
        copy = LPSTR_TEXTCALLBACKW;
    else if (text && !(copy = CcStrDupW(text)))
        return FALSE;
    if (*slot != LPSTR_TEXTCALLBACKW)
        CcFree(*slot);
    *slot = copy;
    return TRUE;
}

BOOL CcSetTextA(LPWSTR *slot, LPCSTR text)
{
    if (text == LPSTR_TEXTCALLBACKA)
        return CcSetText(slot, LPSTR_TEXTCALLBACKW);
    LPWSTR w = CcStrDupAtoW(text);
    if (text && !w)
        return FALSE;
    if (*slot != LPSTR_TEXTCALLBACKW)
        CcFree(*slot);
    *slot = w;
    return TRUE;
}

int CcCopyText(LPWSTR dst, int max, LPCWSTR src)
{
    if (!dst || max <= 0)
        return 0;
    int n = 0;
    if (src && src != LPSTR_TEXTCALLBACKW)
        for (; n < max - 1 && src[n]; n++)
            dst[n] = src[n];
    dst[n] = 0;
    return n;
}

int CcCopyTextA(LPSTR dst, int max, LPCWSTR src)
{
    if (!dst || max <= 0)
        return 0;
    int used = 0;
    while (src && src != LPSTR_TEXTCALLBACKW && *src) {
        int count = src[0] >= 0xd800 && src[0] <= 0xdbff && src[1] >= 0xdc00 && src[1] <= 0xdfff ? 2 : 1;
        char bytes[8];
        int size = WideCharToMultiByte(CP_ACP, 0, src, count, bytes, sizeof(bytes), nullptr, nullptr);
        if (size <= 0 || size >= max - used)
            break;
        memcpy(dst + used, bytes, size);
        used += size;
        src += count;
    }
    dst[used] = 0;
    return used;
}

void CcNotifyInit(CC_NOTIFY *n, HWND hwnd, HWND parent)
{
    n->Hwnd = hwnd;
    n->Parent = parent;
    n->Unicode = parent && SendMessageW(parent, WM_NOTIFYFORMAT, (WPARAM)hwnd, NF_QUERY) == NFR_UNICODE;
}

LRESULT CcNotifyFormat(CC_NOTIFY *n, HWND from, LPARAM command)
{
    if (command == NF_QUERY)
        return NFR_UNICODE;
    if (command == NF_REQUERY) {
        n->Unicode = n->Parent && SendMessageW(n->Parent, WM_NOTIFYFORMAT, (WPARAM)n->Hwnd, NF_QUERY) == NFR_UNICODE;
        return n->Unicode ? NFR_UNICODE : NFR_ANSI;
    }
    return 0;
}

/* the unicode notification codes and their ansi twins. */
static const struct {
    UINT W, A;
} g_ansi_codes[] = {
    {LVN_GETDISPINFOW, LVN_GETDISPINFOA},       {LVN_SETDISPINFOW, LVN_SETDISPINFOA},
    {LVN_BEGINLABELEDITW, LVN_BEGINLABELEDITA}, {LVN_ENDLABELEDITW, LVN_ENDLABELEDITA},
    {LVN_ODFINDITEMW, LVN_ODFINDITEMA},         {LVN_GETINFOTIPW, LVN_GETINFOTIPA},
    {LVN_INCREMENTALSEARCHW, LVN_INCREMENTALSEARCHA},
    {HDN_ITEMCHANGINGW, HDN_ITEMCHANGINGA},     {HDN_ITEMCHANGEDW, HDN_ITEMCHANGEDA},
    {HDN_ITEMCLICKW, HDN_ITEMCLICKA},           {HDN_ITEMDBLCLICKW, HDN_ITEMDBLCLICKA},
    {HDN_DIVIDERDBLCLICKW, HDN_DIVIDERDBLCLICKA}, {HDN_BEGINTRACKW, HDN_BEGINTRACKA},
    {HDN_ENDTRACKW, HDN_ENDTRACKA},             {HDN_TRACKW, HDN_TRACKA},
    {HDN_GETDISPINFOW, HDN_GETDISPINFOA},       {TVN_SELCHANGINGW, TVN_SELCHANGINGA},
    {TVN_SELCHANGEDW, TVN_SELCHANGEDA},         {TVN_GETDISPINFOW, TVN_GETDISPINFOA},
    {TVN_SETDISPINFOW, TVN_SETDISPINFOA},       {TVN_ITEMEXPANDINGW, TVN_ITEMEXPANDINGA},
    {TVN_ITEMEXPANDEDW, TVN_ITEMEXPANDEDA},     {TVN_BEGINDRAGW, TVN_BEGINDRAGA},
    {TVN_DELETEITEMW, TVN_DELETEITEMA},         {TVN_BEGINLABELEDITW, TVN_BEGINLABELEDITA},
    {TVN_ENDLABELEDITW, TVN_ENDLABELEDITA},     {TTN_GETDISPINFOW, TTN_GETDISPINFOA},
};

LRESULT CcNotify(CC_NOTIFY *n, UINT code, NMHDR *hdr)
{
    if (!n->Parent || !IsWindow(n->Parent))
        return 0;
    if (!n->Unicode)
        for (SIZE_T i = 0; i < sizeof(g_ansi_codes) / sizeof(g_ansi_codes[0]); i++)
            if (g_ansi_codes[i].W == code) {
                code = g_ansi_codes[i].A;
                break;
            }
    hdr->hwndFrom = n->Hwnd;
    hdr->idFrom = (UINT_PTR)GetDlgCtrlID(n->Hwnd);
    hdr->code = code;
    return SendMessageW(n->Parent, WM_NOTIFY, hdr->idFrom, (LPARAM)hdr);
}

LRESULT CcNotifyHdr(CC_NOTIFY *n, UINT code)
{
    NMHDR hdr;
    return CcNotify(n, code, &hdr);
}

LRESULT CcNotifyMouse(CC_NOTIFY *n, UINT code, DWORD_PTR item, DWORD_PTR data, POINT pt)
{
    NMMOUSE nm = {};
    nm.dwItemSpec = item;
    nm.dwItemData = data;
    nm.pt = pt;
    return CcNotify(n, code, &nm.hdr);
}

typedef struct CC_BUFFER_CACHE {
    HDC Dc;
    HBITMAP Bitmap;
    HGDIOBJ OldBitmap;
    int Width;
    int Height;
} CC_BUFFER_CACHE;

static PVOID volatile g_idle_buffer;

static void free_buffer_cache(CC_BUFFER_CACHE *cache)
{
    if (!cache)
        return;
    if (cache->Dc) {
        if (cache->OldBitmap)
            SelectObject(cache->Dc, cache->OldBitmap);
        DeleteDC(cache->Dc);
    }
    if (cache->Bitmap)
        DeleteObject(cache->Bitmap);
    CcFree(cache);
}

void CcFreeBufferCache(void)
{
    free_buffer_cache(InterlockedExchangePointer(&g_idle_buffer, nullptr));
}

HDC CcBeginBuffer(CC_DRAW_BUFFER *b, HDC target, const RECT *rect)
{
    b->Target = target;
    b->Dc = nullptr;
    b->Bitmap = nullptr;
    b->Old = nullptr;
    b->Cached = nullptr;
    b->Rect = *rect;
    int w = rect->right - rect->left, h = rect->bottom - rect->top;
    if (w <= 0 || h <= 0)
        return target;
    if (w <= 2048 && h <= 2048 && GetDeviceCaps(target, BITSPIXEL) == 32) {
        CC_BUFFER_CACHE *cache = InterlockedExchangePointer(&g_idle_buffer, nullptr);
        if (cache && (cache->Width < w || cache->Height < h)) {
            int nw = cache->Width > w ? cache->Width : w;
            int nh = cache->Height > h ? cache->Height : h;
            HBITMAP nb = CreateCompatibleBitmap(target, nw, nh);
            if (nb && SelectObject(cache->Dc, nb)) {
                DeleteObject(cache->Bitmap);
                cache->Bitmap = nb;
                cache->Width = nw;
                cache->Height = nh;
            } else {
                if (nb)
                    DeleteObject(nb);
                free_buffer_cache(cache);
                cache = nullptr;
            }
        }
        if (!cache) {
            cache = CcAlloc(sizeof(*cache));
            if (cache) {
                cache->Dc = CreateCompatibleDC(target);
                cache->Bitmap = cache->Dc ? CreateCompatibleBitmap(target, w, h) : nullptr;
                cache->OldBitmap = cache->Bitmap ? SelectObject(cache->Dc, cache->Bitmap) : nullptr;
                if (!cache->OldBitmap) {
                    free_buffer_cache(cache);
                    cache = nullptr;
                } else {
                    cache->Width = w;
                    cache->Height = h;
                }
            }
        }
        if (cache) {
            if (SaveDC(cache->Dc)) {
                SetWindowOrgEx(cache->Dc, rect->left, rect->top, nullptr);
                SelectObject(cache->Dc, GetCurrentObject(target, OBJ_FONT));
                SetTextColor(cache->Dc, GetTextColor(target));
                SetBkColor(cache->Dc, GetBkColor(target));
                b->Dc = cache->Dc;
                b->Cached = cache;
                return b->Dc;
            }
            free_buffer_cache(cache);
        }
    }
    b->Dc = CreateCompatibleDC(target);
    b->Bitmap = CreateCompatibleBitmap(target, w, h);
    if (!b->Dc || !b->Bitmap) {
        if (b->Dc)
            DeleteDC(b->Dc);
        if (b->Bitmap)
            DeleteObject(b->Bitmap);
        b->Dc = nullptr;
        b->Bitmap = nullptr;
        return target;
    }
    b->Old = SelectObject(b->Dc, b->Bitmap);
    SetWindowOrgEx(b->Dc, rect->left, rect->top, nullptr);
    SelectObject(b->Dc, GetCurrentObject(target, OBJ_FONT));
    SetTextColor(b->Dc, GetTextColor(target));
    SetBkColor(b->Dc, GetBkColor(target));
    return b->Dc;
}

void CcEndBuffer(CC_DRAW_BUFFER *b)
{
    if (!b->Dc)
        return;
    SetWindowOrgEx(b->Dc, 0, 0, nullptr);
    BitBlt(b->Target, b->Rect.left, b->Rect.top, b->Rect.right - b->Rect.left, b->Rect.bottom - b->Rect.top, b->Dc, 0,
           0, SRCCOPY);
    if (b->Cached) {
        CC_BUFFER_CACHE *cache = b->Cached;
        b->Cached = nullptr;
        b->Dc = nullptr;
        if (!RestoreDC(cache->Dc, -1) || InterlockedCompareExchangePointer(&g_idle_buffer, cache, nullptr))
            free_buffer_cache(cache);
        return;
    }
    SelectObject(b->Dc, b->Old);
    DeleteObject(b->Bitmap);
    DeleteDC(b->Dc);
    b->Dc = nullptr;
}

void CcFillSolid(HDC dc, const RECT *rect, COLORREF color)
{
    COLORREF old = SetBkColor(dc, color);
    ExtTextOutW(dc, 0, 0, ETO_OPAQUE, rect, nullptr, 0, nullptr);
    SetBkColor(dc, old);
}

static HFONT g_icon_title_font;

HFONT CcIconTitleFont(void)
{
    if (!g_icon_title_font) {
        LOGFONTW lf;
        if (SystemParametersInfoW(SPI_GETICONTITLELOGFONT, sizeof(lf), &lf, 0))
            g_icon_title_font = CreateFontIndirectW(&lf);
        if (!g_icon_title_font)
            g_icon_title_font = GetStockObject(DEFAULT_GUI_FONT);
    }
    return g_icon_title_font;
}

BOOL CcFocusCuesHidden(HWND hwnd)
{
    return (SendMessageW(hwnd, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS) != 0;
}

void CcDrawThemedEdge(HWND hwnd, HTHEME theme)
{
    CcDrawThemedEdgePart(hwnd, theme, 0, 0);
}

void CcDrawThemedEdgePart(HWND hwnd, HTHEME theme, int part, int state)
{
    if (!theme || !(GetWindowLongW(hwnd, GWL_EXSTYLE) & WS_EX_CLIENTEDGE))
        return;
    RECT w;
    GetWindowRect(hwnd, &w);
    OffsetRect(&w, -w.left, -w.top);
    HDC dc = GetWindowDC(hwnd);
    if (!dc)
        return;
    UINT dpi = GetDpiForWindow(hwnd);
    int ex = GetSystemMetricsForDpi(SM_CXEDGE, dpi), ey = GetSystemMetricsForDpi(SM_CYEDGE, dpi);
    ExcludeClipRect(dc, w.left + ex, w.top + ey, w.right - ex, w.bottom - ey);
    DrawThemeBackground(theme, dc, part, state, &w, nullptr);
    ReleaseDC(hwnd, dc);
}

static SRWLOCK g_theme_lock = SRWLOCK_INIT;
static struct {
    LPCWSTR Name;
    UINT Dpi;
    HTHEME Theme;
} g_themes[16];

HTHEME CcClassTheme(HWND hwnd, LPCWSTR name)
{
    if (!IsAppThemed())
        return nullptr;
    UINT dpi = GetDpiForWindow(hwnd);
    HTHEME theme = nullptr;
    AcquireSRWLockExclusive(&g_theme_lock);
    SIZE_T i = 0;
    while (i < RTL_NUMBER_OF(g_themes) && g_themes[i].Theme && (g_themes[i].Dpi != dpi || wcscmp(g_themes[i].Name, name)))
        i++;
    if (i < RTL_NUMBER_OF(g_themes)) {
        if (!g_themes[i].Theme) {
            g_themes[i].Name = name;
            g_themes[i].Dpi = dpi;
            g_themes[i].Theme = OpenThemeDataForDpi(nullptr, name, dpi);
        }
        theme = g_themes[i].Theme;
    }
    ReleaseSRWLockExclusive(&g_theme_lock);
    return theme;
}

typedef struct WINDOW_FLAGS {
    struct WINDOW_FLAGS *Next;
    HWND Hwnd;
    UINT Flags;
} WINDOW_FLAGS;

static SRWLOCK g_flags_lock = SRWLOCK_INIT;
static WINDOW_FLAGS *g_flags;

UINT CcWindowFlags(HWND hwnd)
{
    UINT flags = 0;
    AcquireSRWLockShared(&g_flags_lock);
    for (WINDOW_FLAGS *f = g_flags; f; f = f->Next)
        if (f->Hwnd == hwnd) {
            flags = f->Flags;
            break;
        }
    ReleaseSRWLockShared(&g_flags_lock);
    return flags;
}

void CcSetWindowFlags(HWND hwnd, UINT flags)
{
    AcquireSRWLockExclusive(&g_flags_lock);
    WINDOW_FLAGS **link = &g_flags;
    while (*link && (*link)->Hwnd != hwnd)
        link = &(*link)->Next;
    WINDOW_FLAGS *f = *link;
    if (f && !flags) {
        *link = f->Next;
        CcFree(f);
    } else if (f) {
        f->Flags = flags;
    } else if (flags && (f = CcAlloc(sizeof(*f)))) {
        f->Hwnd = hwnd;
        f->Flags = flags;
        f->Next = g_flags;
        g_flags = f;
    }
    ReleaseSRWLockExclusive(&g_flags_lock);
}

/*
 * the pixel counts a control draws with that were chosen for 96 dpi. comctl32 6 scales them (DPISCALEINFO::ScaleMagicX and Y)
 * only when the program asked for it with EnableDpiScaledPadding, the control was told so (message 0x200D), a per monitor
 * v2 window is in a process with PMV2MAGICNUMBERSCALING set, or the control is a themed tab from 192 dpi on.
 */
static volatile LONG g_force_magic, g_pmv2_magic = -1;

void WINAPI EnableDpiScaledPadding(BOOL enable)
{
    g_force_magic = enable != 0;
}

int CcMagicScale(HWND hwnd, BOOL forced, BOOL themed, int value)
{
    if (!hwnd)
        return value;
    UINT dpi = GetDpiForWindow(hwnd);
    if (!dpi)
        dpi = 96;
    BOOL on = g_force_magic || forced;
    if (!on) {
        if (g_pmv2_magic < 0) {
            WCHAR buffer[8];
            g_pmv2_magic = GetEnvironmentVariableW(L"PMV2MAGICNUMBERSCALING", buffer, 8) != 0;
        }
        on = g_pmv2_magic && AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(hwnd),
                                                            DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    }
    if (!on && themed && dpi >= 192)
        on = TRUE;
    return on ? MulDiv(value, (int)dpi, 96) : value;
}

int CcScale(HWND hwnd, int value)
{
    UINT dpi = hwnd ? GetDpiForWindow(hwnd) : 96;
    if (!dpi)
        dpi = 96;
    return MulDiv(value, (int)dpi, 96);
}
