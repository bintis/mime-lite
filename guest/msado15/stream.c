/*
 * ADODB.Stream implementation (CLSID_CadoStream / IID_ADOStream) with dual COM and IDispatch support.
 * Handles binary and text streams, LoadFromFile/SaveToFile, and UTF-8 / UTF-16 / ASCII charset conversions.
 */
#include "adoprivate.h"
#include <mime/win32/winnls.h>

typedef enum STREAM_DISPID {
    DISPID_STREAM_SIZE = 1,
    DISPID_STREAM_EOS = 2,
    DISPID_STREAM_POSITION = 3,
    DISPID_STREAM_TYPE = 4,
    DISPID_STREAM_LINE_SEPARATOR = 5,
    DISPID_STREAM_STATE = 6,
    DISPID_STREAM_MODE = 7,
    DISPID_STREAM_CHARSET = 8,
    DISPID_STREAM_READ = 9,
    DISPID_STREAM_OPEN = 10,
    DISPID_STREAM_CLOSE = 11,
    DISPID_STREAM_SKIP_LINE = 12,
    DISPID_STREAM_WRITE = 13,
    DISPID_STREAM_SET_EOS = 14,
    DISPID_STREAM_COPY_TO = 15,
    DISPID_STREAM_FLUSH = 16,
    DISPID_STREAM_SAVE_TO_FILE = 17,
    DISPID_STREAM_LOAD_FROM_FILE = 18,
    DISPID_STREAM_READ_TEXT = 19,
    DISPID_STREAM_WRITE_TEXT = 20,
    DISPID_STREAM_CANCEL = 21,
} STREAM_DISPID;

typedef struct ADO_STREAM_OBJ {
    ADOStream Stream;
    LONG Refs;
    LONG State;
    LONG Type;
    LONG Mode;
    LONG LineSeparator;
    WCHAR Charset[64];
    BYTE *Data;
    ULONG Size;
    ULONG Capacity;
    ULONG Position;
} ADO_STREAM_OBJ;

static ADO_STREAM_OBJ *stream_of(ADOStream *This)
{
    return (ADO_STREAM_OBJ *)This;
}

static BOOL ascii_eq_ci(LPCWSTR a, LPCWSTR b)
{
    if (!a || !b)
        return FALSE;
    while (*a && *b) {
        WCHAR ca = *a++, cb = *b++;
        if (ca >= L'A' && ca <= L'Z')
            ca = (WCHAR)(ca - L'A' + L'a');
        if (cb >= L'A' && cb <= L'Z')
            cb = (WCHAR)(cb - L'A' + L'a');
        if (ca != cb)
            return FALSE;
    }
    return *a == 0 && *b == 0;
}

typedef enum CHARSET_KIND {
    CS_UTF8,
    CS_UTF16LE,
    CS_UTF16BE,
    CS_ACP,
} CHARSET_KIND;

static CHARSET_KIND parse_charset(LPCWSTR cs, UINT *codepage)
{
    *codepage = CP_ACP;
    if (!cs || !*cs || ascii_eq_ci(cs, L"unicode") || ascii_eq_ci(cs, L"utf-16") || ascii_eq_ci(cs, L"utf-16le") ||
        ascii_eq_ci(cs, L"utf16") || ascii_eq_ci(cs, L"utf16le") || ascii_eq_ci(cs, L"ucs-2"))
        return CS_UTF16LE;
    if (ascii_eq_ci(cs, L"utf-8") || ascii_eq_ci(cs, L"utf8")) {
        *codepage = CP_UTF8;
        return CS_UTF8;
    }
    if (ascii_eq_ci(cs, L"utf-16be") || ascii_eq_ci(cs, L"utf16be") || ascii_eq_ci(cs, L"unicodefeff"))
        return CS_UTF16BE;
    if (ascii_eq_ci(cs, L"ascii") || ascii_eq_ci(cs, L"us-ascii")) {
        *codepage = 20127;
        return CS_ACP;
    }
    if (ascii_eq_ci(cs, L"iso-8859-1") || ascii_eq_ci(cs, L"latin1")) {
        *codepage = 28591;
        return CS_ACP;
    }
    if (ascii_eq_ci(cs, L"windows-1252")) {
        *codepage = 1252;
        return CS_ACP;
    }
    return CS_ACP;
}

static BOOL stream_reserve(ADO_STREAM_OBJ *s, ULONG need)
{
    if (need <= s->Capacity)
        return TRUE;
    ULONG cap = s->Capacity ? s->Capacity : 256;
    while (cap < need) {
        if (cap > 0x40000000u)
            return FALSE;
        cap *= 2;
    }
    BYTE *buf = s->Data ? HeapReAlloc(GetProcessHeap(), 0, s->Data, cap) : HeapAlloc(GetProcessHeap(), 0, cap);
    if (!buf)
        return FALSE;
    s->Data = buf;
    s->Capacity = cap;
    return TRUE;
}

