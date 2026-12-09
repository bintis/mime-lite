/* Native Windows.Storage.Streams.Buffer. The byte storage lives as long as its
 * COM owner. */
#include "combase_private.h"
#include <mime/winrt_object.h>
static const IID buffer_iid = {
    0x905a0fe0, 0xbc53, 0x11df, {0x8c, 0x49, 0, 0x1e, 0x4f, 0xc6, 0x86, 0xda}};
static const IID access_iid = {
    0x905a0fef, 0xbc53, 0x11df, {0x8c, 0x49, 0, 0x1e, 0x4f, 0xc6, 0x86, 0xda}};
static const IID factory_iid = {
    0x71af914d,
    0xc10f,
    0x484b,
    {0xbc, 0x50, 0x14, 0xbc, 0x62, 0x3b, 0x3a, 0x27}};
const WCHAR CbBufferClass[] = L"Windows.Storage.Streams.Buffer";
typedef struct BUFFER {
  WRT_OBJECT Base;
  UINT32 Capacity;
  volatile LONG Length;
  BYTE Bytes[];
} BUFFER;
static BUFFER *of(void *p) { return (BUFFER *)((WRT_IFACE *)p)->Owner; }
static void destroy(WRT_OBJECT *p) { CbFree(p); }
static HRESULT STDMETHODCALLTYPE query(void *p, REFIID i, void **o) {
  return WrtQuery(p, i, o);
}
static ULONG STDMETHODCALLTYPE add(void *p) { return WrtAddRef(p); }
static ULONG STDMETHODCALLTYPE release(void *p) { return WrtRelease(p); }
static HRESULT STDMETHODCALLTYPE iids(void *p, ULONG *n, IID **o) {
  return WrtGetIids(p, n, o);
}
static HRESULT STDMETHODCALLTYPE name(void *p, HSTRING *o) {
  return WrtGetRuntimeClassName(p, o);
}
static HRESULT STDMETHODCALLTYPE trust(void *p, TrustLevel *o) {
  return WrtGetTrustLevel(p, o);
}
#define BASE query, add, release, iids, name, trust
static HRESULT STDMETHODCALLTYPE capacity(void *p, UINT32 *o) {
  if (!o)
    return E_POINTER;
  *o = of(p)->Capacity;
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE length(void *p, UINT32 *o) {
  if (!o)
    return E_POINTER;
  *o = (UINT32)InterlockedCompareExchange(&of(p)->Length, 0, 0);
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE set_length(void *p, UINT32 n) {
  if (n > of(p)->Capacity)
    return E_INVALIDARG;
  InterlockedExchange(&of(p)->Length, (LONG)n);
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE bytes(void *p, BYTE **o) {
  if (!o)
    return E_POINTER;
  *o = of(p)->Bytes;
  return S_OK;
}
static const void *const buffer_vt[] = {BASE, capacity, length, set_length};
static const void *const access_vt[] = {query, add, release, bytes};
static const WRT_CLASS buffer_class = {
    CbBufferClass, 2, {&buffer_iid, &access_iid}, 2, destroy};
static HRESULT STDMETHODCALLTYPE create(void *p, UINT32 cap, void **o) {
  if (!o)
    return E_POINTER;
  *o = nullptr;
  if ((SIZE_T)cap > SIZE_MAX - sizeof(BUFFER))
    return E_OUTOFMEMORY;
  BUFFER *b =
      HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*b) + (SIZE_T)cap);
  if (!b)
    return E_OUTOFMEMORY;
  const void *v[] = {buffer_vt, access_vt};
  WrtInit(&b->Base, &buffer_class, v);
  b->Capacity = cap;
  *o = &b->Base.Ifaces[0];
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE activate(void *p, IInspectable **o) {
  if (!o)
    return E_POINTER;
  *o = nullptr;
  return E_NOTIMPL;
}
static const void *const factory_vt[] = {BASE, create};
static const void *const activation_vt[] = {BASE, activate};
static const WRT_CLASS factory_class = {
    nullptr, 2, {&IID_IActivationFactory, &factory_iid}, 0, destroy};
HRESULT CbBufferFactory(REFIID riid, void **out) {
  if (!out)
    return E_POINTER;
  *out = nullptr;
  WRT_OBJECT *b = CbAlloc(sizeof(*b));
  if (!b)
    return E_OUTOFMEMORY;
  const void *v[] = {activation_vt, factory_vt};
  WrtInit(b, &factory_class, v);
  HRESULT h = WrtQuery(&b->Ifaces[0], riid, out);
  WrtRelease(&b->Ifaces[0]);
  return h;
}
