#include <mime/win32/msxml-writer.h>
#include <mime/win32/objidl.h>

static unsigned failures;
static void out(const char *s)
{
    DWORD n = 0, written;
    while (s[n]) n++;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &written, NULL);
}
static void check(BOOL ok, const char *name)
{
    if (!ok) failures++;
    out(ok ? "PASS " : "FAIL "); out(name); out("\r\n");
}
static BOOL equals(const WCHAR *a, const WCHAR *b)
{
    if (!a || !b) return FALSE;
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static BOOL text_output(IMXWriter *w, const WCHAR *expected)
{
    VARIANT v;
    VariantInit(&v);
    BOOL ok = w->lpVtbl->get_output(w, &v) == S_OK && v.vt == VT_BSTR && equals(v.bstrVal, expected);
    VariantClear(&v);
    return ok;
}

static BOOL matching_bytes(IStream *s, const BYTE *expected, ULONG size)
{
    LARGE_INTEGER start;
    start.QuadPart = 0;
    BYTE got[192];
    ULONG count;
    if (FAILED(s->lpVtbl->Seek(s, start, STREAM_SEEK_SET, NULL)) ||
        FAILED(s->lpVtbl->Read(s, got, sizeof(got), &count)) || count != size)
        return FALSE;
    for (ULONG i = 0; i < size; i++) if (got[i] != expected[i]) return FALSE;
    return TRUE;
}

/* Minimal stream double whose Write reports a short write. */
typedef struct ShortStream { const IStreamVtbl *lpVtbl; ULONG writes; } ShortStream;
static HRESULT STDMETHODCALLTYPE short_query(IStream *s, REFIID iid, void **out)
{
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IStream)) return E_NOINTERFACE;
    *out = s;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE short_ref(IStream *s) { return 1; }
static HRESULT STDMETHODCALLTYPE short_write(IStream *s, const void *p, ULONG size, ULONG *n)
{
    ((ShortStream *)s)->writes++;
    *n = size ? size - 1 : 0;
    return S_OK;
}
static const IStreamVtbl short_vtbl = {.QueryInterface = short_query, .AddRef = short_ref,
                                      .Release = short_ref, .Write = short_write};