static HRESULT stream_write_bytes(ADO_STREAM_OBJ *s, const BYTE *src, ULONG count)
{
    if (!count)
        return S_OK;
    if (s->Position > 0x7FFFFFFFu - count)
        return E_OUTOFMEMORY;
    ULONG end = s->Position + count;
    if (!stream_reserve(s, end))
        return E_OUTOFMEMORY;
    memcpy(s->Data + s->Position, src, count);
    s->Position = end;
    if (end > s->Size)
        s->Size = end;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_query_interface(ADOStream *This, REFIID riid, void **object)
{
    if (!object)
        return E_POINTER;
    *object = nullptr;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDispatch) || IsEqualIID(riid, &IID_ADOStream)) {
        *object = This;
        This->lpVtbl->AddRef(This);
        return S_OK;
    }
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE stream_add_ref(ADOStream *This)
{
    return (ULONG)InterlockedIncrement(&stream_of(This)->Refs);
}

static ULONG STDMETHODCALLTYPE stream_release(ADOStream *This)
{
    ADO_STREAM_OBJ *s = stream_of(This);
    LONG refs = InterlockedDecrement(&s->Refs);
    if (!refs) {
        if (s->Data)
            HeapFree(GetProcessHeap(), 0, s->Data);
        HeapFree(GetProcessHeap(), 0, s);
        InterlockedDecrement(&g_ado_objects);
    }
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE stream_get_type_info_count(ADOStream *This, UINT *count)
{
    if (count)
        *count = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_get_type_info(ADOStream *This, UINT index, LCID lcid, void **info)
{
    if (info)
        *info = nullptr;
    return DISP_E_BADINDEX;
}

static HRESULT STDMETHODCALLTYPE stream_get_ids_of_names(ADOStream *This, REFIID riid, LPOLESTR *names, UINT count,
                                                         LCID lcid, DISPID *ids)
{
    if (!names || !ids)
        return E_POINTER;
    static const struct {
        LPCWSTR name;
        DISPID id;
    } map[] = {
        {L"Size", DISPID_STREAM_SIZE},
        {L"EOS", DISPID_STREAM_EOS},
        {L"Position", DISPID_STREAM_POSITION},
        {L"Type", DISPID_STREAM_TYPE},
        {L"LineSeparator", DISPID_STREAM_LINE_SEPARATOR},
        {L"State", DISPID_STREAM_STATE},
        {L"Mode", DISPID_STREAM_MODE},
        {L"Charset", DISPID_STREAM_CHARSET},
        {L"Read", DISPID_STREAM_READ},
        {L"Open", DISPID_STREAM_OPEN},
        {L"Close", DISPID_STREAM_CLOSE},
        {L"SkipLine", DISPID_STREAM_SKIP_LINE},
        {L"Write", DISPID_STREAM_WRITE},
        {L"SetEOS", DISPID_STREAM_SET_EOS},
        {L"CopyTo", DISPID_STREAM_COPY_TO},
        {L"Flush", DISPID_STREAM_FLUSH},
        {L"SaveToFile", DISPID_STREAM_SAVE_TO_FILE},
        {L"LoadFromFile", DISPID_STREAM_LOAD_FROM_FILE},
        {L"ReadText", DISPID_STREAM_READ_TEXT},
        {L"WriteText", DISPID_STREAM_WRITE_TEXT},
        {L"Cancel", DISPID_STREAM_CANCEL},
    };
    HRESULT hr = S_OK;
    for (UINT i = 0; i < count; i++) {
        ids[i] = DISPID_UNKNOWN;
        if (i == 0 && names[i]) {
            for (UINT j = 0; j < RTL_NUMBER_OF(map); j++) {
                if (ascii_eq_ci(names[i], map[j].name)) {
                    ids[i] = map[j].id;
                    break;
                }
            }
        }
        if (ids[i] == DISPID_UNKNOWN)
            hr = DISP_E_UNKNOWNNAME;
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE stream_get_size(ADOStream *This, LONG *size)
{
    if (!size)
        return E_POINTER;
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State != ADO_STATE_OPEN)
        return ADO_E_OBJECT_CLOSED;
    *size = (LONG)s->Size;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_get_eos(ADOStream *This, VARIANT_BOOL *eos)
{
    if (!eos)
        return E_POINTER;
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State != ADO_STATE_OPEN)
        return ADO_E_OBJECT_CLOSED;
    *eos = (s->Position >= s->Size) ? VARIANT_TRUE : VARIANT_FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_get_position(ADOStream *This, LONG *pos)
{
    if (!pos)
        return E_POINTER;
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State != ADO_STATE_OPEN)
        return ADO_E_OBJECT_CLOSED;
    *pos = (LONG)s->Position;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_put_position(ADOStream *This, LONG pos)
{
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State != ADO_STATE_OPEN)
        return ADO_E_OBJECT_CLOSED;
    if (pos < 0)
        return E_INVALIDARG;
    ULONG target = (ULONG)pos;
    if (target > s->Size) {
        if (!stream_reserve(s, target))
            return E_OUTOFMEMORY;
        memset(s->Data + s->Size, 0, target - s->Size);
        s->Size = target;
    }
    s->Position = target;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_get_type(ADOStream *This, LONG *type)
{
    if (!type)
        return E_POINTER;
    *type = stream_of(This)->Type;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_put_type(ADOStream *This, LONG type)
{
    ADO_STREAM_OBJ *s = stream_of(This);
    if (type != ADO_TYPE_BINARY && type != ADO_TYPE_TEXT)
        return E_INVALIDARG;
    if (s->State == ADO_STATE_OPEN && s->Position != 0)
        return E_FAIL;
    s->Type = type;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_get_line_separator(ADOStream *This, LONG *sep)
{
    if (!sep)
        return E_POINTER;
    *sep = stream_of(This)->LineSeparator;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_put_line_separator(ADOStream *This, LONG sep)
{
    if (sep != ADO_CRLF && sep != ADO_LF && sep != ADO_CR)
        return E_INVALIDARG;
    stream_of(This)->LineSeparator = sep;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_get_state(ADOStream *This, LONG *state)
{
    if (!state)
        return E_POINTER;
    *state = stream_of(This)->State;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_get_mode(ADOStream *This, LONG *mode)
{
    if (!mode)
        return E_POINTER;
    *mode = stream_of(This)->Mode;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_put_mode(ADOStream *This, LONG mode)
{
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State == ADO_STATE_OPEN)
        return ADO_E_OBJECT_OPEN;
    s->Mode = mode;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_get_charset(ADOStream *This, BSTR *charset)
{
    if (!charset)
        return E_POINTER;
    *charset = SysAllocString(stream_of(This)->Charset);
    return *charset ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE stream_put_charset(ADOStream *This, BSTR charset)
{
    if (!charset || !*charset)
        return E_INVALIDARG;
    ADO_STREAM_OBJ *s = stream_of(This);
    SIZE_T len = wcslen(charset);
    if (len >= RTL_NUMBER_OF(s->Charset))
        return E_INVALIDARG;
    memcpy(s->Charset, charset, (len + 1) * sizeof(WCHAR));
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_read(ADOStream *This, LONG num_bytes, VARIANT *val)
{
    if (!val)
        return E_POINTER;
    VariantInit(val);
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State != ADO_STATE_OPEN)
        return ADO_E_OBJECT_CLOSED;
    if (s->Type != ADO_TYPE_BINARY)
        return E_FAIL;
    if (num_bytes < ADO_READ_ALL)
        return E_INVALIDARG;
    ULONG avail = s->Position < s->Size ? s->Size - s->Position : 0;
    ULONG take = (num_bytes == ADO_READ_ALL || (ULONG)num_bytes > avail) ? avail : (ULONG)num_bytes;
    if (!take) {
        val->vt = VT_NULL;
        return S_OK;
    }
    SAFEARRAY *sa = SafeArrayCreateVector(VT_UI1, 0, take);
    if (!sa)
        return E_OUTOFMEMORY;
    void *dst = nullptr;
    HRESULT hr = SafeArrayAccessData(sa, &dst);
    if (FAILED(hr)) {
        SafeArrayDestroy(sa);
        return hr;
    }
    memcpy(dst, s->Data + s->Position, take);
    SafeArrayUnaccessData(sa);
    s->Position += take;
    val->vt = VT_ARRAY | VT_UI1;
    val->parray = sa;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_open(ADOStream *This, VARIANT source, LONG mode, LONG options, BSTR user,
                                             BSTR password)
{
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State == ADO_STATE_OPEN)
        return ADO_E_OBJECT_OPEN;
    if (mode)
        s->Mode = mode;
    s->State = ADO_STATE_OPEN;
    s->Position = 0;
    s->Size = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_close(ADOStream *This)
{
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State != ADO_STATE_OPEN)
        return ADO_E_OBJECT_CLOSED;
    s->State = ADO_STATE_CLOSED;
    s->Position = 0;
    s->Size = 0;
    if (s->Data) {
        HeapFree(GetProcessHeap(), 0, s->Data);
        s->Data = nullptr;
        s->Capacity = 0;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_write(ADOStream *This, VARIANT buffer)
{
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State != ADO_STATE_OPEN)
        return ADO_E_OBJECT_CLOSED;
    if (s->Type != ADO_TYPE_BINARY)
        return E_FAIL;
    VARIANT *v = &buffer;
    if (v->vt == (VT_VARIANT | VT_BYREF) && v->pvarVal)
        v = v->pvarVal;
    SAFEARRAY *sa = nullptr;
    if (v->vt == (VT_ARRAY | VT_UI1))
        sa = v->parray;
    else if (v->vt == (VT_ARRAY | VT_UI1 | VT_BYREF) && v->pparray)
        sa = *v->pparray;
    if (!sa)
        return E_INVALIDARG;
    LONG lbound = 0, ubound = -1;
    HRESULT hr = SafeArrayGetLBound(sa, 1, &lbound);
    if (SUCCEEDED(hr))
        hr = SafeArrayGetUBound(sa, 1, &ubound);
    if (FAILED(hr))
        return hr;
    if (ubound < lbound)
        return S_OK;
    ULONG count = (ULONG)(ubound - lbound + 1);
    void *src = nullptr;
    hr = SafeArrayAccessData(sa, &src);
    if (FAILED(hr))
        return hr;
    hr = stream_write_bytes(s, (const BYTE *)src, count);
    SafeArrayUnaccessData(sa);
    return hr;
}

static HRESULT STDMETHODCALLTYPE stream_set_eos(ADOStream *This)
{
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State != ADO_STATE_OPEN)
        return ADO_E_OBJECT_CLOSED;
    s->Size = s->Position;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_flush(ADOStream *This)
{
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State != ADO_STATE_OPEN)
        return ADO_E_OBJECT_CLOSED;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_save_to_file(ADOStream *This, BSTR filename, LONG options)
{
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State != ADO_STATE_OPEN)
        return ADO_E_OBJECT_CLOSED;
    if (!filename || !*filename)
        return E_INVALIDARG;
    DWORD disp = (options == ADO_SAVE_CREATE_OVERWRITE) ? CREATE_ALWAYS : CREATE_NEW;
    HANDLE h = CreateFileW(filename, GENERIC_WRITE, 0, nullptr, disp, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return HRESULT_FROM_WIN32(GetLastError());
    HRESULT hr = S_OK;
    ULONG off = 0;
    while (off < s->Size) {
        DWORD wrote = 0;
        if (!WriteFile(h, s->Data + off, s->Size - off, &wrote, nullptr) || !wrote) {
            hr = HRESULT_FROM_WIN32(GetLastError());
            break;
        }
        off += wrote;
    }
    CloseHandle(h);
    return hr;
}

static HRESULT STDMETHODCALLTYPE stream_load_from_file(ADOStream *This, BSTR filename)
{
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State != ADO_STATE_OPEN)
        return ADO_E_OBJECT_CLOSED;
    if (!filename || !*filename)
        return E_INVALIDARG;
    HANDLE h = CreateFileW(filename, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return HRESULT_FROM_WIN32(GetLastError());
    LARGE_INTEGER li;
    if (!GetFileSizeEx(h, &li) || li.QuadPart < 0 || li.QuadPart > 0x40000000LL) {
        CloseHandle(h);
        return E_FAIL;
    }
    ULONG total = (ULONG)li.QuadPart;
    if (total && !stream_reserve(s, total)) {
        CloseHandle(h);
        return E_OUTOFMEMORY;
    }
    ULONG off = 0;
    HRESULT hr = S_OK;
    while (off < total) {
        DWORD got = 0;
        if (!ReadFile(h, s->Data + off, total - off, &got, nullptr)) {
            hr = HRESULT_FROM_WIN32(GetLastError());
            break;
        }
        if (!got)
            break;
        off += got;
    }
    CloseHandle(h);
    if (SUCCEEDED(hr)) {
        s->Size = off;
        s->Position = 0;
    }
    return hr;
}

static HRESULT decode_text_range(const ADO_STREAM_OBJ *s, ULONG start, ULONG end, BSTR *out)
{
    *out = nullptr;
    if (start >= end) {
        *out = SysAllocStringLen(L"", 0);
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    UINT cp = CP_ACP;
    CHARSET_KIND kind = parse_charset(s->Charset, &cp);
    const BYTE *p = s->Data + start;
    ULONG len = end - start;

    if (kind == CS_UTF8) {
        if (start == 0 && len >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) {
            p += 3;
            len -= 3;
        }
        if (!len) {
            *out = SysAllocStringLen(L"", 0);
            return *out ? S_OK : E_OUTOFMEMORY;
        }
        int wlen = MultiByteToWideChar(CP_UTF8, 0, (const char *)p, (int)len, nullptr, 0);
        if (wlen <= 0)
            return HRESULT_FROM_WIN32(GetLastError());
        BSTR b = SysAllocStringLen(nullptr, (UINT)wlen);
        if (!b)
            return E_OUTOFMEMORY;
        MultiByteToWideChar(CP_UTF8, 0, (const char *)p, (int)len, b, wlen);
        *out = b;
        return S_OK;
    }

    if (kind == CS_UTF16LE) {
        if (start == 0 && len >= 2 && p[0] == 0xFF && p[1] == 0xFE) {
            p += 2;
            len -= 2;
        }
        ULONG chars = len / 2;
        BSTR b = SysAllocStringLen(nullptr, chars);
        if (!b)
            return E_OUTOFMEMORY;
        if (chars)
            memcpy(b, p, chars * sizeof(WCHAR));
        *out = b;
        return S_OK;
    }

    if (kind == CS_UTF16BE) {
        if (start == 0 && len >= 2 && p[0] == 0xFE && p[1] == 0xFF) {
            p += 2;
            len -= 2;
        }
        ULONG chars = len / 2;
        BSTR b = SysAllocStringLen(nullptr, chars);
        if (!b)
            return E_OUTOFMEMORY;
        for (ULONG i = 0; i < chars; i++)
            b[i] = (WCHAR)(((WCHAR)p[2 * i] << 8) | p[2 * i + 1]);
        *out = b;
        return S_OK;
    }

    /* Single-byte / ACP fallback */
    int wlen = MultiByteToWideChar(cp, 0, (const char *)p, (int)len, nullptr, 0);
    if (wlen <= 0 && cp != CP_ACP) {
        cp = CP_ACP;
        wlen = MultiByteToWideChar(CP_ACP, 0, (const char *)p, (int)len, nullptr, 0);
    }
    if (wlen <= 0) {
        /* Fallback: zero-extend bytes */
        BSTR b = SysAllocStringLen(nullptr, len);
        if (!b)
            return E_OUTOFMEMORY;
        for (ULONG i = 0; i < len; i++)
            b[i] = p[i];
        *out = b;
        return S_OK;
    }
    BSTR b = SysAllocStringLen(nullptr, (UINT)wlen);
    if (!b)
        return E_OUTOFMEMORY;
    MultiByteToWideChar(cp, 0, (const char *)p, (int)len, b, wlen);
    *out = b;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_read_text(ADOStream *This, LONG num_chars, BSTR *text)
{
    if (!text)
        return E_POINTER;
    *text = nullptr;
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State != ADO_STATE_OPEN)
        return ADO_E_OBJECT_CLOSED;
    if (s->Type != ADO_TYPE_TEXT)
        return E_FAIL;
    if (num_chars < ADO_READ_LINE)
        return E_INVALIDARG;
    if (s->Position >= s->Size) {
        *text = SysAllocStringLen(L"", 0);
        return *text ? S_OK : E_OUTOFMEMORY;
    }
    if (num_chars == ADO_READ_ALL) {
        HRESULT hr = decode_text_range(s, s->Position, s->Size, text);
        if (SUCCEEDED(hr))
            s->Position = s->Size;
        return hr;
    }
    /* Decode remaining text to locate line boundary or character slice. */
    BSTR full = nullptr;
    HRESULT hr = decode_text_range(s, s->Position, s->Size, &full);
    if (FAILED(hr))
        return hr;
    UINT total_chars = SysStringLen(full);
    UINT take = total_chars;
    UINT consume = total_chars;
    if (num_chars == ADO_READ_LINE) {
        for (UINT i = 0; i < total_chars; i++) {
            if (s->LineSeparator == ADO_CRLF && full[i] == L'\r' && i + 1 < total_chars && full[i + 1] == L'\n') {
                take = i;
                consume = i + 2;
                break;
            }
            if (s->LineSeparator == ADO_LF && full[i] == L'\n') {
                take = i;
                consume = i + 1;
                break;
            }
            if (s->LineSeparator == ADO_CR && full[i] == L'\r') {
                take = i;
                consume = i + 1;
                break;
            }
        }
    } else if ((UINT)num_chars < total_chars) {
        take = (UINT)num_chars;
        consume = take;
    }
    BSTR out = SysAllocStringLen(full, take);
    if (!out) {
        SysFreeString(full);
        return E_OUTOFMEMORY;
    }
    if (consume >= total_chars) {
        s->Position = s->Size;
    } else {
        /* Compute encoded byte count for consumed prefix. */
        UINT cp = CP_ACP;
        CHARSET_KIND kind = parse_charset(s->Charset, &cp);
        ULONG bom_skip = 0;
        if (s->Position == 0) {
            if (kind == CS_UTF8 && s->Size >= 3 && s->Data[0] == 0xEF && s->Data[1] == 0xBB && s->Data[2] == 0xBF)
                bom_skip = 3;
            else if (kind == CS_UTF16LE && s->Size >= 2 && s->Data[0] == 0xFF && s->Data[1] == 0xFE)
                bom_skip = 2;
            else if (kind == CS_UTF16BE && s->Size >= 2 && s->Data[0] == 0xFE && s->Data[1] == 0xFF)
                bom_skip = 2;
        }
        ULONG adv = 0;
        if (kind == CS_UTF16LE || kind == CS_UTF16BE) {
            adv = consume * 2;
        } else {
            int nb = WideCharToMultiByte(kind == CS_UTF8 ? CP_UTF8 : cp, 0, full, (int)consume, nullptr, 0, nullptr,
                                         nullptr);
            adv = nb > 0 ? (ULONG)nb : consume;
        }
        ULONG next_pos = s->Position + bom_skip + adv;
        s->Position = next_pos < s->Size ? next_pos : s->Size;
    }
    SysFreeString(full);
    *text = out;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_skip_line(ADOStream *This)
{
    BSTR dummy = nullptr;
    HRESULT hr = stream_read_text(This, ADO_READ_LINE, &dummy);
    if (dummy)
        SysFreeString(dummy);
    return hr;
}

static HRESULT STDMETHODCALLTYPE stream_write_text(ADOStream *This, BSTR data, LONG options)
{
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State != ADO_STATE_OPEN)
        return ADO_E_OBJECT_CLOSED;
    if (s->Type != ADO_TYPE_TEXT)
        return E_FAIL;
    LPCWSTR src = data ? data : L"";
    UINT slen = data ? SysStringLen(data) : 0;
    WCHAR sep[2];
    UINT sep_len = 0;
    if (options == ADO_WRITE_LINE) {
        if (s->LineSeparator == ADO_CRLF) {
            sep[0] = L'\r';
            sep[1] = L'\n';
            sep_len = 2;
        } else if (s->LineSeparator == ADO_LF) {
            sep[0] = L'\n';
            sep_len = 1;
        } else {
            sep[0] = L'\r';
            sep_len = 1;
        }
    }
    UINT total_w = slen + sep_len;
    if (!total_w)
        return S_OK;
    WCHAR *tmp = HeapAlloc(GetProcessHeap(), 0, total_w * sizeof(WCHAR));
    if (!tmp)
        return E_OUTOFMEMORY;
    if (slen)
        memcpy(tmp, src, slen * sizeof(WCHAR));
    if (sep_len)
        memcpy(tmp + slen, sep, sep_len * sizeof(WCHAR));

    UINT cp = CP_ACP;
    CHARSET_KIND kind = parse_charset(s->Charset, &cp);
    HRESULT hr = S_OK;
    if (kind == CS_UTF16LE) {
        if (s->Position == 0 && s->Size == 0) {
            static const BYTE bom[2] = {0xFF, 0xFE};
            hr = stream_write_bytes(s, bom, 2);
        }
        if (SUCCEEDED(hr))
            hr = stream_write_bytes(s, (const BYTE *)tmp, total_w * sizeof(WCHAR));
    } else if (kind == CS_UTF16BE) {
        if (s->Position == 0 && s->Size == 0) {
            static const BYTE bom[2] = {0xFE, 0xFF};
            hr = stream_write_bytes(s, bom, 2);
        }
        if (SUCCEEDED(hr)) {
            BYTE *be = HeapAlloc(GetProcessHeap(), 0, total_w * 2);
            if (!be) {
                hr = E_OUTOFMEMORY;
            } else {
                for (UINT i = 0; i < total_w; i++) {
                    be[2 * i] = (BYTE)(tmp[i] >> 8);
                    be[2 * i + 1] = (BYTE)(tmp[i] & 0xFF);
                }
                hr = stream_write_bytes(s, be, total_w * 2);
                HeapFree(GetProcessHeap(), 0, be);
            }
        }
    } else {
        UINT target_cp = (kind == CS_UTF8) ? CP_UTF8 : cp;
        int nb = WideCharToMultiByte(target_cp, 0, tmp, (int)total_w, nullptr, 0, nullptr, nullptr);
        if (nb <= 0 && target_cp != CP_ACP) {
            target_cp = CP_ACP;
            nb = WideCharToMultiByte(CP_ACP, 0, tmp, (int)total_w, nullptr, 0, nullptr, nullptr);
        }
        if (nb > 0) {
            BYTE *mb = HeapAlloc(GetProcessHeap(), 0, (ULONG)nb);
            if (!mb) {
                hr = E_OUTOFMEMORY;
            } else {
                WideCharToMultiByte(target_cp, 0, tmp, (int)total_w, (char *)mb, nb, nullptr, nullptr);
                hr = stream_write_bytes(s, mb, (ULONG)nb);
                HeapFree(GetProcessHeap(), 0, mb);
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, tmp);
    return hr;
}

static HRESULT STDMETHODCALLTYPE stream_copy_to(ADOStream *This, ADOStream *dest, LONG char_number)
{
    ADO_STREAM_OBJ *s = stream_of(This);
    if (s->State != ADO_STATE_OPEN)
        return ADO_E_OBJECT_CLOSED;
    if (!dest)
        return E_INVALIDARG;
    if (s->Type == ADO_TYPE_BINARY) {
        VARIANT v;
        VariantInit(&v);
        HRESULT hr = stream_read(This, char_number, &v);
        if (SUCCEEDED(hr) && v.vt == (VT_ARRAY | VT_UI1))
            hr = dest->lpVtbl->Write(dest, v);
        VariantClear(&v);
        return hr;
    }
    BSTR text = nullptr;
    HRESULT hr = stream_read_text(This, char_number, &text);
    if (SUCCEEDED(hr)) {
        hr = dest->lpVtbl->WriteText(dest, text, ADO_WRITE_CHAR);
        SysFreeString(text);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE stream_cancel(ADOStream *This)
{
    return S_OK;
}

static HRESULT arg_to_long(const DISPPARAMS *params, UINT pos, LONG def, LONG *out)
{
    if (!params || pos >= params->cArgs) {
        *out = def;
        return S_OK;
    }
    VARIANT *v = &params->rgvarg[params->cArgs - 1 - pos];
    if (v->vt == VT_ERROR && v->scode == DISP_E_PARAMNOTFOUND) {
        *out = def;
        return S_OK;
    }
    VARIANT tmp;
    VariantInit(&tmp);
    HRESULT hr = VariantChangeType(&tmp, v, 0, VT_I4);
    if (SUCCEEDED(hr))
        *out = tmp.lVal;
    VariantClear(&tmp);
    return hr;
}

static HRESULT arg_to_bstr(const DISPPARAMS *params, UINT pos, BSTR *out)
{
    *out = nullptr;
    if (!params || pos >= params->cArgs)
        return DISP_E_BADPARAMCOUNT;
    VARIANT *v = &params->rgvarg[params->cArgs - 1 - pos];
    VARIANT tmp;
    VariantInit(&tmp);
    HRESULT hr = VariantChangeType(&tmp, v, 0, VT_BSTR);
    if (SUCCEEDED(hr))
        *out = tmp.bstrVal;
    else
        VariantClear(&tmp);
    return hr;
}

static HRESULT STDMETHODCALLTYPE stream_invoke(ADOStream *This, DISPID id, REFIID riid, LCID lcid, WORD flags,
                                               DISPPARAMS *params, VARIANT *result, EXCEPINFO *excep, UINT *arg_error)
{
    if (result)
        VariantInit(result);
    BOOL is_put = (flags & (DISPATCH_PROPERTYPUT | DISPATCH_PROPERTYPUTREF)) != 0;
    BOOL is_get = (flags & DISPATCH_PROPERTYGET) != 0;
    BOOL is_method = (flags & DISPATCH_METHOD) != 0;

    switch (id) {
    case DISPID_STREAM_SIZE: {
        LONG v = 0;
        HRESULT hr = stream_get_size(This, &v);
        if (SUCCEEDED(hr) && result) {
            result->vt = VT_I4;
            result->lVal = v;
        }
        return hr;
    }
    case DISPID_STREAM_EOS: {
        VARIANT_BOOL v = VARIANT_FALSE;
        HRESULT hr = stream_get_eos(This, &v);
        if (SUCCEEDED(hr) && result) {
            result->vt = VT_BOOL;
            result->boolVal = v;
        }
        return hr;
    }
    case DISPID_STREAM_POSITION:
        if (is_put) {
            LONG v = 0;
            if (!params || params->cArgs < 1)
                return DISP_E_BADPARAMCOUNT;
            VARIANT tmp;
            VariantInit(&tmp);
            HRESULT hr = VariantChangeType(&tmp, &params->rgvarg[0], 0, VT_I4);
            if (FAILED(hr))
                return hr;
            v = tmp.lVal;
            return stream_put_position(This, v);
        }
        if (is_get || is_method) {
            LONG v = 0;
            HRESULT hr = stream_get_position(This, &v);
            if (SUCCEEDED(hr) && result) {
                result->vt = VT_I4;
                result->lVal = v;
            }
            return hr;
        }
        return DISP_E_MEMBERNOTFOUND;

    case DISPID_STREAM_TYPE:
        if (is_put) {
            if (!params || params->cArgs < 1)
                return DISP_E_BADPARAMCOUNT;
            VARIANT tmp;
            VariantInit(&tmp);
            HRESULT hr = VariantChangeType(&tmp, &params->rgvarg[0], 0, VT_I4);
            if (FAILED(hr))
                return hr;
            return stream_put_type(This, tmp.lVal);
        }
        if (is_get || is_method) {
            LONG v = 0;
            HRESULT hr = stream_get_type(This, &v);
            if (SUCCEEDED(hr) && result) {
                result->vt = VT_I4;
                result->lVal = v;
            }
            return hr;
        }
        return DISP_E_MEMBERNOTFOUND;

    case DISPID_STREAM_LINE_SEPARATOR:
        if (is_put) {
            if (!params || params->cArgs < 1)
                return DISP_E_BADPARAMCOUNT;
            VARIANT tmp;
            VariantInit(&tmp);
            HRESULT hr = VariantChangeType(&tmp, &params->rgvarg[0], 0, VT_I4);
            if (FAILED(hr))
                return hr;
            return stream_put_line_separator(This, tmp.lVal);
        }
        if (is_get || is_method) {
            LONG v = 0;
            HRESULT hr = stream_get_line_separator(This, &v);
            if (SUCCEEDED(hr) && result) {
                result->vt = VT_I4;
                result->lVal = v;
            }
            return hr;
        }
        return DISP_E_MEMBERNOTFOUND;

    case DISPID_STREAM_STATE: {
        LONG v = 0;
        HRESULT hr = stream_get_state(This, &v);
        if (SUCCEEDED(hr) && result) {
            result->vt = VT_I4;
            result->lVal = v;
        }
        return hr;
    }
    case DISPID_STREAM_MODE:
        if (is_put) {
            if (!params || params->cArgs < 1)
                return DISP_E_BADPARAMCOUNT;
            VARIANT tmp;
            VariantInit(&tmp);
            HRESULT hr = VariantChangeType(&tmp, &params->rgvarg[0], 0, VT_I4);
            if (FAILED(hr))
                return hr;
            return stream_put_mode(This, tmp.lVal);
        }
        if (is_get || is_method) {
            LONG v = 0;
            HRESULT hr = stream_get_mode(This, &v);
            if (SUCCEEDED(hr) && result) {
                result->vt = VT_I4;
                result->lVal = v;
            }
            return hr;
        }
        return DISP_E_MEMBERNOTFOUND;

    case DISPID_STREAM_CHARSET:
        if (is_put) {
            if (!params || params->cArgs < 1)
                return DISP_E_BADPARAMCOUNT;
            VARIANT tmp;
            VariantInit(&tmp);
            HRESULT hr = VariantChangeType(&tmp, &params->rgvarg[0], 0, VT_BSTR);
            if (FAILED(hr))
                return hr;
            hr = stream_put_charset(This, tmp.bstrVal);
            VariantClear(&tmp);
            return hr;
        }
        if (is_get || is_method) {
            BSTR b = nullptr;
            HRESULT hr = stream_get_charset(This, &b);
            if (SUCCEEDED(hr)) {
                if (result) {
                    result->vt = VT_BSTR;
                    result->bstrVal = b;
                } else {
                    SysFreeString(b);
                }
            }
            return hr;
        }
        return DISP_E_MEMBERNOTFOUND;

    case DISPID_STREAM_OPEN: {
        VARIANT src;
        VariantInit(&src);
        src.vt = VT_ERROR;
        src.scode = DISP_E_PARAMNOTFOUND;
        LONG mode = 0, options = -1;
        HRESULT hr = arg_to_long(params, 1, 0, &mode);
        if (SUCCEEDED(hr))
            hr = arg_to_long(params, 2, -1, &options);
        if (FAILED(hr))
            return hr;
        return stream_open(This, src, mode, options, nullptr, nullptr);
    }
    case DISPID_STREAM_CLOSE:
        return stream_close(This);

    case DISPID_STREAM_LOAD_FROM_FILE: {
        BSTR path = nullptr;
        HRESULT hr = arg_to_bstr(params, 0, &path);
        if (FAILED(hr))
            return hr;
        hr = stream_load_from_file(This, path);
        SysFreeString(path);
        return hr;
    }
    case DISPID_STREAM_SAVE_TO_FILE: {
        BSTR path = nullptr;
        LONG opts = ADO_SAVE_CREATE_NOT_EXIST;
        HRESULT hr = arg_to_bstr(params, 0, &path);
        if (SUCCEEDED(hr))
            hr = arg_to_long(params, 1, ADO_SAVE_CREATE_NOT_EXIST, &opts);
        if (FAILED(hr)) {
            SysFreeString(path);
            return hr;
        }
        hr = stream_save_to_file(This, path, opts);
        SysFreeString(path);
        return hr;
    }
    case DISPID_STREAM_READ: {
        LONG num = ADO_READ_ALL;
        HRESULT hr = arg_to_long(params, 0, ADO_READ_ALL, &num);
        if (FAILED(hr))
            return hr;
        VARIANT out;
        VariantInit(&out);
        hr = stream_read(This, num, &out);
        if (SUCCEEDED(hr)) {
            if (result)
                *result = out;
            else
                VariantClear(&out);
        }
        return hr;
    }
    case DISPID_STREAM_READ_TEXT: {
        LONG num = ADO_READ_ALL;
        HRESULT hr = arg_to_long(params, 0, ADO_READ_ALL, &num);
        if (FAILED(hr))
            return hr;
        BSTR b = nullptr;
        hr = stream_read_text(This, num, &b);
        if (SUCCEEDED(hr)) {
            if (result) {
                result->vt = VT_BSTR;
                result->bstrVal = b;
            } else {
                SysFreeString(b);
            }
        }
        return hr;
    }
    case DISPID_STREAM_WRITE: {
        if (!params || params->cArgs < 1)
            return DISP_E_BADPARAMCOUNT;
        return stream_write(This, params->rgvarg[params->cArgs - 1]);
    }
    case DISPID_STREAM_WRITE_TEXT: {
        BSTR data = nullptr;
        LONG opts = ADO_WRITE_CHAR;
        HRESULT hr = arg_to_bstr(params, 0, &data);
        if (SUCCEEDED(hr))
            hr = arg_to_long(params, 1, ADO_WRITE_CHAR, &opts);
        if (FAILED(hr)) {
            SysFreeString(data);
            return hr;
        }
        hr = stream_write_text(This, data, opts);
        SysFreeString(data);
        return hr;
    }
    case DISPID_STREAM_SKIP_LINE:
        return stream_skip_line(This);
    case DISPID_STREAM_SET_EOS:
        return stream_set_eos(This);
    case DISPID_STREAM_FLUSH:
        return stream_flush(This);
    case DISPID_STREAM_CANCEL:
        return stream_cancel(This);
    case DISPID_STREAM_COPY_TO: {
        if (!params || params->cArgs < 1)
            return DISP_E_BADPARAMCOUNT;
        VARIANT *v = &params->rgvarg[params->cArgs - 1];
        IUnknown *unk = nullptr;
        if (v->vt == VT_DISPATCH && v->pdispVal)
            unk = (IUnknown *)v->pdispVal;
        else if (v->vt == VT_UNKNOWN && v->punkVal)
            unk = v->punkVal;
        if (!unk)
            return E_INVALIDARG;
        ADOStream *dest = nullptr;
        HRESULT hr = unk->lpVtbl->QueryInterface(unk, &IID_ADOStream, (void **)&dest);
        if (FAILED(hr))
            return hr;
        LONG num = ADO_READ_ALL;
        hr = arg_to_long(params, 1, ADO_READ_ALL, &num);
        if (SUCCEEDED(hr))
            hr = stream_copy_to(This, dest, num);
        dest->lpVtbl->Release(dest);
        return hr;
    }
    default:
        return DISP_E_MEMBERNOTFOUND;
    }
}

static const ADOStreamVtbl g_stream_vtbl = {
    stream_query_interface,
    stream_add_ref,
    stream_release,
    stream_get_type_info_count,
    stream_get_type_info,
    stream_get_ids_of_names,
    stream_invoke,
    stream_get_size,
    stream_get_eos,
    stream_get_position,
    stream_put_position,
    stream_get_type,
    stream_put_type,
    stream_get_line_separator,
    stream_put_line_separator,
    stream_get_state,
    stream_get_mode,
    stream_put_mode,
    stream_get_charset,
    stream_put_charset,
    stream_read,
    stream_open,
    stream_close,
    stream_skip_line,
    stream_write,
    stream_set_eos,
    stream_copy_to,
    stream_flush,
    stream_save_to_file,
    stream_load_from_file,
    stream_read_text,
    stream_write_text,
    stream_cancel,
};

HRESULT StreamCreate(REFIID riid, void **object)
{
    ADO_STREAM_OBJ *s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
    if (!s)
        return E_OUTOFMEMORY;
    s->Stream.lpVtbl = &g_stream_vtbl;
    s->Refs = 1;
    s->State = ADO_STATE_CLOSED;
    s->Type = ADO_TYPE_TEXT;
    s->Mode = 0;
    s->LineSeparator = ADO_CRLF;
    wcscpy(s->Charset, L"Unicode");
    InterlockedIncrement(&g_ado_objects);
    HRESULT hr = s->Stream.lpVtbl->QueryInterface(&s->Stream, riid, object);
    s->Stream.lpVtbl->Release(&s->Stream);
    return hr;
}
