/* Native MSXML writer and SAX callback interfaces. */
#ifndef MIME_WIN32_MSXML_WRITER_H
#define MIME_WIN32_MSXML_WRITER_H

#include <mime/win32/msxml.h>

MIME_DEFINE_GUID(IID_IMXWriter, 0x4d7ff4ba, 0x1565, 0x4ea8, 0x94, 0xe1, 0x6e, 0x72, 0x4a, 0x46, 0xf9, 0x8d);
MIME_DEFINE_GUID(CLSID_MXXMLWriter60, 0x88d96a0f, 0xf192, 0x11d4, 0xa6, 0x5f, 0x00, 0x40, 0x96, 0x32, 0x51, 0xe5);

typedef struct IMXWriter IMXWriter;
#define IMXWriter_METHODS(T) \
    IDispatch_METHODS(T) \
    HRESULT (STDMETHODCALLTYPE *put_output)(T *, VARIANT); \
    HRESULT (STDMETHODCALLTYPE *get_output)(T *, VARIANT *); \
    HRESULT (STDMETHODCALLTYPE *put_encoding)(T *, BSTR); \
    HRESULT (STDMETHODCALLTYPE *get_encoding)(T *, BSTR *); \
    HRESULT (STDMETHODCALLTYPE *put_byteOrderMark)(T *, VARIANT_BOOL); \
    HRESULT (STDMETHODCALLTYPE *get_byteOrderMark)(T *, VARIANT_BOOL *); \
    HRESULT (STDMETHODCALLTYPE *put_indent)(T *, VARIANT_BOOL); \
    HRESULT (STDMETHODCALLTYPE *get_indent)(T *, VARIANT_BOOL *); \
    HRESULT (STDMETHODCALLTYPE *put_standalone)(T *, VARIANT_BOOL); \
    HRESULT (STDMETHODCALLTYPE *get_standalone)(T *, VARIANT_BOOL *); \
    HRESULT (STDMETHODCALLTYPE *put_omitXMLDeclaration)(T *, VARIANT_BOOL); \
    HRESULT (STDMETHODCALLTYPE *get_omitXMLDeclaration)(T *, VARIANT_BOOL *); \
    HRESULT (STDMETHODCALLTYPE *put_version)(T *, BSTR); \
    HRESULT (STDMETHODCALLTYPE *get_version)(T *, BSTR *); \
    HRESULT (STDMETHODCALLTYPE *put_disableOutputEscaping)(T *, VARIANT_BOOL); \
    HRESULT (STDMETHODCALLTYPE *get_disableOutputEscaping)(T *, VARIANT_BOOL *); \
    HRESULT (STDMETHODCALLTYPE *flush)(T *);
MIME_COM_INTERFACE(IMXWriter)

typedef struct MimeSaxContentHandler MimeSaxContentHandler;
#define MimeSaxContentHandler_METHODS(T) \
    MIME_IUNKNOWN_METHODS(T) \
    HRESULT (STDMETHODCALLTYPE *putDocumentLocator)(T *, IUnknown *); \
    HRESULT (STDMETHODCALLTYPE *startDocument)(T *); \
    HRESULT (STDMETHODCALLTYPE *endDocument)(T *); \
    HRESULT (STDMETHODCALLTYPE *startPrefixMapping)(T *, const WCHAR *, int, const WCHAR *, int); \
    HRESULT (STDMETHODCALLTYPE *endPrefixMapping)(T *, const WCHAR *, int); \
    HRESULT (STDMETHODCALLTYPE *startElement)(T *, const WCHAR *, int, const WCHAR *, int, const WCHAR *, int, IUnknown *); \
    HRESULT (STDMETHODCALLTYPE *endElement)(T *, const WCHAR *, int, const WCHAR *, int, const WCHAR *, int); \
    HRESULT (STDMETHODCALLTYPE *characters)(T *, const WCHAR *, int); \
    HRESULT (STDMETHODCALLTYPE *ignorableWhitespace)(T *, const WCHAR *, int); \
    HRESULT (STDMETHODCALLTYPE *processingInstruction)(T *, const WCHAR *, int, const WCHAR *, int); \
    HRESULT (STDMETHODCALLTYPE *skippedEntity)(T *, const WCHAR *, int);
MIME_COM_INTERFACE(MimeSaxContentHandler)

typedef struct MimeSaxLexicalHandler MimeSaxLexicalHandler;
#define MimeSaxLexicalHandler_METHODS(T) \
    MIME_IUNKNOWN_METHODS(T) \
    HRESULT (STDMETHODCALLTYPE *startDTD)(T *, const WCHAR *, int, const WCHAR *, int, const WCHAR *, int); \
    HRESULT (STDMETHODCALLTYPE *endDTD)(T *); \
    HRESULT (STDMETHODCALLTYPE *startEntity)(T *, const WCHAR *, int); \
    HRESULT (STDMETHODCALLTYPE *endEntity)(T *, const WCHAR *, int); \
    HRESULT (STDMETHODCALLTYPE *startCDATA)(T *); \
    HRESULT (STDMETHODCALLTYPE *endCDATA)(T *); \
    HRESULT (STDMETHODCALLTYPE *comment)(T *, const WCHAR *, int);
MIME_COM_INTERFACE(MimeSaxLexicalHandler)
#endif
