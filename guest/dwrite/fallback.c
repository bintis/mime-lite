/*
 * IDWriteFontFallback: picks a font for characters the requested family
 * lacks. the requested family goes first, then the ones windows uses for the
 * character's script, then any font that has it.
 */
#include "dw_private.h"

typedef struct DwFallbackMapping {
    DWRITE_UNICODE_RANGE *ranges;
    UINT32 ranges_count;
    WCHAR **targets;
    UINT32 targets_count;
    IDWriteFontCollection *collection;
    WCHAR *base_family;
    FLOAT scale;
} DwFallbackMapping;

typedef struct DwFallback {
    const IDWriteFontFallbackVtbl *lpVtbl;
    LONG refs;
    DwFactory *factory;
    DwFallbackMapping *mappings;
    UINT32 mapping_count;
} DwFallback;

static void free_mapping_fields(DwFallbackMapping *m)
{
    DwFree(m->ranges);
    for (UINT32 j = 0; j < m->targets_count; j++)
        DwFree(m->targets[j]);
    DwFree(m->targets);
    if (m->collection)
        m->collection->lpVtbl->Release(m->collection);
    DwFree(m->base_family);
    memset(m, 0, sizeof(*m));
}

static void free_mappings(DwFallbackMapping *mappings, UINT32 count)
{
    for (UINT32 i = 0; i < count; i++)
        free_mapping_fields(&mappings[i]);
    DwFree(mappings);
}

static WCHAR *dup_wstr(const WCHAR *s)
{
    if (!s)
        return nullptr;
    SIZE_T n = wcslen(s) + 1;
    WCHAR *p = DwAlloc(n * sizeof(WCHAR));
    if (p)
        memcpy(p, s, n * sizeof(WCHAR));
    return p;
}

static HRESULT clone_mapping(const DwFallbackMapping *src, DwFallbackMapping *dst)
{
    memset(dst, 0, sizeof(*dst));
    if (src->ranges_count) {
        dst->ranges = DwAlloc(src->ranges_count * sizeof(DWRITE_UNICODE_RANGE));
        if (!dst->ranges)
            return E_OUTOFMEMORY;
        memcpy(dst->ranges, src->ranges, src->ranges_count * sizeof(DWRITE_UNICODE_RANGE));
        dst->ranges_count = src->ranges_count;
    }
    if (src->targets_count) {
        dst->targets = DwAllocZero(src->targets_count * sizeof(WCHAR *));
        if (!dst->targets) {
            free_mapping_fields(dst);
            return E_OUTOFMEMORY;
        }
        dst->targets_count = src->targets_count;
        for (UINT32 i = 0; i < src->targets_count; i++) {
            dst->targets[i] = dup_wstr(src->targets[i]);
            if (src->targets[i] && !dst->targets[i]) {
                free_mapping_fields(dst);
                return E_OUTOFMEMORY;
            }
        }
    }
    if (src->collection) {
        dst->collection = src->collection;
        dst->collection->lpVtbl->AddRef(dst->collection);
    }
    if (src->base_family) {
        dst->base_family = dup_wstr(src->base_family);
        if (!dst->base_family) {
            free_mapping_fields(dst);
            return E_OUTOFMEMORY;
        }
    }
    dst->scale = src->scale > 0.0f ? src->scale : 1.0f;
    return S_OK;
}

