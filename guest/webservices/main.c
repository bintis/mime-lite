/*
 * webservices.dll: error and heap objects, XML reader/writer, plus the legacy service-proxy entry points.
 */
#include <mime/win32/winbase.h>
#include <rtl.h>

#define WS_EXPORT DECLSPEC_EXPORT
#include "webservices.h"

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

typedef struct WS_ERROR_OBJECT {
    DWORD Magic;
    HRESULT result;
} WS_ERROR_OBJECT;

typedef WS_HEAP WS_HEAP_OBJECT;

struct __declspec(align(8)) WS_HEAP_BLOCK {
    WS_HEAP_BLOCK *next;
    SIZE_T size;
};

#define ERROR_MAGIC 0x52455357
#define HEAP_MAGIC 0x50485357

WS_EXPORT HRESULT WINAPI WsCreateError(const void *properties, ULONG count, void **error)
{
    if (!error)
        return E_INVALIDARG;
    *error = nullptr;
    if (count)
        return properties ? WS_E_NOT_SUPPORTED : E_INVALIDARG;
    WS_ERROR_OBJECT *object = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*object));
    if (!object)
        return E_OUTOFMEMORY;
    object->Magic = ERROR_MAGIC;
    *error = object;
    return S_OK;
}

WS_EXPORT HRESULT WINAPI WsResetError(void *error)
{
    WS_ERROR_OBJECT *object = error;
    if (!object || object->Magic != ERROR_MAGIC)
        return E_INVALIDARG;
    object->result = S_OK;
    return S_OK;
}

WS_EXPORT HRESULT WINAPI WsGetErrorProperty(void *error, DWORD id, void *value, ULONG size)
{
    WS_ERROR_OBJECT *object = error;
    if (!object || object->Magic != ERROR_MAGIC || !value)
        return E_INVALIDARG;
    switch (id) {
    case 0:
        if (size != sizeof(ULONG))
            return E_INVALIDARG;
        *(ULONG *)value = FAILED(object->result);
        return S_OK;
    case 1:
        if (size != sizeof(HRESULT))
            return E_INVALIDARG;
        *(HRESULT *)value = object->result;
        return S_OK;
    case 2:
        if (size != sizeof(LANGID))
            return E_INVALIDARG;
        *(LANGID *)value = MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
        return S_OK;
    default:
        return E_INVALIDARG;
    }
}

WS_EXPORT HRESULT WINAPI WsGetErrorString(void *error, ULONG index, void *text)
{
    WS_ERROR_OBJECT *object = error;
    if (!object || object->Magic != ERROR_MAGIC || !text || index || SUCCEEDED(object->result))
        return E_INVALIDARG;
    static WCHAR invalid_xml[] = L"The XML content does not match the expected format.";
    static WCHAR unsupported[] = L"The requested XML operation is unsupported.";
    static WCHAR other[] = L"The XML operation failed.";
    WCHAR *message = object->result == WS_E_INVALID_FORMAT ? invalid_xml :
                     object->result == WS_E_NOT_SUPPORTED ? unsupported : other;
    *(WS_STRING *)text = (WS_STRING){(ULONG)wcslen(message), message};
    return S_OK;
}

HRESULT WsErrorResult(void *error, HRESULT result)
{
    WS_ERROR_OBJECT *object = error;
    if (FAILED(result) && object && object->Magic == ERROR_MAGIC)
        object->result = result;
    return result;
}

WS_EXPORT void WINAPI WsFreeError(void *error)
{
    WS_ERROR_OBJECT *object = error;
    if (object && object->Magic == ERROR_MAGIC)
        HeapFree(GetProcessHeap(), 0, object);
}

BOOL WsHeapIsValid(const WS_HEAP *heap)
{
    return heap && heap->magic == HEAP_MAGIC;
}

void *WsHeapAllocate(WS_HEAP *heap, SIZE_T size)
{
    if (!WsHeapIsValid(heap) || size > heap->maximum - heap->used ||
        size > (SIZE_T)-1 - sizeof(WS_HEAP_BLOCK))
        return nullptr;
    WS_HEAP_BLOCK *block = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*block) + size);
    if (!block)
        return nullptr;
    block->next = heap->blocks;
    block->size = size;
    heap->blocks = block;
    heap->used += size;
    return block + 1;
}

void WsHeapRollback(WS_HEAP *heap, WS_HEAP_BLOCK *checkpoint)
{
    while (heap && heap->blocks != checkpoint) {
        WS_HEAP_BLOCK *block = heap->blocks;
        heap->blocks = block->next;
        heap->used -= block->size;
        HeapFree(GetProcessHeap(), 0, block);
    }
}

WS_EXPORT void WINAPI WsFreeHeap(void *heap)
{
    WS_HEAP *object = heap;
    if (WsHeapIsValid(object)) {
        WsHeapRollback(object, nullptr);
        HeapFree(GetProcessHeap(), 0, object);
    }
}

WS_EXPORT HRESULT WINAPI WsCreateHeap(SIZE_T maximum, SIZE_T trim, const void *properties, ULONG count, void **heap, void *error)
{
    if (!heap)
        return E_INVALIDARG;
    *heap = nullptr;
    if (!maximum || trim > maximum || (!properties && count))
        return WsErrorResult(error, E_INVALIDARG);
    if (count)
        return WsErrorResult(error, WS_E_NOT_SUPPORTED);
    WS_HEAP_OBJECT *object = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*object));
    if (!object)
        return E_OUTOFMEMORY;
    object->magic = HEAP_MAGIC;
    object->maximum = maximum;
    *heap = object;
    return S_OK;
}

WS_EXPORT HRESULT WINAPI WsResetHeap(void *heap, void *error)
{
    WS_HEAP *object = heap;
    if (!WsHeapIsValid(object))
        return WsErrorResult(error, E_INVALIDARG);
    WsHeapRollback(object, nullptr);
    return S_OK;
}

WS_EXPORT HRESULT WINAPI WsCreateServiceProxy(DWORD type, DWORD binding, const void *security, const void *properties,
                                              ULONG count, const void *channel_properties, ULONG channel_count, void **proxy,
                                              void *error)
{
    if (proxy)
        *proxy = nullptr;
    return WS_E_NOT_SUPPORTED;
}

WS_EXPORT HRESULT WINAPI WsOpenServiceProxy(void *proxy, const void *address, const void *context, void *error)
{
    return WS_E_NOT_SUPPORTED;
}

WS_EXPORT HRESULT WINAPI WsCall(void *proxy, const void *operation, const void **arguments, void *heap, const void *properties,
                                ULONG count, const void *context, void *error)
{
    return WS_E_NOT_SUPPORTED;
}

WS_EXPORT HRESULT WINAPI WsAddCustomHeader(void *message, const void *description, DWORD option, const void *value, ULONG size,
                                           ULONG attributes, void *error)
{
    return WS_E_NOT_SUPPORTED;
}
