/* shared by mf.dll's capture sources: the camera behind a symbolic link and the objects over it. */
#ifndef MF_CAMERA_H
#define MF_CAMERA_H

#define MIME_BUILD_MF
#include <mime/nt.h>
#include <mime/win32/winbase.h>
#include <mime/win32/mfapi.h>
#include <mime/win32/mfidl.h>
#include <mime/win32/strmctl.h>
#include <mime/win32/cfgmgr32.h>
#include <mime/win32/mimecamera.h>
#include <mime/camera.h>

typedef struct IMFShutdown IMFShutdown;
#define IMFShutdown_METHODS(T)                                                                                         \
    MIME_IUNKNOWN_METHODS(T)                                                                                           \
    HRESULT(STDMETHODCALLTYPE *Shutdown)(T * This);                                                                    \
    HRESULT(STDMETHODCALLTYPE *GetShutdownStatus)(T * This, DWORD *status);
MIME_COM_INTERFACE(IMFShutdown)
MIME_DEFINE_GUID(IID_IMFShutdown, 0x97EC2EA4, 0x0E42, 0x4937, 0x97, 0xAC, 0x9D, 0x6D, 0x32, 0x88, 0x24, 0xE1);

typedef struct CamDevice {
    LONG refs;
    HANDLE file;
    MimeCameraInfo info;
    MimeCameraFormat *formats;
    DWORD format_count;
    WCHAR *path;
} CamDevice;

void *CamAlloc(SIZE_T size);
void CamFree(void *p);

/* the camera symbolic links of a device interface class as a multi-sz, free with CamFree. */
HRESULT CamEnumeratePaths(const GUID *category, WCHAR **paths);
HRESULT CamFriendlyName(PCWSTR path, WCHAR *name, DWORD chars);

HRESULT CamOpenDevice(PCWSTR path, CamDevice **device);
void CamDeviceAddRef(CamDevice *device);
void CamDeviceRelease(CamDevice *device);
/* win32 errors come back as hresults. */
HRESULT CamIoctl(CamDevice *device, DWORD code, void *in, DWORD in_size, void *out, DWORD out_size, DWORD *returned);

void CamSubtype(DWORD fourcc, GUID *subtype);
BOOL CamFourcc(const GUID *subtype, DWORD *fourcc);

HRESULT CamCreateSource(IMFAttributes *attributes, IMFMediaSource **source);
HRESULT CamCreateActivate(IMFAttributes *attributes, IMFActivate **activate);
HRESULT CamCreateRendererActivate(IMFAttributes *attributes, IMFActivate **activate);

/* Shared IMFAttributes vtable forwarders for objects whose layout begins with { vtbl, refs, IMFAttributes * }. */
typedef struct MfAttrForward {
    const void *vtbl;
    LONG refs;
    IMFAttributes *attributes;
} MfAttrForward;