static HRESULT WINAPI fallback_query(IDWriteFontFallback *This, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IDWriteFontFallback)) {
        *out = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG WINAPI fallback_addref(IDWriteFontFallback *This) { return InterlockedIncrement(&((DwFallback *)This)->refs); }

static ULONG WINAPI fallback_release(IDWriteFontFallback *This)
{
    DwFallback *f = (DwFallback *)This;
    ULONG refs = InterlockedDecrement(&f->refs);
    if (!refs) {
        free_mappings(f->mappings, f->mapping_count);
        DwFree(f);
    }
    return refs;
}

static const WCHAR *const g_emoji[] = {L"Segoe UI Emoji", L"Segoe UI Symbol", nullptr};
static const WCHAR *const g_cjk[] = {L"Microsoft YaHei", L"Yu Gothic UI", L"MS Gothic", L"SimSun",
                                     L"Microsoft JhengHei", L"Malgun Gothic", nullptr};
static const WCHAR *const g_thai[] = {L"Leelawadee UI", L"Tahoma", L"Microsoft Sans Serif", nullptr};
static const WCHAR *const g_hangul[] = {L"Malgun Gothic", L"Microsoft YaHei", L"Gulim", nullptr};
static const WCHAR *const g_general[] = {
    L"Segoe UI", L"Segoe UI Symbol", L"Arial", L"Times New Roman", L"Cambria Math", L"Segoe UI Historic",
    L"Nirmala UI", L"Ebrima", L"Gadugi", L"Leelawadee UI", L"Myanmar Text", L"Microsoft Himalaya",
    L"Mongolian Baiti", L"Microsoft New Tai Lue", L"Microsoft Tai Le", L"Microsoft PhagsPa", L"Javanese Text",
    L"Sylfaen", L"Segoe UI Emoji", L"Microsoft YaHei", L"Yu Gothic UI", L"Malgun Gothic", L"MS Gothic",
    L"Microsoft JhengHei", L"SimSun", nullptr};

static BOOL is_emoji(UINT32 c)
{
    return (c >= 0x1F000 && c <= 0x1FAFF) || (c >= 0x2600 && c <= 0x27BF) || c == 0xFE0F || c == 0x200D;
}

static BOOL is_ignorable(UINT32 c)
{
    return c == 0x200C || c == 0x200D || (c >= 0xFE00 && c <= 0xFE0F) || c == 0x34F;
}

static BOOL is_thai(UINT32 c) { return c >= 0x0E00 && c <= 0x0E7F; }

static BOOL is_hangul(UINT32 c) { return (c >= 0x1100 && c <= 0x11FF) || (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0x3130 && c <= 0x318F); }

static BOOL is_cjk(UINT32 c)
{
    return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF) ||
           (c >= 0x20000 && c <= 0x2FFFF);
}

static UINT32 next_code_point(const WCHAR *text, UINT32 length, UINT32 *position)
{
    UINT32 c = text[(*position)++];
    if (c >= 0xD800 && c < 0xDC00 && *position < length && text[*position] >= 0xDC00 && text[*position] < 0xE000)
        c = 0x10000 + ((c - 0xD800) << 10) + (text[(*position)++] - 0xDC00);
    return c;
}

/* opens the family's best entry for the request if it has the character. */
static BOOL try_family(DwCollection *c, UINT32 family, DWRITE_FONT_WEIGHT weight, DWRITE_FONT_STRETCH stretch,
                       DWRITE_FONT_STYLE style, UINT32 cp, UINT32 *entry, DwFontData **data)
{
    const DwFamily *f = &c->families[family];
    if (!f->count)
        return FALSE;
    UINT32 e = DwBestEntry(f, weight, stretch, style);
    DwFontData *d;
    if (FAILED(DwFontDataOpen(f->entries[e].file, f->entries[e].face_index, &d)))
        return FALSE;
    if (!DwFontDataHasCharacter(d, cp)) {
        DwFontDataRelease(d);
        return FALSE;
    }
    *entry = e;
    *data = d;
    return TRUE;
}

static BOOL pick_custom(DwFallback *fb, DwCollection *system, const WCHAR *base, DWRITE_FONT_WEIGHT weight,
                        DWRITE_FONT_STRETCH stretch, DWRITE_FONT_STYLE style, UINT32 cp, DwCollection **found_in,
                        UINT32 *family, UINT32 *entry, DwFontData **data, FLOAT *out_scale)
{
    for (UINT32 i = 0; i < fb->mapping_count; i++) {
        const DwFallbackMapping *m = &fb->mappings[i];
        if (m->base_family && *m->base_family && (!base || _wcsicmp(m->base_family, base) != 0))
            continue;
        BOOL in_range = FALSE;
        for (UINT32 r = 0; r < m->ranges_count; r++) {
            if (cp >= m->ranges[r].first && cp <= m->ranges[r].last) {
                in_range = TRUE;
                break;
            }
        }
        if (!in_range)
            continue;
        DwCollection *mc = m->collection ? DwCollectionOf(fb->factory, m->collection) : system;
        if (!mc)
            mc = system;
        for (UINT32 t = 0; t < m->targets_count; t++) {
            UINT32 idx;
            if (m->targets[t] && DwFindFamily(mc, m->targets[t], &idx) &&
                try_family(mc, idx, weight, stretch, style, cp, entry, data)) {
                *found_in = mc;
                *family = idx;
                if (out_scale)
                    *out_scale = m->scale > 0.0f ? m->scale : 1.0f;
                return TRUE;
            }
        }
    }
    return FALSE;
}

