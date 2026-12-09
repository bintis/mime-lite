/* The text XML subset of Windows Web Services, backed by XmlLite. */
#include "webservices.h"
#include <limits.h>

DECLSPEC_IMPORT HRESULT WINAPI CreateXmlReader(REFIID iid, void **object, void *allocator);
DECLSPEC_IMPORT HRESULT WINAPI CreateXmlReaderInputWithEncodingCodePage(IUnknown *stream, void *allocator,
    UINT code_page, BOOL hint, const WCHAR *base_uri, IUnknown **input);
DECLSPEC_IMPORT HRESULT WINAPI CreateXmlWriter(REFIID iid, void **object, void *allocator);
DECLSPEC_IMPORT IStream *WINAPI SHCreateMemStream(const BYTE *data, UINT size);

typedef struct {
    ULONG depth, attributes;
    BOOL fragment;
} WS_READER_SETTINGS;

typedef struct {
    IXmlReader *xml;
    WS_READER_SETTINGS defaults, settings;
    XmlNodeType node;
    BOOL initialized, faulted;
} WS_READER;

static HRESULT settings_apply(WS_READER_SETTINGS *settings, const WS_PROPERTY *properties, ULONG count)
{
    if (!properties && count)
        return E_INVALIDARG;
    for (ULONG i = 0; i < count; i++) {
        const WS_PROPERTY *property = properties + i;
        if (!property->value || property->size != sizeof(ULONG))
            return E_INVALIDARG;
        ULONG value = *(const ULONG *)property->value;
        switch (property->id) {
        case WS_READER_MAX_DEPTH:
            settings->depth = value;
            break;
        case WS_READER_ALLOW_FRAGMENT:
            settings->fragment = value != 0;
            break;
        case WS_READER_MAX_ATTRIBUTES:
            settings->attributes = value;
            break;
        default:
            return WS_E_NOT_SUPPORTED;
        }
    }
    return S_OK;
}

static HRESULT reader_error(WS_READER *reader, void *error, HRESULT result)
{
    if (reader && FAILED(result))
        reader->faulted = TRUE;
    return WsErrorResult(error, result);
}

static HRESULT reader_ready(const WS_READER *reader)
{
    if (!reader)
        return E_INVALIDARG;
    if (reader->faulted)
        return WS_E_OBJECT_FAULTED;
    return reader->initialized ? S_OK : WS_E_INVALID_OPERATION;
}

DECLSPEC_EXPORT HRESULT WINAPI WsCreateReader(const WS_PROPERTY *properties, ULONG count, WS_READER **out, void *error)
{
    if (!out)
        return WsErrorResult(error, E_INVALIDARG);
    *out = nullptr;
    WS_READER_SETTINGS settings = {32, 128, FALSE};
    HRESULT hr = settings_apply(&settings, properties, count);
    if (FAILED(hr))
        return WsErrorResult(error, hr);
    WS_READER *reader = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*reader));
    if (!reader)
        return WsErrorResult(error, E_OUTOFMEMORY);
    hr = CreateXmlReader(&IID_IXmlReader, (void **)&reader->xml, nullptr);
    if (FAILED(hr)) {
        HeapFree(GetProcessHeap(), 0, reader);
        return WsErrorResult(error, hr);
    }
    reader->defaults = settings;
    *out = reader;
    return S_OK;
}

DECLSPEC_EXPORT void WINAPI WsFreeReader(WS_READER *reader)
{
    if (reader) {
        reader->xml->lpVtbl->Release(reader->xml);
        HeapFree(GetProcessHeap(), 0, reader);
    }
}