HRESULT STDMETHODCALLTYPE MfWrapGetItem(void *i, REFGUID k, PROPVARIANT *v);
HRESULT STDMETHODCALLTYPE MfWrapGetItemType(void *i, REFGUID k, MF_ATTRIBUTE_TYPE *t);
HRESULT STDMETHODCALLTYPE MfWrapCompareItem(void *i, REFGUID k, const PROPVARIANT *v, BOOL *r);
HRESULT STDMETHODCALLTYPE MfWrapCompare(void *i, IMFAttributes *o, MF_ATTRIBUTES_MATCH_TYPE t, BOOL *r);
HRESULT STDMETHODCALLTYPE MfWrapGetUint32(void *i, REFGUID k, UINT32 *v);
HRESULT STDMETHODCALLTYPE MfWrapGetUint64(void *i, REFGUID k, UINT64 *v);
HRESULT STDMETHODCALLTYPE MfWrapGetDouble(void *i, REFGUID k, double *v);
HRESULT STDMETHODCALLTYPE MfWrapGetGuid(void *i, REFGUID k, GUID *v);
HRESULT STDMETHODCALLTYPE MfWrapGetStringLength(void *i, REFGUID k, UINT32 *l);
HRESULT STDMETHODCALLTYPE MfWrapGetString(void *i, REFGUID k, LPWSTR v, UINT32 size, UINT32 *l);
HRESULT STDMETHODCALLTYPE MfWrapGetAllocatedString(void *i, REFGUID k, LPWSTR *v, UINT32 *l);
HRESULT STDMETHODCALLTYPE MfWrapGetBlobSize(void *i, REFGUID k, UINT32 *s);
HRESULT STDMETHODCALLTYPE MfWrapGetBlob(void *i, REFGUID k, UINT8 *b, UINT32 size, UINT32 *w);
HRESULT STDMETHODCALLTYPE MfWrapGetAllocatedBlob(void *i, REFGUID k, UINT8 **b, UINT32 *s);
HRESULT STDMETHODCALLTYPE MfWrapGetUnknown(void *i, REFGUID k, REFIID riid, void **o);
HRESULT STDMETHODCALLTYPE MfWrapSetItem(void *i, REFGUID k, const PROPVARIANT *v);
HRESULT STDMETHODCALLTYPE MfWrapDeleteItem(void *i, REFGUID k);
HRESULT STDMETHODCALLTYPE MfWrapDeleteAllItems(void *i);
HRESULT STDMETHODCALLTYPE MfWrapSetUint32(void *i, REFGUID k, UINT32 v);
HRESULT STDMETHODCALLTYPE MfWrapSetUint64(void *i, REFGUID k, UINT64 v);
HRESULT STDMETHODCALLTYPE MfWrapSetDouble(void *i, REFGUID k, double v);
HRESULT STDMETHODCALLTYPE MfWrapSetGuid(void *i, REFGUID k, REFGUID v);
HRESULT STDMETHODCALLTYPE MfWrapSetString(void *i, REFGUID k, LPCWSTR v);
HRESULT STDMETHODCALLTYPE MfWrapSetBlob(void *i, REFGUID k, const UINT8 *b, UINT32 s);
HRESULT STDMETHODCALLTYPE MfWrapSetUnknown(void *i, REFGUID k, IUnknown *o);
HRESULT STDMETHODCALLTYPE MfWrapLockStore(void *i);
HRESULT STDMETHODCALLTYPE MfWrapUnlockStore(void *i);
HRESULT STDMETHODCALLTYPE MfWrapGetCount(void *i, UINT32 *c);
HRESULT STDMETHODCALLTYPE MfWrapGetItemByIndex(void *i, UINT32 index, GUID *k, PROPVARIANT *v);
HRESULT STDMETHODCALLTYPE MfWrapCopyAllItems(void *i, IMFAttributes *dest);

#define MF_WRAP_ATTRIBUTES_METHODS                                                                                     \
    (void *)MfWrapGetItem, (void *)MfWrapGetItemType, (void *)MfWrapCompareItem, (void *)MfWrapCompare,                \
    (void *)MfWrapGetUint32, (void *)MfWrapGetUint64, (void *)MfWrapGetDouble, (void *)MfWrapGetGuid,                  \
    (void *)MfWrapGetStringLength, (void *)MfWrapGetString, (void *)MfWrapGetAllocatedString,                          \
    (void *)MfWrapGetBlobSize, (void *)MfWrapGetBlob, (void *)MfWrapGetAllocatedBlob, (void *)MfWrapGetUnknown,        \
    (void *)MfWrapSetItem, (void *)MfWrapDeleteItem, (void *)MfWrapDeleteAllItems, (void *)MfWrapSetUint32,            \
    (void *)MfWrapSetUint64, (void *)MfWrapSetDouble, (void *)MfWrapSetGuid, (void *)MfWrapSetString,                  \
    (void *)MfWrapSetBlob, (void *)MfWrapSetUnknown, (void *)MfWrapLockStore, (void *)MfWrapUnlockStore,               \
    (void *)MfWrapGetCount, (void *)MfWrapGetItemByIndex, (void *)MfWrapCopyAllItems

#endif