static BOOL pick(DwFallback *fb, DwCollection *c, DwCollection *system, const WCHAR *base, DWRITE_FONT_WEIGHT weight,
                 DWRITE_FONT_STRETCH stretch, DWRITE_FONT_STYLE style, UINT32 cp, DwCollection **found_in,
                 UINT32 *family, UINT32 *entry, DwFontData **data, FLOAT *out_scale)
{
    if (out_scale)
        *out_scale = 1.0f;
    UINT32 index;
    if (base && *base && DwFindFamilyExact(c, base, &index) &&
        try_family(c, index, weight, stretch, style, cp, entry, data)) {
        *found_in = c;
        *family = index;
        return TRUE;
    }
    if (fb && fb->mapping_count &&
        pick_custom(fb, system, base, weight, stretch, style, cp, found_in, family, entry, data, out_scale))
        return TRUE;
    const WCHAR *const *lists[2] = {is_emoji(cp)    ? g_emoji
                                    : is_thai(cp)   ? g_thai
                                    : is_hangul(cp) ? g_hangul
                                    : is_cjk(cp)    ? g_cjk
                                                    : nullptr,
                                    g_general};
    for (int l = 0; l < 2; l++) {
        for (const WCHAR *const *name = lists[l]; name && *name; name++) {
            if (DwFindFamily(system, *name, &index) && try_family(system, index, weight, stretch, style, cp, entry, data)) {
                *found_in = system;
                *family = index;
                return TRUE;
            }
        }
    }
    /* last, any font that has it. */
    for (index = 0; index < system->count; index++) {
        if (try_family(system, index, weight, stretch, style, cp, entry, data)) {
            *found_in = system;
            *family = index;
            return TRUE;
        }
    }
    return FALSE;
}

