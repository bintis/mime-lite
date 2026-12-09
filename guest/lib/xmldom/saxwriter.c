/* MSXML 6 SAX serialization to a BSTR or a caller-owned IStream. */
#include <xmldom/xmldom.h>
#include <mime/win32/msxml-writer.h>

typedef struct Element {
    struct Element *parent;
    UINT length;
    BOOL text, markup;
    WCHAR name[];
} Element;

typedef struct Prefix {
    struct Prefix *next;
    UINT length, uri_length;
    WCHAR data[];
} Prefix;

typedef struct SaxWriter {
    IMXWriter writer;
    MimeSaxContentHandler content;
    MimeSaxLexicalHandler lexical;
    LONG refs;
    XBuf buf;
    IStream *stream;
    BSTR encoding, version;
    Element *element;
    Prefix *prefixes;
    UINT depth, cdata_brackets;
    BOOL pending_tag, cdata, started_bytes;
    VARIANT_BOOL bom, indent, standalone, omit_declaration, raw;
    HRESULT stream_error;
} SaxWriter;

static SaxWriter *from_writer(IMXWriter *iface) { return CONTAINING_RECORD(iface, SaxWriter, writer); }
static SaxWriter *from_content(MimeSaxContentHandler *iface) { return CONTAINING_RECORD(iface, SaxWriter, content); }
static SaxWriter *from_lexical(MimeSaxLexicalHandler *iface) { return CONTAINING_RECORD(iface, SaxWriter, lexical); }

static const WCHAR *encoding(const SaxWriter *w) { return w->encoding ? w->encoding : L"UTF-16"; }
static const WCHAR *version(const SaxWriter *w) { return w->version ? w->version : L"1.0"; }
static HRESULT written(const SaxWriter *w) { return w->buf.failed ? E_OUTOFMEMORY : S_OK; }

static void close_tag(SaxWriter *w)
{
    if (w->pending_tag) {
        xb_putc(&w->buf, '>');
        w->pending_tag = FALSE;
    }
}

static void pop_element(SaxWriter *w)
{
    Element *e = w->element;
    w->element = e->parent;
    w->depth--;
    xd_free(e);
}

static void clear_prefixes(SaxWriter *w)
{
    while (w->prefixes) {
        Prefix *p = w->prefixes;
        w->prefixes = p->next;
        xd_free(p);
    }
}

static HRESULT stream_write(IStream *stream, const void *data, ULONG size)
{
    ULONG count = 0;
    HRESULT hr = stream->lpVtbl->Write(stream, data, size, &count);
    return FAILED(hr) ? hr : count == size ? S_OK : STG_E_WRITEFAULT;
}

static HRESULT write_bytes(SaxWriter *w)
{
    if (FAILED(w->stream_error))
        return w->stream_error;
    if (w->buf.failed)
        return E_OUTOFMEMORY;
    if (!w->stream || !w->buf.length)
        return S_OK;
    BYTE *bytes;
    UINT size;
    const WCHAR *enc = encoding(w);
    UINT cp = xd_code_page(enc);
    if (!xd_encode(w->buf.s, w->buf.length, enc, &bytes, &size))
        return E_OUTOFMEMORY;
    UINT skip = (cp == 1200 || cp == 1201) && (w->started_bytes || !w->bom) ? 2 : 0;
    HRESULT hr = S_OK;
    if (cp == CP_UTF8 && !w->started_bytes && w->bom) {
        static const BYTE utf8_bom[] = {0xef, 0xbb, 0xbf};
        hr = stream_write(w->stream, utf8_bom, sizeof(utf8_bom));
    }
    if (SUCCEEDED(hr) && size > skip)
        hr = stream_write(w->stream, bytes + skip, size - skip);
    xd_free(bytes);
    if (FAILED(hr))
        return w->stream_error = hr; /* Never replay bytes to a stream after a partial write. */
    w->started_bytes = TRUE;
    w->buf.length = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE writer_flush(IMXWriter *iface)
{
    SaxWriter *w = from_writer(iface);
    close_tag(w);
    return write_bytes(w);
}

static HRESULT STDMETHODCALLTYPE writer_query(IMXWriter *iface, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!iid)
        return E_INVALIDARG;
    SaxWriter *w = from_writer(iface);
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IDispatch) || IsEqualIID(iid, &IID_IMXWriter))
        *out = iface;
    else if (IsEqualIID(iid, &IID_ISAXContentHandler))
        *out = &w->content;
    else if (IsEqualIID(iid, &IID_ISAXLexicalHandler))
        *out = &w->lexical;
    else
        return E_NOINTERFACE;
    InterlockedIncrement(&w->refs);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE writer_addref(IMXWriter *iface)
{
    return InterlockedIncrement(&from_writer(iface)->refs);
}