void mainCRTStartup(void)
{
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) ExitProcess(2);
    IMXWriter *w = NULL;
    MimeSaxContentHandler *c = NULL;
    MimeSaxLexicalHandler *l = NULL;
    CLSID clsid;
    hr = CLSIDFromProgID(L"Msxml2.MXXMLWriter.6.0", &clsid);
    check(hr == S_OK && IsEqualGUID(&clsid, &CLSID_MXXMLWriter60), "resolve MSXML6 writer ProgID");
    hr = CoCreateInstance(&CLSID_MXXMLWriter60, NULL, CLSCTX_INPROC_SERVER, &IID_IMXWriter, (void **)&w);
    check(hr == S_OK && w, "activate the real IMXWriter");
    if (!w) goto done;
    const IMXWriterVtbl *v = w->lpVtbl;
    check(v->QueryInterface(w, &IID_ISAXContentHandler, (void **)&c) == S_OK && c, "native SAX content interface");
    check(v->QueryInterface(w, &IID_ISAXLexicalHandler, (void **)&l) == S_OK && l, "native SAX lexical interface");
    if (!c || !l) goto done;
    const MimeSaxContentHandlerVtbl *s = c->lpVtbl;
    const MimeSaxLexicalHandlerVtbl *x = l->lpVtbl;
    IUnknown *identity = NULL;
    check(x->QueryInterface(l, &IID_IUnknown, (void **)&identity) == S_OK && identity == (IUnknown *)w,
          "IMXWriter and SAX views share COM identity");
    if (identity) identity->lpVtbl->Release(identity);
    BSTR encoding = NULL;
    VARIANT_BOOL bom = VARIANT_FALSE;
    check(v->get_encoding(w, &encoding) == S_OK && equals(encoding, L"UTF-16") &&
          v->get_byteOrderMark(w, &bom) == S_OK && bom == VARIANT_TRUE, "default encoding and BOM option");
    SysFreeString(encoding);
    BSTR invalid = SysAllocString(L"not-an-encoding");
    check(invalid && v->put_encoding(w, invalid) == E_INVALIDARG, "reject an unknown encoding without changing the writer");
    SysFreeString(invalid);

    DISPID id;
    LPOLESTR name = L"omitXMLDeclaration";
    VARIANT parameter;
    VariantInit(&parameter);
    parameter.vt = VT_BOOL;
    parameter.boolVal = VARIANT_TRUE;
    DISPID put = DISPID_PROPERTYPUT;
    DISPPARAMS dp = {&parameter, &put, 1, 1};
    check(v->GetIDsOfNames(w, &IID_NULL, &name, 1, 0, &id) == S_OK && id == 0x56f &&
          v->Invoke(w, id, &IID_NULL, 0, DISPATCH_PROPERTYPUT, &dp, NULL, NULL, NULL) == S_OK,
          "set omitXMLDeclaration through IDispatch");
    check(s->startDocument(c) == S_OK && s->startPrefixMapping(c, L"p", 1, L"urn:p", 5) == S_OK &&
          s->startElement(c, L"urn:p", 5, L"root", 4, L"p:root", 6, NULL) == S_OK &&
          s->characters(c, L"a&<", 3) == S_OK && s->startElement(c, NULL, 0, L"e", 1, NULL, 0, NULL) == S_OK &&
          s->endElement(c, NULL, 0, L"e", 1, NULL, 0) == S_OK && x->startCDATA(l) == S_OK &&
          s->characters(c, L"]]", 2) == S_OK && s->characters(c, L">", 1) == S_OK && x->endCDATA(l) == S_OK &&
          s->endElement(c, L"urn:p", 5, L"root", 4, L"p:root", 6) == S_OK &&
          s->endPrefixMapping(c, L"p", 1) == S_OK && s->endDocument(c) == S_OK,
          "serialize SAX namespaces, text, nested elements and CDATA");
    check(text_output(w, L"<p:root xmlns:p=\"urn:p\">a&amp;&lt;<e/><![CDATA[]]]]><![CDATA[>]]></p:root>"),
          "BSTR has exact escaped XML and split CDATA");
    check(x->comment(l, L"invalid--comment", 16) == E_INVALIDARG &&
          s->endElement(c, NULL, 0, L"other", 5, NULL, 0) == E_INVALIDARG,
          "malformed callback data is rejected");

    IStream *stream = NULL;
    hr = CreateStreamOnHGlobal(NULL, TRUE, &stream);
    check(hr == S_OK && stream, "create real stream destination");
    if (stream) {
        VARIANT dest;
        VariantInit(&dest);
        dest.vt = VT_UNKNOWN;
        dest.punkVal = (IUnknown *)stream;
        BSTR utf8 = SysAllocString(L"UTF-8");
        check(utf8 && v->put_output(w, dest) == S_OK && v->put_encoding(w, utf8) == S_OK &&
              s->startDocument(c) == S_OK && s->startElement(c, NULL, 0, L"e", 1, NULL, 0, NULL) == S_OK &&
              s->characters(c, L"\x4e2d", 1) == S_OK && v->flush(w) == S_OK &&
              s->endElement(c, NULL, 0, L"e", 1, NULL, 0) == S_OK && s->endDocument(c) == S_OK && v->flush(w) == S_OK,
              "flush UTF-8 stream in separate segments");
        SysFreeString(utf8);
        static const BYTE expected[] = "\xef\xbb\xbf<e>\xe4\xb8\xad</e>";
        check(matching_bytes(stream, expected, sizeof(expected) - 1), "UTF-8 stream has one BOM, proper text and no replay");
        dest.vt = VT_EMPTY;
        check(v->put_output(w, dest) == S_OK && text_output(w, L""), "reset destination to an empty BSTR");
        stream->lpVtbl->Release(stream);
    }

    ShortStream short_stream;
    short_stream.lpVtbl = &short_vtbl;
    short_stream.writes = 0;
    VARIANT dest;
    VariantInit(&dest);
    dest.vt = VT_UNKNOWN;
    dest.punkVal = (IUnknown *)&short_stream;
    check(v->put_output(w, dest) == S_OK && v->put_byteOrderMark(w, VARIANT_FALSE) == S_OK &&
          s->characters(c, L"test", 4) == S_OK && v->flush(w) == STG_E_WRITEFAULT &&
          v->flush(w) == STG_E_WRITEFAULT && short_stream.writes == 1, "short write is reported without replay");
    x->Release(l); l = NULL;
    s->Release(c); c = NULL;
    v->Release(w); w = NULL; /* The short stream lives until all writer references are gone. */
done:
    if (l) l->lpVtbl->Release(l);
    if (c) c->lpVtbl->Release(c);
    if (w) w->lpVtbl->Release(w);
    CoUninitialize();
    out(failures ? "MSXML6 WRITER REGRESSION FAIL\r\n" : "MSXML6 WRITER REGRESSION PASS\r\n");
    ExitProcess(failures != 0);
}