static HRESULT WINAPI fallback_map(IDWriteFontFallback *This, IDWriteTextAnalysisSource *source, UINT32 position,
                                   UINT32 length, IDWriteFontCollection *base_collection, const WCHAR *base_family,
                                   DWRITE_FONT_WEIGHT weight, DWRITE_FONT_STYLE style, DWRITE_FONT_STRETCH stretch,
                                   UINT32 *mapped_length, IDWriteFont **mapped_font, FLOAT *scale)
{
    DwFallback *fb = (DwFallback *)This;
    if (!mapped_length || !mapped_font || !scale)
        return E_INVALIDARG;
    *mapped_length = 0;
    *mapped_font = nullptr;
    *scale = 1.0f;
    if (!source || !length || length > 0x100000)
        return E_INVALIDARG;
    WCHAR *text = DwAlloc((SIZE_T)length * sizeof(WCHAR));
    if (!text)
        return E_OUTOFMEMORY;
    UINT32 have = 0;
    while (have < length) {
        const WCHAR *chunk;
        UINT32 n = 0;
        HRESULT hr = source->lpVtbl->GetTextAtPosition(source, position + have, &chunk, &n);
        if (FAILED(hr) || !n || !chunk)
            break;
        if (n > length - have)
            n = length - have;
        memcpy(text + have, chunk, n * sizeof(WCHAR));
        have += n;
    }
    if (!have) {
        DwFree(text);
        return E_INVALIDARG;
    }
    DwCollection *system = DwCollectionOf(fb->factory, nullptr);
    DwCollection *c = base_collection ? DwCollectionOf(fb->factory, base_collection) : system;
    if (!c)
        c = system;
    UINT32 cursor = 0, first = next_code_point(text, have, &cursor);
    DwCollection *found_in;
    UINT32 family, entry;
    DwFontData *data;
    HRESULT hr = S_OK;
    UINT32 base_index = 0xFFFFFFFF;
    BOOL has_base = base_family && *base_family && DwFindFamilyExact(c, base_family, &base_index);
    if (!has_base)
        has_base = DwFindFamilyExact(c, L"Segoe UI", &base_index);
    if (system && pick(fb, c, system, base_family, weight, stretch, style, first, &found_in, &family, &entry, &data, scale)) {
        /* the run goes on while the font has the characters, and a font that is not the requested one gives way to it. */
        BOOL is_base = has_base && found_in == c && family == base_index;
        UINT32 end = cursor;
        while (end < have) {
            UINT32 at = end;
            UINT32 cp = next_code_point(text, have, &at);
            if (is_ignorable(cp)) {
                end = at;
                continue;
            }
            if (!DwFontDataHasCharacter(data, cp))
                break;
            if (!is_base && has_base) {
                UINT32 base_entry;
                DwFontData *base_data;
                if (try_family(c, base_index, weight, stretch, style, cp, &base_entry, &base_data)) {
                    DwFontDataRelease(base_data);
                    break;
                }
            }
            end = at;
        }
        DwFontDataRelease(data);
        *mapped_length = end;
        hr = DwFontCreate(found_in, family, entry, mapped_font);
    } else {
        /* no font has it: the characters after it that no font has either go with it. */
        UINT32 end = cursor;
        while (end < have) {
            UINT32 at = end;
            UINT32 cp = next_code_point(text, have, &at);
            if (system && pick(fb, c, system, base_family, weight, stretch, style, cp, &found_in, &family, &entry, &data, nullptr)) {
                DwFontDataRelease(data);
                break;
            }
            end = at;
        }
        *mapped_length = end;
    }
    DwFree(text);
    return hr;
}

static const IDWriteFontFallbackVtbl g_fallback_vtbl = {
    fallback_query, fallback_addref, fallback_release, fallback_map,
};

HRESULT DwFallbackCreate(DwFactory *factory, IDWriteFontFallback **out)
{
    DwFallback *f = DwAllocZero(sizeof(*f));
    if (!f)
        return E_OUTOFMEMORY;
    f->lpVtbl = &g_fallback_vtbl;
    f->refs = 1;
    f->factory = factory;
    *out = (IDWriteFontFallback *)f;
    return S_OK;
}

typedef struct DwFallbackBuilder {
    const IDWriteFontFallbackBuilderVtbl *lpVtbl;
    LONG refs;
    DwFactory *factory;
    DwFallbackMapping *mappings;
    UINT32 count;
    UINT32 capacity;
} DwFallbackBuilder;