DECLSPEC_EXPORT HRESULT WINAPI WsSetInput(WS_READER *reader, const WS_TEXT_ENCODING *encoding,
    const WS_BUFFER_INPUT *input, const WS_PROPERTY *properties, ULONG count, void *error)
{
    if (!reader || !encoding || !input)
        return reader_error(reader, error, E_INVALIDARG);
    if (encoding->type != WS_ENCODING_TEXT || input->type != WS_INPUT_BUFFER)
        return reader_error(reader, error, WS_E_NOT_SUPPORTED);
    if (encoding->charset > WS_CHARSET_UTF16BE || (!input->bytes && input->size))
        return reader_error(reader, error, E_INVALIDARG);
    WS_READER_SETTINGS settings = reader->defaults;
    HRESULT hr = settings_apply(&settings, properties, count);
    if (FAILED(hr))
        return reader_error(reader, error, hr);

    IXmlReader *xml = reader->xml;
    IStream *stream = SHCreateMemStream(input->bytes, input->size);
    if (!stream)
        return reader_error(reader, error, E_OUTOFMEMORY);
    IUnknown *encoded = nullptr;
    if (encoding->charset != WS_CHARSET_AUTO) {
        const UINT code_pages[] = {0, CP_UTF8, 1200, 1201};
        hr = CreateXmlReaderInputWithEncodingCodePage((IUnknown *)stream, nullptr,
                                                      code_pages[encoding->charset], FALSE, nullptr, &encoded);
    }
    if (SUCCEEDED(hr))
        hr = xml->lpVtbl->SetProperty(xml, XmlReaderProperty_MaxElementDepth, settings.depth);
    if (SUCCEEDED(hr))
        hr = xml->lpVtbl->SetProperty(xml, XmlReaderProperty_ConformanceLevel,
                                     settings.fragment ? XmlConformanceLevel_Fragment : XmlConformanceLevel_Document);
    if (SUCCEEDED(hr))
        hr = xml->lpVtbl->SetInput(xml, encoded ? encoded : (IUnknown *)stream);
    if (encoded)
        encoded->lpVtbl->Release(encoded);
    stream->lpVtbl->Release(stream);
    if (FAILED(hr))
        return reader_error(reader, error, hr == E_OUTOFMEMORY ? hr : WS_E_INVALID_FORMAT);
    reader->settings = settings;
    reader->node = XmlNodeType_None;
    reader->initialized = TRUE;
    reader->faulted = FALSE;
    return S_OK;
}

DECLSPEC_EXPORT HRESULT WINAPI WsFillReader(WS_READER *reader, ULONG minimum, const void *async, void *error)
{
    /* For buffer input all bytes are already available to the parser. */
    return reader_error(reader, error, reader_ready(reader));
}

static HRESULT next_node(WS_READER *reader)
{
    IXmlReader *xml = reader->xml;
    HRESULT hr = xml->lpVtbl->Read(xml, &reader->node);
    if (FAILED(hr)) {
        if (hr == SC_E_MAXELEMENTDEPTH)
            return WS_E_QUOTA_EXCEEDED;
        return hr == E_OUTOFMEMORY ? hr : WS_E_INVALID_FORMAT;
    }
    if (hr == S_FALSE)
        reader->node = XmlNodeType_None;
    if (reader->node == XmlNodeType_Element) {
        UINT count;
        hr = xml->lpVtbl->GetAttributeCount(xml, &count);
        if (FAILED(hr))
            return hr;
        if (count > reader->settings.attributes)
            return WS_E_QUOTA_EXCEEDED;
    }
    return S_OK;
}

static HRESULT skip_markup(WS_READER *reader)
{
    while (reader->node == XmlNodeType_Whitespace || reader->node == XmlNodeType_Comment ||
           reader->node == XmlNodeType_ProcessingInstruction || reader->node == XmlNodeType_XmlDeclaration) {
        HRESULT hr = next_node(reader);
        if (FAILED(hr))
            return hr;
    }
    return S_OK;
}

static BOOL xml_string_equal(const WS_XML_STRING *expected, const WCHAR *value, UINT length)
{
    if (!expected)
        return TRUE;
    if (!expected->length || !length)
        return expected->length == length;
    if (!expected->bytes || expected->length > INT_MAX)
        return FALSE;
    UINT i = 0;
    while (i < length && i < expected->length && expected->bytes[i] < 0x80 && value[i] < 0x80) {
        if (expected->bytes[i] != value[i])
            return FALSE;
        i++;
    }
    if (i == length || i == expected->length)
        return i == length && i == expected->length;
    if (length - i > INT_MAX / (int)sizeof(WCHAR))
        return FALSE;
    UINT rest = length - i;
    WCHAR *converted = HeapAlloc(GetProcessHeap(), 0, rest * sizeof(WCHAR));
    if (!converted)
        return FALSE;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)expected->bytes + i,
                                 expected->length - i, converted, rest);
    BOOL matches = n == (int)rest && !memcmp(converted, value + i, rest * sizeof(WCHAR));
    HeapFree(GetProcessHeap(), 0, converted);
    return matches;
}