static ULONG STDMETHODCALLTYPE writer_release(IMXWriter *iface)
{
    SaxWriter *w = from_writer(iface);
    LONG refs = InterlockedDecrement(&w->refs);
    if (!refs) {
        if (w->stream) {
            writer_flush(iface);
            w->stream->lpVtbl->Release(w->stream);
        }
        while (w->element)
            pop_element(w);
        clear_prefixes(w);
        xb_free(&w->buf);
        SysFreeString(w->encoding);
        SysFreeString(w->version);
        xd_free(w);
        InterlockedDecrement(&xd_objects);
    }
    return refs;
}

#define SAX_IUNKNOWN(prefix, type) \
    static HRESULT STDMETHODCALLTYPE prefix##_query(type *iface, REFIID iid, void **out) \
    { return writer_query(&from_##prefix(iface)->writer, iid, out); } \
    static ULONG STDMETHODCALLTYPE prefix##_addref(type *iface) \
    { return writer_addref(&from_##prefix(iface)->writer); } \
    static ULONG STDMETHODCALLTYPE prefix##_release(type *iface) \
    { return writer_release(&from_##prefix(iface)->writer); }
SAX_IUNKNOWN(content, MimeSaxContentHandler)
SAX_IUNKNOWN(lexical, MimeSaxLexicalHandler)

static HRESULT STDMETHODCALLTYPE put_output(IMXWriter *iface, VARIANT v)
{
    SaxWriter *w = from_writer(iface);
    IStream *stream = nullptr;
    if (v.vt != VT_EMPTY) {
        IUnknown *object = v.vt == VT_UNKNOWN ? v.punkVal : v.vt == VT_DISPATCH ? (IUnknown *)v.pdispVal : nullptr;
        if (!object)
            return E_INVALIDARG;
        HRESULT hr = object->lpVtbl->QueryInterface(object, &IID_IStream, (void **)&stream);
        if (FAILED(hr))
            return hr;
    }
    if (w->stream) {
        HRESULT hr = writer_flush(iface);
        if (FAILED(hr)) {
            if (stream)
                stream->lpVtbl->Release(stream);
            return hr;
        }
        w->stream->lpVtbl->Release(w->stream);
    }
    w->stream = stream;
    xb_free(&w->buf);
    w->buf.failed = FALSE;
    while (w->element)
        pop_element(w);
    clear_prefixes(w);
    w->pending_tag = w->cdata = w->started_bytes = FALSE;
    w->cdata_brackets = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE get_output(IMXWriter *iface, VARIANT *v)
{
    if (!v)
        return E_POINTER;
    SaxWriter *w = from_writer(iface);
    VariantInit(v);
    HRESULT hr = writer_flush(iface);
    if (FAILED(hr))
        return hr;
    if (w->stream) {
        v->vt = VT_UNKNOWN;
        v->punkVal = (IUnknown *)w->stream;
        w->stream->lpVtbl->AddRef(w->stream);
    } else {
        BSTR str = SysAllocStringLen(w->buf.s, w->buf.length);
        if (!str)
            return E_OUTOFMEMORY;
        v->vt = VT_BSTR;
        v->bstrVal = str;
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE put_encoding(IMXWriter *iface, BSTR value)
{
    UINT cp = value ? xd_code_page(value) : 0;
    if (cp != CP_UTF8 && cp != 1200 && cp != 1201)
        return E_INVALIDARG;
    SaxWriter *w = from_writer(iface);
    if (w->stream && (w->started_bytes || w->buf.length) && cp != xd_code_page(encoding(w)))
        return E_FAIL;
    BSTR copy = SysAllocString(value);
    if (!copy)
        return E_OUTOFMEMORY;
    SysFreeString(w->encoding);
    w->encoding = copy;
    return S_OK;
}

static HRESULT get_string(BSTR *out, const WCHAR *value)
{
    if (!out)
        return E_POINTER;
    *out = SysAllocString(value);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT STDMETHODCALLTYPE get_encoding(IMXWriter *iface, BSTR *out)
{
    return get_string(out, encoding(from_writer(iface)));
}

static HRESULT STDMETHODCALLTYPE put_version(IMXWriter *iface, BSTR value)
{
    if (!value || (wcscmp(value, L"1.0") && wcscmp(value, L"1.1")))
        return E_INVALIDARG;
    BSTR copy = SysAllocString(value);
    if (!copy)
        return E_OUTOFMEMORY;
    SaxWriter *w = from_writer(iface);
    SysFreeString(w->version);
    w->version = copy;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE get_version(IMXWriter *iface, BSTR *out)
{
    return get_string(out, version(from_writer(iface)));
}

#define BOOL_PROPERTY(name, field) \
    static HRESULT STDMETHODCALLTYPE put_##name(IMXWriter *iface, VARIANT_BOOL value) \
    { from_writer(iface)->field = value ? VARIANT_TRUE : VARIANT_FALSE; return S_OK; } \
    static HRESULT STDMETHODCALLTYPE get_##name(IMXWriter *iface, VARIANT_BOOL *out) \
    { if (!out) return E_POINTER; *out = from_writer(iface)->field; return S_OK; }
BOOL_PROPERTY(bom, bom)
BOOL_PROPERTY(indent, indent)
BOOL_PROPERTY(standalone, standalone)
BOOL_PROPERTY(omit, omit_declaration)
BOOL_PROPERTY(raw, raw)

static const struct { const WCHAR *name; DISPID id; } members[] = {
    {L"output", 0x569}, {L"encoding", 0x56b}, {L"byteOrderMark", 0x56c}, {L"indent", 0x56d},
    {L"standalone", 0x56e}, {L"omitXMLDeclaration", 0x56f}, {L"version", 0x570},
    {L"disableOutputEscaping", 0x571}, {L"flush", 0x572},
};

static HRESULT STDMETHODCALLTYPE type_count(IMXWriter *iface, UINT *count)
{
    if (!count)
        return E_POINTER;
    *count = 0;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE type_info(IMXWriter *iface, UINT index, LCID lcid, ITypeInfo **out)
{
    if (!out)
        return E_POINTER;
    *out = nullptr;
    return DISP_E_BADINDEX;
}

static HRESULT STDMETHODCALLTYPE get_ids(IMXWriter *iface, REFIID iid, LPOLESTR *names, UINT count, LCID lcid, DISPID *ids)
{
    if (!IsEqualIID(iid, &IID_NULL))
        return DISP_E_UNKNOWNINTERFACE;
    if (!count || !names || !ids)
        return E_INVALIDARG;
    for (UINT i = 0; i < count; i++)
        ids[i] = DISPID_UNKNOWN;
    for (UINT i = 0; i < RTL_NUMBER_OF(members); i++) {
        if (names[0] && !_wcsicmp(names[0], members[i].name)) {
            ids[0] = members[i].id;
            if (count == 1)
                return S_OK;
            if (count == 2 && ids[0] == 0x569 && names[1] && !_wcsicmp(names[1], L"Destination")) {
                ids[1] = 0x56a;
                return S_OK;
            }
            break;
        }
    }
    return DISP_E_UNKNOWNNAME;
}

static HRESULT STDMETHODCALLTYPE invoke(IMXWriter *iface, DISPID id, REFIID iid, LCID lcid, WORD flags,
                                        DISPPARAMS *params, VARIANT *result, EXCEPINFO *excep, UINT *arg_err)
{
    if (!IsEqualIID(iid, &IID_NULL))
        return DISP_E_UNKNOWNINTERFACE;
    UINT count = params ? params->cArgs : 0;
    BOOL set = (flags & (DISPATCH_PROPERTYPUT | DISPATCH_PROPERTYPUTREF)) != 0;
    if (result)
        VariantInit(result);
    if (id == 0x572)
        return !(flags & DISPATCH_METHOD) ? DISP_E_MEMBERNOTFOUND : count ? DISP_E_BADPARAMCOUNT : writer_flush(iface);
    if (!set && !(flags & DISPATCH_PROPERTYGET))
        return DISP_E_MEMBERNOTFOUND;
    if (count != (UINT)set || (set && !params->rgvarg))
        return DISP_E_BADPARAMCOUNT;
    if (!set && !result)
        return E_POINTER;
    if (id == 0x569)
        return set ? put_output(iface, params->rgvarg[0]) : get_output(iface, result);

    HRESULT (STDMETHODCALLTYPE *set_bool)(IMXWriter *, VARIANT_BOOL);
    HRESULT (STDMETHODCALLTYPE *get_bool)(IMXWriter *, VARIANT_BOOL *);
    switch (id) {
    case 0x56b:
    case 0x570:
        if (set) {
            VARIANT *arg = params->rgvarg;
            if (arg->vt != VT_BSTR) {
                if (arg_err) *arg_err = 0;
                return DISP_E_TYPEMISMATCH;
            }
            return id == 0x56b ? put_encoding(iface, arg->bstrVal) : put_version(iface, arg->bstrVal);
        } else {
            HRESULT hr = id == 0x56b ? get_encoding(iface, &result->bstrVal) : get_version(iface, &result->bstrVal);
            if (SUCCEEDED(hr)) result->vt = VT_BSTR;
            return hr;
        }
    case 0x56c: set_bool = put_bom; get_bool = get_bom; break;
    case 0x56d: set_bool = put_indent; get_bool = get_indent; break;
    case 0x56e: set_bool = put_standalone; get_bool = get_standalone; break;
    case 0x56f: set_bool = put_omit; get_bool = get_omit; break;
    case 0x571: set_bool = put_raw; get_bool = get_raw; break;
    default: return DISP_E_MEMBERNOTFOUND;
    }
    if (set) {
        VARIANT value;
        VariantInit(&value);
        HRESULT hr = VariantChangeType(&value, params->rgvarg, 0, VT_BOOL);
        if (FAILED(hr)) {
            if (arg_err) *arg_err = 0;
            return hr;
        }
        return set_bool(iface, value.boolVal);
    }
    HRESULT hr = get_bool(iface, &result->boolVal);
    if (SUCCEEDED(hr)) result->vt = VT_BOOL;
    return hr;
}

static const IMXWriterVtbl writer_vtbl = {
    writer_query, writer_addref, writer_release, type_count, type_info, get_ids, invoke,
    put_output, get_output, put_encoding, get_encoding, put_bom, get_bom, put_indent, get_indent,
    put_standalone, get_standalone, put_omit, get_omit, put_version, get_version, put_raw, get_raw, writer_flush,
};

static BOOL span(const WCHAR *s, int length)
{
    if (length < 0 || (length && !s))
        return FALSE;
    for (int i = 0; i < length; i++) {
        WCHAR c = s[i];
        if ((c < 0x20 && c != 9 && c != 10 && c != 13) || c >= 0xfffe)
            return FALSE;
    }
    return TRUE;
}

static BOOL name_span(const WCHAR *s, int length, BOOL colon)
{
    return length > 0 && span(s, length) && xd_check_name(s, (UINT)length, colon) < 0;
}

static void escape(XBuf *buf, const WCHAR *s, int length, BOOL attribute)
{
    for (int i = 0; i < length; i++) {
        switch (s[i]) {
        case '&': xb_puta(buf, "&amp;"); break;
        case '<': xb_puta(buf, "&lt;"); break;
        case '>': xb_puta(buf, "&gt;"); break;
        case '"': if (attribute) xb_puta(buf, "&quot;"); else xb_putc(buf, '"'); break;
        case '\t': if (attribute) xb_puta(buf, "&#x9;"); else xb_putc(buf, '\t'); break;
        case '\n': if (attribute) xb_puta(buf, "&#xA;"); else xb_putc(buf, '\n'); break;
        case '\r': xb_puta(buf, "&#xD;"); break;
        default: xb_putc(buf, s[i]); break;
        }
    }
}

static void newline(SaxWriter *w, UINT depth)
{
    xb_puta(&w->buf, "\r\n");
    for (UINT i = 0; i < depth; i++)
        xb_puta(&w->buf, "\t");
}

static void before_markup(SaxWriter *w)
{
    close_tag(w);
    if (w->element) {
        if (w->indent && !w->element->text)
            newline(w, w->depth);
        w->element->markup = TRUE;
    }
}

static HRESULT STDMETHODCALLTYPE locator(MimeSaxContentHandler *iface, IUnknown *loc) { return S_OK; }

static HRESULT STDMETHODCALLTYPE start_document(MimeSaxContentHandler *iface)
{
    SaxWriter *w = from_content(iface);
    if (w->element || w->cdata || w->prefixes)
        return E_FAIL;
    if (!w->omit_declaration) {
        const WCHAR *enc = w->stream ? encoding(w) : L"UTF-16";
        const WCHAR *ver = version(w);
        xb_puta(&w->buf, "<?xml version=\"");
        xb_put(&w->buf, ver, xd_wlen(ver));
        xb_puta(&w->buf, "\" encoding=\"");
        xb_put(&w->buf, enc, xd_wlen(enc));
        xb_puta(&w->buf, w->standalone ? "\" standalone=\"yes\"?>\r\n" : "\" standalone=\"no\"?>\r\n");
    }
    return written(w);
}

static HRESULT STDMETHODCALLTYPE end_document(MimeSaxContentHandler *iface)
{
    SaxWriter *w = from_content(iface);
    if (w->element || w->cdata || w->prefixes)
        return E_FAIL;
    return writer_flush(&w->writer);
}

static HRESULT STDMETHODCALLTYPE start_prefix(MimeSaxContentHandler *iface, const WCHAR *prefix, int len, const WCHAR *uri, int ulen)
{
    if (!span(prefix, len) || !span(uri, ulen) || (len && !name_span(prefix, len, FALSE)) ||
        (SIZE_T)len + (SIZE_T)ulen > (SIZE_MAX - sizeof(Prefix)) / sizeof(WCHAR))
        return E_INVALIDARG;
    SaxWriter *w = from_content(iface);
    Prefix *p = xd_alloc(sizeof(*p) + ((SIZE_T)len + ulen) * sizeof(WCHAR));
    if (!p)
        return E_OUTOFMEMORY;
    p->length = len;
    p->uri_length = ulen;
    if (len) memcpy(p->data, prefix, (SIZE_T)len * sizeof(WCHAR));
    if (ulen) memcpy(p->data + len, uri, (SIZE_T)ulen * sizeof(WCHAR));
    Prefix **end = &w->prefixes;
    while (*end) {
        if ((*end)->length == (UINT)len && (!len || !memcmp((*end)->data, prefix, (SIZE_T)len * sizeof(WCHAR)))) {
            xd_free(p);
            return E_INVALIDARG;
        }
        end = &(*end)->next;
    }
    *end = p;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE end_prefix(MimeSaxContentHandler *iface, const WCHAR *p, int n)
{
    /* Each mapping is emitted on the next start tag; its scope ends with that element. */
    return span(p, n) ? S_OK : E_INVALIDARG;
}

/* The native ISAXAttributes slots used to build a start tag. */
typedef struct Attrs Attrs;
struct Attrs { const struct AttrsVtbl *vtbl; };
struct AttrsVtbl {
    MIME_IUNKNOWN_METHODS(Attrs)
    HRESULT (STDMETHODCALLTYPE *length)(Attrs *, int *);
    HRESULT (STDMETHODCALLTYPE *uri)(Attrs *, int, const WCHAR **, int *);
    HRESULT (STDMETHODCALLTYPE *local)(Attrs *, int, const WCHAR **, int *);
    HRESULT (STDMETHODCALLTYPE *qname)(Attrs *, int, const WCHAR **, int *);
    HRESULT (STDMETHODCALLTYPE *name)(Attrs *, int, const WCHAR **, int *, const WCHAR **, int *, const WCHAR **, int *);
    HRESULT (STDMETHODCALLTYPE *index_name)(Attrs *, const WCHAR *, int, const WCHAR *, int, int *);
    HRESULT (STDMETHODCALLTYPE *index_qname)(Attrs *, const WCHAR *, int, int *);
    HRESULT (STDMETHODCALLTYPE *type)(Attrs *, int, const WCHAR **, int *);
    HRESULT (STDMETHODCALLTYPE *type_name)(Attrs *, const WCHAR *, int, const WCHAR *, int, const WCHAR **, int *);
    HRESULT (STDMETHODCALLTYPE *type_qname)(Attrs *, const WCHAR *, int, const WCHAR **, int *);
    HRESULT (STDMETHODCALLTYPE *value)(Attrs *, int, const WCHAR **, int *);
};

static void attribute(XBuf *tag, const WCHAR *name, int len, const WCHAR *value, int vlen)
{
    xb_putc(tag, ' ');
    xb_put(tag, name, len);
    xb_puta(tag, "=\"");
    escape(tag, value, vlen, TRUE);
    xb_putc(tag, '"');
}

static HRESULT build_attributes(SaxWriter *w, XBuf *tag, Attrs *attrs)
{
    int count = 0;
    if (attrs) {
        HRESULT hr = attrs->vtbl->length(attrs, &count);
        if (FAILED(hr)) return hr;
        if (count < 0) return E_INVALIDARG;
    }
    for (Prefix *p = w->prefixes; p; p = p->next) {
        XBuf name = {};
        xb_puta(&name, "xmlns");
        if (p->length) {
            xb_putc(&name, ':');
            xb_put(&name, p->data, p->length);
        }
        if (name.failed) { xb_free(&name); return E_OUTOFMEMORY; }
        int index;
        if (!attrs || FAILED(attrs->vtbl->index_qname(attrs, name.s, (int)name.length, &index)))
            attribute(tag, name.s, (int)name.length, p->data + p->length, (int)p->uri_length);
        xb_free(&name);
    }
    for (int i = 0; i < count; i++) {
        const WCHAR *name = nullptr, *value = nullptr;
        int len = 0, vlen = 0;
        HRESULT hr = attrs->vtbl->qname(attrs, i, &name, &len);
        if (FAILED(hr)) return hr;
        if (!len) {
            hr = attrs->vtbl->local(attrs, i, &name, &len);
            if (FAILED(hr)) return hr;
        }
        hr = attrs->vtbl->value(attrs, i, &value, &vlen);
        if (FAILED(hr)) return hr;
        if (!name_span(name, len, TRUE) || !span(value, vlen)) return E_INVALIDARG;
        attribute(tag, name, len, value, vlen);
    }
    return tag->failed ? E_OUTOFMEMORY : S_OK;
}

static HRESULT STDMETHODCALLTYPE start_element(MimeSaxContentHandler *iface, const WCHAR *uri, int ulen,
                                                const WCHAR *local, int llen, const WCHAR *name, int len, IUnknown *attrs)
{
    SaxWriter *w = from_content(iface);
    if (!len) { name = local; len = llen; }
    if (w->cdata || !name_span(name, len, TRUE) || (SIZE_T)len > (SIZE_MAX - sizeof(Element)) / sizeof(WCHAR))
        return E_INVALIDARG;
    Element *e = xd_alloc(sizeof(*e) + (SIZE_T)len * sizeof(WCHAR));
    if (!e)
        return E_OUTOFMEMORY;
    e->length = len;
    memcpy(e->name, name, (SIZE_T)len * sizeof(WCHAR));
    XBuf tag = {};
    xb_putc(&tag, '<');
    xb_put(&tag, name, len);
    HRESULT hr = build_attributes(w, &tag, (Attrs *)attrs);
    if (SUCCEEDED(hr)) {
        before_markup(w);
        xb_put(&w->buf, tag.s, tag.length);
        w->pending_tag = TRUE;
        e->parent = w->element;
        w->element = e;
        w->depth++;
        clear_prefixes(w);
        hr = written(w);
    } else {
        xd_free(e);
    }
    xb_free(&tag);
    return hr;
}

static HRESULT STDMETHODCALLTYPE end_element(MimeSaxContentHandler *iface, const WCHAR *uri, int ulen,
                                              const WCHAR *local, int llen, const WCHAR *name, int len)
{
    SaxWriter *w = from_content(iface);
    Element *e = w->element;
    if (!len) { name = local; len = llen; }
    if (!e || w->cdata || !name_span(name, len, TRUE) || e->length != (UINT)len ||
        memcmp(name, e->name, (SIZE_T)len * sizeof(WCHAR)))
        return E_INVALIDARG;
    if (w->pending_tag) {
        xb_puta(&w->buf, "/>");
        w->pending_tag = FALSE;
    } else {
        if (w->indent && e->markup && !e->text)
            newline(w, w->depth - 1);
        xb_puta(&w->buf, "</");
        xb_put(&w->buf, e->name, e->length);
        xb_putc(&w->buf, '>');
    }
    pop_element(w);
    return written(w);
}

static HRESULT STDMETHODCALLTYPE characters(MimeSaxContentHandler *iface, const WCHAR *text, int len)
{
    if (!span(text, len))
        return E_INVALIDARG;
    if (!len)
        return S_OK;
    SaxWriter *w = from_content(iface);
    close_tag(w);
    if (w->element) w->element->text = TRUE;
    if (w->cdata) {
        for (int i = 0; i < len; i++) {
            WCHAR c = text[i];
            if (c == '>' && w->cdata_brackets == 2)
                xb_puta(&w->buf, "]]><![CDATA[");
            xb_putc(&w->buf, c);
            w->cdata_brackets = c == ']' ? min(w->cdata_brackets + 1, 2u) : 0;
        }
    } else if (w->raw) {
        xb_put(&w->buf, text, len);
    } else {
        escape(&w->buf, text, len, FALSE);
    }
    return written(w);
}

static HRESULT STDMETHODCALLTYPE instruction(MimeSaxContentHandler *iface, const WCHAR *target, int tlen,
                                             const WCHAR *data, int len)
{
    SaxWriter *w = from_content(iface);
    if (w->cdata || !name_span(target, tlen, TRUE) || !span(data, len) ||
        (tlen == 3 && !_wcsnicmp(target, L"xml", 3)))
        return E_INVALIDARG;
    for (int i = 1; i < len; i++)
        if (data[i - 1] == '?' && data[i] == '>') return E_INVALIDARG;
    before_markup(w);
    xb_puta(&w->buf, "<?");
    xb_put(&w->buf, target, tlen);
    if (len) {
        xb_putc(&w->buf, ' ');
        xb_put(&w->buf, data, len);
    }
    xb_puta(&w->buf, "?>");
    return written(w);
}

static HRESULT STDMETHODCALLTYPE entity_ref(MimeSaxContentHandler *iface, const WCHAR *name, int len)
{
    SaxWriter *w = from_content(iface);
    if (w->cdata || !name_span(name, len, TRUE))
        return E_INVALIDARG;
    close_tag(w);
    if (w->element) w->element->text = TRUE;
    xb_putc(&w->buf, '&');
    xb_put(&w->buf, name, len);
    xb_putc(&w->buf, ';');
    return written(w);
}

static HRESULT STDMETHODCALLTYPE start_dtd(MimeSaxLexicalHandler *iface, const WCHAR *name, int len,
                                            const WCHAR *pub, int plen, const WCHAR *sys, int slen)
{ return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE end_dtd(MimeSaxLexicalHandler *iface) { return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE entity_boundary(MimeSaxLexicalHandler *iface, const WCHAR *name, int len)
{ return span(name, len) ? S_OK : E_INVALIDARG; }

static HRESULT STDMETHODCALLTYPE start_cdata(MimeSaxLexicalHandler *iface)
{
    SaxWriter *w = from_lexical(iface);
    if (w->cdata) return E_FAIL;
    close_tag(w);
    if (w->element) w->element->text = TRUE;
    xb_puta(&w->buf, "<![CDATA[");
    w->cdata = TRUE;
    w->cdata_brackets = 0;
    return written(w);
}

static HRESULT STDMETHODCALLTYPE end_cdata(MimeSaxLexicalHandler *iface)
{
    SaxWriter *w = from_lexical(iface);
    if (!w->cdata) return E_FAIL;
    xb_puta(&w->buf, "]]>");
    w->cdata = FALSE;
    return written(w);
}

static HRESULT STDMETHODCALLTYPE comment(MimeSaxLexicalHandler *iface, const WCHAR *text, int len)
{
    SaxWriter *w = from_lexical(iface);
    if (w->cdata || !span(text, len) || (len && text[len - 1] == '-'))
        return E_INVALIDARG;
    for (int i = 1; i < len; i++)
        if (text[i - 1] == '-' && text[i] == '-') return E_INVALIDARG;
    before_markup(w);
    xb_puta(&w->buf, "<!--");
    if (len) xb_put(&w->buf, text, len);
    xb_puta(&w->buf, "-->");
    return written(w);
}

static const MimeSaxContentHandlerVtbl content_vtbl = {
    content_query, content_addref, content_release, locator, start_document, end_document, start_prefix, end_prefix,
    start_element, end_element, characters, characters, instruction, entity_ref,
};
static const MimeSaxLexicalHandlerVtbl lexical_vtbl = {
    lexical_query, lexical_addref, lexical_release, start_dtd, end_dtd, entity_boundary, entity_boundary,
    start_cdata, end_cdata, comment,
};

HRESULT xd_create_sax_writer(REFIID iid, void **out)
{
    SaxWriter *w = xd_alloc(sizeof(*w));
    if (!w) return E_OUTOFMEMORY;
    w->writer.lpVtbl = &writer_vtbl;
    w->content.lpVtbl = &content_vtbl;
    w->lexical.lpVtbl = &lexical_vtbl;
    w->bom = VARIANT_TRUE;
    w->refs = 1;
    InterlockedIncrement(&xd_objects);
    HRESULT hr = writer_query(&w->writer, iid, out);
    writer_release(&w->writer);
    return hr;
}