static HRESULT WINAPI builder_query(IDWriteFontFallbackBuilder *This, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, &IID_IDWriteFontFallbackBuilder)) {
        *out = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG WINAPI builder_addref(IDWriteFontFallbackBuilder *This)
{
    return InterlockedIncrement(&((DwFallbackBuilder *)This)->refs);
}

static ULONG WINAPI builder_release(IDWriteFontFallbackBuilder *This)
{
    DwFallbackBuilder *b = (DwFallbackBuilder *)This;
    ULONG refs = InterlockedDecrement(&b->refs);
    if (!refs) {
        free_mappings(b->mappings, b->count);
        DwFree(b);
    }
    return refs;
}

static HRESULT builder_ensure(DwFallbackBuilder *b, UINT32 add)
{
    if (b->count + add <= b->capacity)
        return S_OK;
    UINT32 cap = b->capacity ? b->capacity * 2 : 8;
    while (cap < b->count + add)
        cap *= 2;
    DwFallbackMapping *arr = DwAllocZero(cap * sizeof(DwFallbackMapping));
    if (!arr)
        return E_OUTOFMEMORY;
    if (b->count)
        memcpy(arr, b->mappings, b->count * sizeof(DwFallbackMapping));
    DwFree(b->mappings);
    b->mappings = arr;
    b->capacity = cap;
    return S_OK;
}

static HRESULT WINAPI builder_add_mapping(IDWriteFontFallbackBuilder *This, const DWRITE_UNICODE_RANGE *ranges,
                                          UINT32 ranges_count, const WCHAR **target_families, UINT32 target_count,
                                          IDWriteFontCollection *collection, const WCHAR *locale_name,
                                          const WCHAR *base_family, FLOAT scale)
{
    (void)locale_name;
    DwFallbackBuilder *b = (DwFallbackBuilder *)This;
    if (!ranges || !ranges_count || (target_count && !target_families) || scale < 0.0f)
        return E_INVALIDARG;
    HRESULT hr = builder_ensure(b, 1);
    if (FAILED(hr))
        return hr;
    DwFallbackMapping tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.ranges = (DWRITE_UNICODE_RANGE *)ranges;
    tmp.ranges_count = ranges_count;
    tmp.targets = (WCHAR **)target_families;
    tmp.targets_count = target_count;
    tmp.collection = collection;
    tmp.base_family = (WCHAR *)base_family;
    tmp.scale = scale > 0.0f ? scale : 1.0f;
    hr = clone_mapping(&tmp, &b->mappings[b->count]);
    if (FAILED(hr))
        return hr;
    b->count++;
    return S_OK;
}

static HRESULT WINAPI builder_add_mappings(IDWriteFontFallbackBuilder *This, IDWriteFontFallback *fallback)
{
    DwFallbackBuilder *b = (DwFallbackBuilder *)This;
    if (!fallback)
        return E_INVALIDARG;
    if (fallback->lpVtbl != &g_fallback_vtbl)
        return S_OK;
    DwFallback *src = (DwFallback *)fallback;
    if (!src->mapping_count)
        return S_OK;
    HRESULT hr = builder_ensure(b, src->mapping_count);
    if (FAILED(hr))
        return hr;
    for (UINT32 i = 0; i < src->mapping_count; i++) {
        hr = clone_mapping(&src->mappings[i], &b->mappings[b->count]);
        if (FAILED(hr))
            return hr;
        b->count++;
    }
    return S_OK;
}

static HRESULT WINAPI builder_create_fallback(IDWriteFontFallbackBuilder *This, IDWriteFontFallback **out)
{
    DwFallbackBuilder *b = (DwFallbackBuilder *)This;
    if (!out)
        return E_POINTER;
    *out = nullptr;
    IDWriteFontFallback *fb_iface = nullptr;
    HRESULT hr = DwFallbackCreate(b->factory, &fb_iface);
    if (FAILED(hr))
        return hr;
    DwFallback *fb = (DwFallback *)fb_iface;
    if (b->count) {
        fb->mappings = DwAllocZero(b->count * sizeof(DwFallbackMapping));
        if (!fb->mappings) {
            fb_iface->lpVtbl->Release(fb_iface);
            return E_OUTOFMEMORY;
        }
        for (UINT32 i = 0; i < b->count; i++) {
            hr = clone_mapping(&b->mappings[i], &fb->mappings[fb->mapping_count]);
            if (FAILED(hr)) {
                fb_iface->lpVtbl->Release(fb_iface);
                return hr;
            }
            fb->mapping_count++;
        }
    }
    *out = fb_iface;
    return S_OK;
}

static const IDWriteFontFallbackBuilderVtbl g_builder_vtbl = {
    builder_query, builder_addref, builder_release, builder_add_mapping, builder_add_mappings, builder_create_fallback,
};

HRESULT DwFallbackBuilderCreate(DwFactory *factory, IDWriteFontFallbackBuilder **out)
{
    DwFallbackBuilder *b = DwAllocZero(sizeof(*b));
    if (!b)
        return E_OUTOFMEMORY;
    b->lpVtbl = &g_builder_vtbl;
    b->refs = 1;
    b->factory = factory;
    *out = (IDWriteFontFallbackBuilder *)b;
    return S_OK;
}