static BOOL node_matches(WS_READER *reader, const WS_XML_STRING *name, const WS_XML_STRING *ns)
{
    IXmlReader *xml = reader->xml;
    const WCHAR *text;
    UINT length;
    return SUCCEEDED(xml->lpVtbl->GetLocalName(xml, &text, &length)) && xml_string_equal(name, text, length) &&
           SUCCEEDED(xml->lpVtbl->GetNamespaceUri(xml, &text, &length)) && xml_string_equal(ns, text, length);
}

DECLSPEC_EXPORT HRESULT WINAPI WsReadToStartElement(WS_READER *reader, const WS_XML_STRING *name,
    const WS_XML_STRING *ns, BOOL *found, void *error)
{
    HRESULT hr = reader_ready(reader);
    if (SUCCEEDED(hr) && reader->node == XmlNodeType_None && !reader->xml->lpVtbl->IsEOF(reader->xml))
        hr = next_node(reader);
    if (SUCCEEDED(hr))
        hr = skip_markup(reader);
    if (FAILED(hr))
        return reader_error(reader, error, hr);
    BOOL match = reader->node == XmlNodeType_Element && node_matches(reader, name, ns);
    if (found) {
        *found = match;
        return S_OK;
    }
    return match ? S_OK : reader_error(reader, error, WS_E_INVALID_FORMAT);
}

DECLSPEC_EXPORT HRESULT WINAPI WsReadStartElement(WS_READER *reader, void *error)
{
    HRESULT hr = WsReadToStartElement(reader, nullptr, nullptr, nullptr, error);
    if (SUCCEEDED(hr))
        hr = next_node(reader);
    if (SUCCEEDED(hr))
        hr = skip_markup(reader);
    return reader_error(reader, error, hr);
}

DECLSPEC_EXPORT HRESULT WINAPI WsCreateWriter(const WS_PROPERTY *properties, ULONG count, IXmlWriter **out, void *error)
{
    if (!out || (!properties && count))
        return WsErrorResult(error, E_INVALIDARG);
    *out = nullptr;
    if (count)
        return WsErrorResult(error, WS_E_NOT_SUPPORTED);
    return WsErrorResult(error, CreateXmlWriter(&IID_IXmlWriter, (void **)out, nullptr));
}

DECLSPEC_EXPORT void WINAPI WsFreeWriter(IXmlWriter *writer)
{
    if (writer)
        writer->lpVtbl->Release(writer);
}

static SIZE_T type_size(ULONG type, const void *description)
{
    switch (type) {
    case WS_BOOL_TYPE:
    case WS_UINT32_TYPE:
        return sizeof(ULONG);
    case WS_WSZ_TYPE:
        return sizeof(WCHAR *);
    case WS_STRING_TYPE:
        return sizeof(WS_STRING);
    case WS_STRUCT_TYPE:
        return description ? ((const WS_STRUCT_DESCRIPTION *)description)->size : 0;
    default:
        return 0;
    }
}

static BOOL is_space(WCHAR c)
{
    return c == ' ' || c == '\r' || c == '\n' || c == '\t';
}

