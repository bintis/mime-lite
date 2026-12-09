/* General object-valued PropertySet for request properties. Toast's string-only
 * store stays separate. */
#include "combase_private.h"
#include <mime/win32/toast.h>
#include <mime/winrt_object.h>
static const IID map_iid = {0x1b0d3570,
                            0x0877,
                            0x5ec2,
                            {0x8a, 0x2c, 0x3b, 0x95, 0x39, 0x50, 0x6a, 0xca}};
static const IID view_iid = {0xbb78502a,
                             0xf79d,
                             0x54fa,
                             {0x92, 0xc9, 0x90, 0xc5, 0x03, 0x9f, 0xdf, 0x7e}};
const WCHAR CbPropertySetClass[] =
    L"Windows.Foundation.Collections.PropertySet";
typedef struct ENTRY {
  HSTRING Key;
  IInspectable *Value;
} ENTRY;
typedef struct SET {
  WRT_OBJECT Base;
  SRWLOCK Lock;
  ENTRY *Entries;
  UINT32 Count, Capacity;
} SET;
static SET *of(void *p) { return (SET *)((WRT_IFACE *)p)->Owner; }
static void release_value(IInspectable *p) {
  if (p)
    p->lpVtbl->Release(p);
}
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
static UINT32 find(SET *s, HSTRING key) {
  for (UINT32 i = 0; i < s->Count; i++) {
    INT32 cmp = 1;
    if (SUCCEEDED(WindowsCompareStringOrdinal(s->Entries[i].Key, key, &cmp)) &&
        !cmp)
      return i;
  }
  return s->Count;
}
static HRESULT STDMETHODCALLTYPE lookup(void *p, HSTRING key,
                                        IInspectable **o) {
  if (!o)
    return E_POINTER;
  *o = nullptr;
  SET *s = of(p);
  AcquireSRWLockShared(&s->Lock);
  UINT32 i = find(s, key);
  HRESULT h = i < s->Count ? S_OK : (HRESULT)0x8000000b;
  if (SUCCEEDED(h)) {
    *o = s->Entries[i].Value;
    if (*o)
      (*o)->lpVtbl->AddRef(*o);
  }
  ReleaseSRWLockShared(&s->Lock);
  return h;
}
static HRESULT STDMETHODCALLTYPE size(void *p, UINT32 *o) {
  if (!o)
    return E_POINTER;
  SET *s = of(p);
  AcquireSRWLockShared(&s->Lock);
  *o = s->Count;
  ReleaseSRWLockShared(&s->Lock);
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE has(void *p, HSTRING key, BOOLEAN *o) {
  if (!o)
    return E_POINTER;
  SET *s = of(p);
  AcquireSRWLockShared(&s->Lock);
  *o = find(s, key) < s->Count;
  ReleaseSRWLockShared(&s->Lock);
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE insert(void *p, HSTRING key, IInspectable *v,
                                        BOOLEAN *replaced) {
  if (!replaced)
    return E_POINTER;
  *replaced = FALSE;
  HSTRING owned = nullptr;
  HRESULT h = WindowsDuplicateString(key, &owned);
  if (FAILED(h))
    return h;
  if (v)
    v->lpVtbl->AddRef(v);
  SET *s = of(p);
  IInspectable *old = nullptr;
  AcquireSRWLockExclusive(&s->Lock);
  UINT32 i = find(s, key);
  if (i == s->Count && s->Count == s->Capacity) {
    UINT32 cap = s->Capacity ? s->Capacity * 2 : 8;
    if (cap < s->Capacity || (SIZE_T)cap > SIZE_MAX / sizeof(ENTRY))
      h = E_OUTOFMEMORY;
    else {
      ENTRY *e = s->Entries ? HeapReAlloc(GetProcessHeap(), 0, s->Entries,
                                          cap * sizeof(ENTRY))
                            : CbAlloc(cap * sizeof(ENTRY));
      if (!e)
        h = E_OUTOFMEMORY;
      else {
        s->Entries = e;
        s->Capacity = cap;
      }
    }
  }
  if (SUCCEEDED(h)) {
    *replaced = i < s->Count;
    if (*replaced) {
      old = s->Entries[i].Value;
      WindowsDeleteString(s->Entries[i].Key);
    } else
      s->Count++;
    s->Entries[i] = (ENTRY){owned, v};
    owned = nullptr;
    v = nullptr;
  }
  ReleaseSRWLockExclusive(&s->Lock);
  release_value(old);
  release_value(v);
  WindowsDeleteString(owned);
  return h;
}
static HRESULT STDMETHODCALLTYPE remove_key(void *p, HSTRING key) {
  SET *s = of(p);
  ENTRY removed = {0};
  AcquireSRWLockExclusive(&s->Lock);
  UINT32 i = find(s, key);
  HRESULT h = i < s->Count ? S_OK : (HRESULT)0x8000000b;
  if (SUCCEEDED(h)) {
    removed = s->Entries[i];
    s->Entries[i] = s->Entries[--s->Count];
  }
  ReleaseSRWLockExclusive(&s->Lock);
  WindowsDeleteString(removed.Key);
  release_value(removed.Value);
  return h;
}
static HRESULT STDMETHODCALLTYPE clear(void *p) {
  SET *s = of(p);
  AcquireSRWLockExclusive(&s->Lock);
  ENTRY *e = s->Entries;
  UINT32 n = s->Count;
  s->Entries = nullptr;
  s->Count = s->Capacity = 0;
  ReleaseSRWLockExclusive(&s->Lock);
  for (UINT32 i = 0; i < n; i++) {
    WindowsDeleteString(e[i].Key);
    release_value(e[i].Value);
  }
  CbFree(e);
  return S_OK;
}
static void destroy(WRT_OBJECT *p) {
  SET *s = (SET *)p;
  clear(&s->Base.Ifaces[0]);
  CbFree(s);
}
static HRESULT new_set(BOOL view, void **out);
static HRESULT STDMETHODCALLTYPE get_view(void *p, void **o) {
  if (!o)
    return E_POINTER;
  *o = nullptr;
  SET *s = of(p);
  void *v = nullptr;
  HRESULT h = new_set(TRUE, &v);
  if (FAILED(h))
    return h;
  AcquireSRWLockShared(&s->Lock);
  for (UINT32 i = 0; i < s->Count && SUCCEEDED(h); i++) {
    BOOLEAN replaced;
    h = insert(v, s->Entries[i].Key, s->Entries[i].Value, &replaced);
  }
  ReleaseSRWLockShared(&s->Lock);
  if (FAILED(h))
    release(v);
  else
    *o = v;
  return h;
}
static HRESULT STDMETHODCALLTYPE split(void *p, void **a, void **b) {
  if (!a || !b)
    return E_POINTER;
  *a = *b = nullptr;
  return S_OK;
}
static const void *const map_vt[] = {BASE,     lookup, size,       has,
                                     get_view, insert, remove_key, clear};
static const void *const set_vt[] = {BASE};
static const void *const view_vt[] = {BASE, lookup, size, has, split};
static const WRT_CLASS set_class = {
    CbPropertySetClass, 2, {&IID_IPropertySet, &map_iid}, 0, destroy};
static const WRT_CLASS view_class = {nullptr, 1, {&view_iid}, 0, destroy};
static HRESULT new_set(BOOL view, void **out) {
  SET *s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
  if (!s)
    return E_OUTOFMEMORY;
  const void *v[] = {view ? view_vt : set_vt, map_vt};
  WrtInit(&s->Base, view ? &view_class : &set_class, v);
  *out = &s->Base.Ifaces[0];
  return S_OK;
}
static HRESULT STDMETHODCALLTYPE activate(void *p, IInspectable **o) {
  if (!o)
    return E_POINTER;
  *o = nullptr;
  return new_set(FALSE, (void **)o);
}
static void factory_destroy(WRT_OBJECT *p) { CbFree(p); }
static const void *const activation_vt[] = {BASE, activate};
static const WRT_CLASS factory_class = {
    nullptr, 1, {&IID_IActivationFactory}, 0, factory_destroy};
HRESULT CbPropertySetFactory(REFIID riid, void **out) {
  if (!out)
    return E_POINTER;
  *out = nullptr;
  WRT_OBJECT *b = CbAlloc(sizeof(*b));
  if (!b)
    return E_OUTOFMEMORY;
  const void *v[] = {activation_vt};
  WrtInit(b, &factory_class, v);
  HRESULT h = WrtQuery(&b->Ifaces[0], riid, out);
  WrtRelease(&b->Ifaces[0]);
  return h;
}
