#ifndef MIME_WEBSERVICES_H
#define MIME_WEBSERVICES_H

#include "../xmllite/xmllite.h"

#define WS_E_INVALID_FORMAT ((HRESULT)0x803D0000)
#define WS_E_OBJECT_FAULTED ((HRESULT)0x803D0001)
#define WS_E_NUMERIC_OVERFLOW ((HRESULT)0x803D0002)
#define WS_E_INVALID_OPERATION ((HRESULT)0x803D0003)
#define WS_E_QUOTA_EXCEEDED ((HRESULT)0x803D0008)
#define WS_E_NOT_SUPPORTED ((HRESULT)0x803D0017)

enum {
    WS_BOOL_TYPE = 0,
    WS_UINT32_TYPE = 7,
    WS_STRING_TYPE = 16,
    WS_WSZ_TYPE = 17,
    WS_STRUCT_TYPE = 26,
};
enum {
    WS_ATTRIBUTE_FIELD_MAPPING = 1, WS_ELEMENT_FIELD_MAPPING, WS_REPEATING_ELEMENT_FIELD_MAPPING,
    WS_TEXT_FIELD_MAPPING, WS_NO_FIELD_MAPPING,
};
enum { WS_FIELD_POINTER = 1, WS_FIELD_OPTIONAL = 2 };
enum { WS_STRUCT_IGNORE_UNHANDLED_ATTRIBUTES = 4 };
enum { WS_ELEMENT_TYPE_MAPPING = 1, WS_ELEMENT_CONTENT_TYPE_MAPPING = 3 };
enum { WS_READ_REQUIRED_VALUE = 1, WS_READ_REQUIRED_POINTER, WS_READ_OPTIONAL_POINTER };
enum { WS_ENCODING_TEXT = 1, WS_INPUT_BUFFER = 1 };
enum { WS_CHARSET_AUTO, WS_CHARSET_UTF8, WS_CHARSET_UTF16LE, WS_CHARSET_UTF16BE };
enum { WS_READER_MAX_DEPTH, WS_READER_ALLOW_FRAGMENT, WS_READER_MAX_ATTRIBUTES };

typedef struct {
    ULONG length;
    const BYTE *bytes;
    const void *dictionary;
    ULONG id;
} WS_XML_STRING;

typedef struct {
    ULONG length;
    WCHAR *chars;
} WS_STRING;

typedef struct {
    const void *value;
    ULONG size;
} WS_DEFAULT_VALUE;

typedef struct {
    ULONG minimum, maximum;
} WS_ITEM_RANGE;

typedef struct {
    ULONG mapping;
    const WS_XML_STRING *name, *ns;
    ULONG type;
    const void *description;
    ULONG offset, options;
    const WS_DEFAULT_VALUE *default_value;
    ULONG count_offset;
    const WS_XML_STRING *item_name, *item_ns;
    const WS_ITEM_RANGE *item_range;
} WS_FIELD_DESCRIPTION;

typedef struct {
    ULONG size, alignment;
    const WS_FIELD_DESCRIPTION *const *fields;
    ULONG count;
    const WS_XML_STRING *name, *ns;
    const void *parent, *subtypes;
    ULONG subtype_count, options;
} WS_STRUCT_DESCRIPTION;

typedef struct {
    ULONG id;
    const void *value;
    ULONG size;
} WS_PROPERTY;

typedef struct {
    ULONG type;
    ULONG charset;
} WS_TEXT_ENCODING;

typedef struct {
    ULONG type;
    const void *bytes;
    ULONG size;
} WS_BUFFER_INPUT;

typedef struct WS_HEAP_BLOCK WS_HEAP_BLOCK;

typedef struct {
    ULONG magic;
    SIZE_T maximum, used;
    WS_HEAP_BLOCK *blocks;
} WS_HEAP;

void *WsHeapAllocate(WS_HEAP *heap, SIZE_T size);
void WsHeapRollback(WS_HEAP *heap, WS_HEAP_BLOCK *checkpoint);
BOOL WsHeapIsValid(const WS_HEAP *heap);
HRESULT WsErrorResult(void *error, HRESULT result);

#endif