static HRESULT read_scalar(ULONG type, const WCHAR *text, UINT length, WS_HEAP *heap, void *value)
{
    if (type == WS_WSZ_TYPE || type == WS_STRING_TYPE) {
        if (length >= (UINT)-1 / sizeof(WCHAR))
            return WS_E_QUOTA_EXCEEDED;
        WCHAR *copy = WsHeapAllocate(heap, ((SIZE_T)length + 1) * sizeof(WCHAR));
        if (!copy)
            return heap ? WS_E_QUOTA_EXCEEDED : E_INVALIDARG;
        if (length)
            memcpy(copy, text, length * sizeof(WCHAR));
        if (type == WS_WSZ_TYPE)
            *(WCHAR **)value = copy;
        else
            *(WS_STRING *)value = (WS_STRING){length, copy};
        return S_OK;
    }

    while (length && is_space(*text)) {
        text++;
        length--;
    }
    while (length && is_space(text[length - 1]))
        length--;
    if (type == WS_BOOL_TYPE) {
        if ((length == 4 && !memcmp(text, L"true", 4 * sizeof(WCHAR))) || (length == 1 && text[0] == '1'))
            *(BOOL *)value = TRUE;
        else if ((length == 5 && !memcmp(text, L"false", 5 * sizeof(WCHAR))) || (length == 1 && text[0] == '0'))
            *(BOOL *)value = FALSE;
        else
            return WS_E_INVALID_FORMAT;
        return S_OK;
    }
    if (type != WS_UINT32_TYPE)
        return WS_E_NOT_SUPPORTED;
    if (length && *text == '+') {
        text++;
        length--;
    }
    if (!length)
        return WS_E_INVALID_FORMAT;
    ULONG result = 0;
    for (UINT i = 0; i < length; i++) {
        UINT digit = text[i] - '0';
        if (digit > 9)
            return WS_E_INVALID_FORMAT;
        if (result > (0xffffffffU - digit) / 10)
            return WS_E_NUMERIC_OVERFLOW;
        result = result * 10 + digit;
    }
    *(ULONG *)value = result;
    return S_OK;
}

static HRESULT read_text(WS_READER *reader, ULONG type, WS_HEAP *heap, void *value)
{
    WCHAR *text = nullptr;
    SIZE_T length = 0, capacity = 0;
    HRESULT hr = S_OK;
    IXmlReader *xml = reader->xml;
    while (reader->node == XmlNodeType_Text || reader->node == XmlNodeType_Whitespace ||
           reader->node == XmlNodeType_CDATA || reader->node == XmlNodeType_Comment ||
           reader->node == XmlNodeType_ProcessingInstruction) {
        if (reader->node != XmlNodeType_Comment && reader->node != XmlNodeType_ProcessingInstruction) {
            const WCHAR *part;
            UINT count;
            hr = xml->lpVtbl->GetValue(xml, &part, &count);
            if (FAILED(hr))
                break;
            if (count > (SIZE_T)-1 / sizeof(WCHAR) - length) {
                hr = WS_E_QUOTA_EXCEEDED;
                break;
            }
            SIZE_T needed = length + count;
            if (needed > capacity) {
                SIZE_T limit = (SIZE_T)-1 / sizeof(WCHAR);
                SIZE_T grown = capacity <= limit / 2 ? capacity * 2 : limit;
                SIZE_T bytes = max(needed, grown) * sizeof(WCHAR);
                WCHAR *expanded = text ? HeapReAlloc(GetProcessHeap(), 0, text, bytes) :
                                         HeapAlloc(GetProcessHeap(), 0, bytes);
                if (!expanded) {
                    hr = E_OUTOFMEMORY;
                    break;
                }
                text = expanded;
                capacity = bytes / sizeof(WCHAR);
            }
            if (count) {
                memcpy(text + length, part, count * sizeof(WCHAR));
                length = needed;
            }
        }
        hr = next_node(reader);
        if (FAILED(hr))
            break;
    }
    if (SUCCEEDED(hr))
        hr = read_scalar(type, text, length, heap, value);
    if (text)
        HeapFree(GetProcessHeap(), 0, text);
    return hr;
}

static BOOL contains(ULONG size, ULONG offset, SIZE_T member_size)
{
    return offset <= size && member_size <= size - offset;
}

static HRESULT default_field(const WS_FIELD_DESCRIPTION *field, void *out, SIZE_T size)
{
    if (field->default_value) {
        if (!field->default_value->value || field->default_value->size != size)
            return E_INVALIDARG;
        memcpy(out, field->default_value->value, size);
        return S_OK;
    }
    return field->options & WS_FIELD_OPTIONAL ? S_OK : WS_E_INVALID_FORMAT;
}

static HRESULT read_attributes(WS_READER *reader, const WS_STRUCT_DESCRIPTION *desc, WS_HEAP *heap, BYTE *out)
{
    IXmlReader *xml = reader->xml;
    ULONG matched = 0;
    for (ULONG i = 0; i < desc->count; i++) {
        const WS_FIELD_DESCRIPTION *field = desc->fields[i];
        if (!field)
            return E_INVALIDARG;
        if (field->mapping != WS_ATTRIBUTE_FIELD_MAPPING)
            continue;
        SIZE_T size = type_size(field->type, field->description);
        if (!size || !contains(desc->size, field->offset, size) || field->options & ~WS_FIELD_OPTIONAL)
            return WS_E_NOT_SUPPORTED;
        HRESULT hr = xml->lpVtbl->MoveToFirstAttribute(xml);
        while (hr == S_OK && !node_matches(reader, field->name, field->ns))
            hr = xml->lpVtbl->MoveToNextAttribute(xml);
        if (hr == S_OK) {
            const WCHAR *value;
            UINT length;
            matched++;
            hr = xml->lpVtbl->GetValue(xml, &value, &length);
            if (SUCCEEDED(hr))
                hr = read_scalar(field->type, value, length, heap, out + field->offset);
        } else if (hr == S_FALSE) {
            hr = default_field(field, out + field->offset, size);
        }
        xml->lpVtbl->MoveToElement(xml);
        if (FAILED(hr))
            return hr;
    }
    if (desc->options & WS_STRUCT_IGNORE_UNHANDLED_ATTRIBUTES)
        return S_OK;
    ULONG actual = 0;
    HRESULT hr = xml->lpVtbl->MoveToFirstAttribute(xml);
    while (hr == S_OK) {
        const WCHAR *uri;
        hr = xml->lpVtbl->GetNamespaceUri(xml, &uri, nullptr);
        if (FAILED(hr))
            break;
        if (wcscmp(uri, L"http://www.w3.org/2000/xmlns/"))
            actual++;
        hr = xml->lpVtbl->MoveToNextAttribute(xml);
    }
    xml->lpVtbl->MoveToElement(xml);
    if (FAILED(hr))
        return hr;
    return actual == matched ? S_OK : WS_E_INVALID_FORMAT;
}

static HRESULT read_element(WS_READER *reader, ULONG type, const void *description, WS_HEAP *heap,
                            void *out, ULONG depth);

static HRESULT read_array(WS_READER *reader, const WS_FIELD_DESCRIPTION *field, WS_HEAP *heap, void **out,
                          ULONG *out_count, ULONG depth)
{
    SIZE_T item_size = type_size(field->type, field->description);
    if (!item_size || !field->item_name || field->options & ~WS_FIELD_OPTIONAL)
        return WS_E_NOT_SUPPORTED;
    BOOL wrapped = field->name != nullptr;
    BOOL wrapper_present = wrapped && reader->node == XmlNodeType_Element &&
                           node_matches(reader, field->name, field->ns);
    BOOL empty = wrapper_present && reader->xml->lpVtbl->IsEmptyElement(reader->xml);
    ULONG minimum = field->item_range ? field->item_range->minimum : 0;
    ULONG maximum = field->item_range ? field->item_range->maximum : ULONG_MAX;
    ULONG used = 0, capacity = 0;
    BYTE *items = nullptr;
    HRESULT hr = S_OK;
    if (wrapper_present && !empty)
        hr = next_node(reader);
    if (SUCCEEDED(hr) && (!wrapped || (wrapper_present && !empty)))
        hr = skip_markup(reader);
    while (SUCCEEDED(hr) && (!wrapped || (wrapper_present && !empty)) && reader->node == XmlNodeType_Element &&
           node_matches(reader, field->item_name, field->item_ns)) {
        if (used == maximum || !heap || used >= (heap->maximum - heap->used) / item_size) {
            hr = WS_E_QUOTA_EXCEEDED;
            break;
        }
        if (used == capacity) {
            ULONG limit = min(maximum, (heap->maximum - heap->used) / item_size);
            ULONG grown = capacity > limit / 2 ? limit : max(capacity * 2, min(4U, limit));
            SIZE_T bytes = grown * item_size;
            BYTE *expanded = items ? HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, items, bytes) :
                                     HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes);
            if (!expanded) {
                hr = E_OUTOFMEMORY;
                break;
            }
            items = expanded;
            capacity = grown;
        }
        hr = read_element(reader, field->type, field->description, heap, items + used * item_size, depth + 1);
        if (SUCCEEDED(hr)) {
            used++;
            hr = skip_markup(reader);
        }
    }
    if (SUCCEEDED(hr) && used < minimum)
        hr = WS_E_INVALID_FORMAT;
    if (SUCCEEDED(hr) && wrapper_present)
        hr = empty || reader->node == XmlNodeType_EndElement ? next_node(reader) : WS_E_INVALID_FORMAT;
    if (SUCCEEDED(hr) && used) {
        *out = WsHeapAllocate(heap, used * item_size);
        if (*out)
            memcpy(*out, items, used * item_size);
        else
            hr = WS_E_QUOTA_EXCEEDED;
    }
    if (SUCCEEDED(hr))
        *out_count = used;
    if (items)
        HeapFree(GetProcessHeap(), 0, items);
    return hr;
}

static HRESULT read_fields(WS_READER *reader, const WS_STRUCT_DESCRIPTION *desc, WS_HEAP *heap, BYTE *out,
                           BOOL empty, ULONG depth)
{
    for (ULONG i = 0; i < desc->count; i++) {
        const WS_FIELD_DESCRIPTION *field = desc->fields[i];
        if (!field)
            return E_INVALIDARG;
        HRESULT hr;
        switch (field->mapping) {
        case WS_ATTRIBUTE_FIELD_MAPPING:
        case WS_NO_FIELD_MAPPING:
            continue;
        case WS_REPEATING_ELEMENT_FIELD_MAPPING:
            if (!contains(desc->size, field->offset, sizeof(void *)) ||
                !contains(desc->size, field->count_offset, sizeof(ULONG)))
                return E_INVALIDARG;
            if (empty) {
                if (field->item_range && field->item_range->minimum)
                    return WS_E_INVALID_FORMAT;
                continue;
            }
            hr = skip_markup(reader);
            if (SUCCEEDED(hr))
                hr = read_array(reader, field, heap, (void **)(out + field->offset),
                                (ULONG *)(out + field->count_offset), depth);
            break;
        case WS_ELEMENT_FIELD_MAPPING:
        case WS_TEXT_FIELD_MAPPING: {
            SIZE_T size = type_size(field->type, field->description);
            BOOL pointer = field->options & WS_FIELD_POINTER;
            SIZE_T field_size = pointer ? sizeof(void *) : size;
            if (!size || !contains(desc->size, field->offset, field_size) ||
                field->options & ~(WS_FIELD_POINTER | WS_FIELD_OPTIONAL))
                return WS_E_NOT_SUPPORTED;
            BYTE *slot = out + field->offset;
            if (field->mapping == WS_TEXT_FIELD_MAPPING) {
                if (pointer)
                    return WS_E_NOT_SUPPORTED;
                hr = empty ? read_scalar(field->type, nullptr, 0, heap, slot) :
                             read_text(reader, field->type, heap, slot);
                break;
            }
            hr = empty ? S_OK : skip_markup(reader);
            if (FAILED(hr))
                return hr;
            if (empty || reader->node != XmlNodeType_Element || !node_matches(reader, field->name, field->ns)) {
                hr = default_field(field, slot, field_size);
                break;
            }
            void *target = pointer ? WsHeapAllocate(heap, size) : slot;
            if (!target)
                return WS_E_QUOTA_EXCEEDED;
            hr = read_element(reader, field->type, field->description, heap, target, depth + 1);
            if (SUCCEEDED(hr) && pointer)
                *(void **)slot = target;
            break;
        }
        default:
            return WS_E_NOT_SUPPORTED;
        }
        if (FAILED(hr))
            return hr;
    }
    return S_OK;
}

static BOOL valid_struct(const WS_STRUCT_DESCRIPTION *desc)
{
    return desc && desc->size && (!desc->count || desc->fields) && !desc->parent && !desc->subtype_count &&
           desc->alignment <= 8 && !(desc->options & ~WS_STRUCT_IGNORE_UNHANDLED_ATTRIBUTES);
}

static HRESULT read_element(WS_READER *reader, ULONG type, const void *description, WS_HEAP *heap,
                            void *out, ULONG depth)
{
    if (depth >= 256)
        return WS_E_QUOTA_EXCEEDED;
    IXmlReader *xml = reader->xml;
    BOOL empty = xml->lpVtbl->IsEmptyElement(xml);
    HRESULT hr = S_OK;
    if (type == WS_STRUCT_TYPE) {
        const WS_STRUCT_DESCRIPTION *desc = description;
        if (!valid_struct(desc))
            return WS_E_NOT_SUPPORTED;
        hr = read_attributes(reader, desc, heap, out);
        if (SUCCEEDED(hr) && !empty)
            hr = next_node(reader);
        if (SUCCEEDED(hr))
            hr = read_fields(reader, desc, heap, out, empty, depth);
    } else if (empty) {
        hr = read_scalar(type, nullptr, 0, heap, out);
    } else {
        hr = next_node(reader);
        if (SUCCEEDED(hr))
            hr = read_text(reader, type, heap, out);
    }
    if (FAILED(hr))
        return hr;
    if (!empty) {
        hr = skip_markup(reader);
        if (FAILED(hr))
            return hr;
        if (reader->node != XmlNodeType_EndElement)
            return WS_E_INVALID_FORMAT;
    }
    return next_node(reader);
}

DECLSPEC_EXPORT HRESULT WINAPI WsReadType(WS_READER *reader, ULONG mapping, ULONG type, const void *description,
    ULONG option, WS_HEAP *heap, void *value, ULONG size, void *error)
{
    HRESULT hr = reader_ready(reader);
    if (FAILED(hr))
        return reader_error(reader, error, hr);
    BOOL pointer = option == WS_READ_REQUIRED_POINTER || option == WS_READ_OPTIONAL_POINTER;
    if ((option != WS_READ_REQUIRED_VALUE && !pointer) || !value || ((pointer || heap) && !WsHeapIsValid(heap)))
        return reader_error(reader, error, E_INVALIDARG);
    SIZE_T bytes = type_size(type, description);
    if (!bytes || size != (pointer ? sizeof(void *) : bytes))
        return reader_error(reader, error, E_INVALIDARG);
    if (mapping != WS_ELEMENT_TYPE_MAPPING && mapping != WS_ELEMENT_CONTENT_TYPE_MAPPING)
        return reader_error(reader, error, WS_E_NOT_SUPPORTED);
    if (mapping == WS_ELEMENT_TYPE_MAPPING) {
        BOOL found;
        hr = WsReadToStartElement(reader, nullptr, nullptr, &found, error);
        if (FAILED(hr))
            return hr;
        if (!found) {
            if (option == WS_READ_OPTIONAL_POINTER) {
                *(void **)value = nullptr;
                return S_OK;
            }
            return reader_error(reader, error, WS_E_INVALID_FORMAT);
        }
    }

    WS_HEAP_BLOCK *checkpoint = heap ? heap->blocks : nullptr;
    void *out = pointer ? WsHeapAllocate(heap, bytes) : HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, bytes);
    if (!out)
        return reader_error(reader, error, pointer ? WS_E_QUOTA_EXCEEDED : E_OUTOFMEMORY);
    if (mapping == WS_ELEMENT_TYPE_MAPPING) {
        hr = read_element(reader, type, description, heap, out, 0);
    } else if (type == WS_STRUCT_TYPE) {
        const WS_STRUCT_DESCRIPTION *desc = description;
        hr = valid_struct(desc) ? read_fields(reader, desc, heap, out, FALSE, 0) : WS_E_NOT_SUPPORTED;
        if (SUCCEEDED(hr))
            hr = skip_markup(reader);
        if (SUCCEEDED(hr) && reader->node != XmlNodeType_EndElement && reader->node != XmlNodeType_None)
            hr = WS_E_INVALID_FORMAT;
    } else {
        hr = read_text(reader, type, heap, out);
    }
    if (FAILED(hr))
        WsHeapRollback(heap, checkpoint);
    else if (pointer)
        *(void **)value = out;
    else
        memcpy(value, out, bytes);
    if (!pointer)
        HeapFree(GetProcessHeap(), 0, out);
    return reader_error(reader, error, hr);
}
