/* OLE1 embedded-object export. The native payload is either Ole10Native or a complete compound file. */
#include "ole32_private.h"
#include <mime/win32/wingdi.h>

#define STREAM_MISSING ((HRESULT)0x80030002)
#define OLESTREAM_PUT_FAILED ((HRESULT)0x800401c1)
#define OLE1_VERSION 0x501

typedef struct {
    IStream *stream;
    const BYTE *data;
    DWORD size;
} OLE_PAYLOAD;

static HRESULT read_exact(IStream *stream, void *data, DWORD size)
{
    ULONG read;
    HRESULT hr = stream->lpVtbl->Read(stream, data, size, &read);
    return FAILED(hr) ? hr : read == size ? S_OK : STG_E_READFAULT;
}

static HRESULT write_packet(LPOLESTREAM out, const void *data, DWORD size)
{
    return size && out->lpstbl->Put(out, data, size) != size ? OLESTREAM_PUT_FAILED : S_OK;
}

static HRESULT write_payload(LPOLESTREAM out, const OLE_PAYLOAD *payload)
{
    if (!payload->stream)
        return write_packet(out, payload->data, payload->size);
    BYTE buffer[4096];
    DWORD left = payload->size;
    while (left) {
        DWORD size = left < sizeof(buffer) ? left : sizeof(buffer);
        HRESULT hr = read_exact(payload->stream, buffer, size);
        if (SUCCEEDED(hr))
            hr = write_packet(out, buffer, size);
        if (FAILED(hr))
            return hr;
        left -= size;
    }
    return S_OK;
}

static HRESULT stream_remaining(IStream *stream, DWORD size)
{
    STATSTG info;
    HRESULT hr = stream->lpVtbl->Stat(stream, &info, STATFLAG_NONAME);
    if (FAILED(hr))
        return hr;
    ULARGE_INTEGER offset;
    hr = stream->lpVtbl->Seek(stream, (LARGE_INTEGER){.QuadPart = 0}, STREAM_SEEK_CUR, &offset);
    if (FAILED(hr))
        return hr;
    return offset.QuadPart <= info.cbSize.QuadPart && size <= info.cbSize.QuadPart - offset.QuadPart
        ? S_OK : STG_E_READFAULT;
}

static HRESULT native_payload(IStorage *storage, OLE_PAYLOAD *payload, ILockBytes **backing, HGLOBAL *memory)
{
    HRESULT hr = storage->lpVtbl->OpenStream(storage, L"\001Ole10Native", nullptr,
                                             STGM_READ | STGM_SHARE_EXCLUSIVE, 0, &payload->stream);
    if (hr != STREAM_MISSING) {
        if (SUCCEEDED(hr))
            hr = read_exact(payload->stream, &payload->size, sizeof(payload->size));
        return SUCCEEDED(hr) ? stream_remaining(payload->stream, payload->size) : hr;
    }

    hr = CreateILockBytesOnHGlobal(nullptr, TRUE, backing);
    if (FAILED(hr))
        return hr;
    IStorage *copy = nullptr;
    hr = StgCreateDocfileOnILockBytes(*backing, STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE, 0, &copy);
    if (FAILED(hr))
        return hr;
    hr = storage->lpVtbl->CopyTo(storage, 0, nullptr, nullptr, copy);
    CLSID clsid;
    if (SUCCEEDED(hr))
        hr = ReadClassStg(storage, &clsid);
    if (SUCCEEDED(hr))
        hr = copy->lpVtbl->SetClass(copy, &clsid);
    if (SUCCEEDED(hr))
        hr = copy->lpVtbl->Commit(copy, STGC_DEFAULT);
    copy->lpVtbl->Release(copy);
    if (FAILED(hr))
        return hr;
    STATSTG stat;
    hr = (*backing)->lpVtbl->Stat(*backing, &stat, STATFLAG_NONAME);
    if (FAILED(hr))
        return hr;
    if (stat.cbSize.QuadPart > 0xffffffffu)
        return STG_E_MEDIUMFULL;
    hr = GetHGlobalFromILockBytes(*backing, memory);
    if (FAILED(hr))
        return hr;
    payload->size = (DWORD)stat.cbSize.QuadPart;
    payload->data = GlobalLock(*memory);
    return payload->data || !payload->size ? S_OK : E_OUTOFMEMORY;
}

static HRESULT cached_presentation(IStorage *storage, CLIPFORMAT *format, LONG *width, LONG *height,
                                   OLE_PAYLOAD *payload)
{
    HRESULT hr = storage->lpVtbl->OpenStream(storage, L"\002OlePres000", nullptr,
                                             STGM_READ | STGM_SHARE_EXCLUSIVE, 0, &payload->stream);
    if (hr == STREAM_MISSING)
        return S_OK;
    if (FAILED(hr))
        return hr;

    DWORD tag;
    hr = read_exact(payload->stream, &tag, sizeof(tag));
    if (FAILED(hr) || !tag)
        return hr;
    if (tag != 0xffffffffu && tag != 0xfffffffeu)
        return DV_E_CLIPFORMAT;
    DWORD header[2];
    hr = read_exact(payload->stream, header, sizeof(header));
    if (FAILED(hr))
        return hr;
    if (header[0] != CF_DIB && header[0] != CF_METAFILEPICT)
        return DV_E_CLIPFORMAT;
    if (header[1] < sizeof(DWORD))
        return STG_E_READFAULT;
    hr = payload->stream->lpVtbl->Seek(payload->stream, (LARGE_INTEGER){.QuadPart = header[1] - sizeof(DWORD)},
                                      STREAM_SEEK_CUR, nullptr);
    DWORD fields[7];
    if (SUCCEEDED(hr))
        hr = read_exact(payload->stream, fields, sizeof(fields));
    if (FAILED(hr))
        return hr;
    *format = (CLIPFORMAT)header[0];
    *width = (LONG)fields[4];
    *height = (LONG)fields[5];
    payload->size = fields[6];
    return stream_remaining(payload->stream, payload->size);
}

static HRESULT write_presentation(LPOLESTREAM out, CLIPFORMAT format, LONG width, LONG height,
                                  const OLE_PAYLOAD *payload)
{
    DWORD header[2] = {OLE1_VERSION, format ? 5 : 0};
    HRESULT hr = write_packet(out, header, sizeof(header));
    if (FAILED(hr) || !format)
        return hr;
    const char *name = format == CF_METAFILEPICT ? "METAFILEPICT" : "DIB";
    DWORD length = (DWORD)strlen(name) + 1;
    hr = write_packet(out, &length, sizeof(length));
    if (SUCCEEDED(hr))
        hr = write_packet(out, name, length);
    BOOL metafile = format == CF_METAFILEPICT;
    WORD picture16[4] = {MM_ANISOTROPIC, (WORD)width, (WORD)height, 0};
    DWORD extent[3] = {(DWORD)width, 0u - (DWORD)height, payload->size + (metafile ? sizeof(picture16) : 0)};
    if (SUCCEEDED(hr))
        hr = write_packet(out, extent, sizeof(extent));
    if (SUCCEEDED(hr) && metafile)
        hr = write_packet(out, picture16, sizeof(picture16));
    return SUCCEEDED(hr) ? write_payload(out, payload) : hr;
}

static HRESULT export_storage(IStorage *storage, LPOLESTREAM out, CLIPFORMAT format, LONG width, LONG height,
                              const OLE_PAYLOAD *presentation)
{
    WCHAR *progid;
    HRESULT hr = OleStorageProgId(storage, &progid);
    if (hr != S_OK)
        return FAILED(hr) ? hr : E_FAIL;
    int length = WideCharToMultiByte(CP_ACP, 0, progid, -1, nullptr, 0, nullptr, nullptr);
    char *name = length > 1 && length <= 65536 ? OleAlloc(length) : nullptr;
    if (!name || !WideCharToMultiByte(CP_ACP, 0, progid, -1, name, length, nullptr, nullptr)) {
        HRESULT error = length > 1 && length <= 65536 && !name ? E_OUTOFMEMORY : E_INVALIDARG;
        OleFree(name);
        CoTaskMemFree(progid);
        return error;
    }
    CoTaskMemFree(progid);

    OLE_PAYLOAD native = {};
    ILockBytes *backing = nullptr;
    HGLOBAL memory = nullptr;
    hr = native_payload(storage, &native, &backing, &memory);
    if (SUCCEEDED(hr)) {
        DWORD header[3] = {OLE1_VERSION, 2, (DWORD)length};
        DWORD fields[3] = {0, 0, native.size};  /* embedded objects have empty topic and item names */
        hr = write_packet(out, header, sizeof(header));
        if (SUCCEEDED(hr))
            hr = write_packet(out, name, length);
        if (SUCCEEDED(hr))
            hr = write_packet(out, fields, sizeof(fields));
        if (SUCCEEDED(hr))
            hr = write_payload(out, &native);
        if (SUCCEEDED(hr))
            hr = write_presentation(out, format, width, height, presentation);
    }
    if (native.stream)
        native.stream->lpVtbl->Release(native.stream);
    if (memory && native.data)
        GlobalUnlock(memory);
    if (backing)
        backing->lpVtbl->Release(backing);
    OleFree(name);
    return hr;
}

WINOLEAPI HRESULT WINAPI OleConvertIStorageToOLESTREAM(IStorage *storage, LPOLESTREAM out)
{
    if (!storage || !out || !out->lpstbl || !out->lpstbl->Put)
        return E_INVALIDARG;
    OLE_PAYLOAD payload = {};
    CLIPFORMAT format = 0;
    LONG width = 0, height = 0;
    HRESULT hr = cached_presentation(storage, &format, &width, &height, &payload);
    if (SUCCEEDED(hr) && !(format == CF_METAFILEPICT && payload.size > 0xffffffffu - 8))
        hr = export_storage(storage, out, format, width, height, &payload);
    else if (SUCCEEDED(hr))
        hr = STG_E_MEDIUMFULL;
    if (payload.stream)
        payload.stream->lpVtbl->Release(payload.stream);
    return hr;
}

WINOLEAPI HRESULT WINAPI OleConvertIStorageToOLESTREAMEx(IStorage *storage, CLIPFORMAT format, LONG width, LONG height,
                                                       DWORD size, STGMEDIUM *medium, LPOLESTREAM out)
{
    if (!storage || !out || !out->lpstbl || !out->lpstbl->Put || (format && !medium))
        return E_INVALIDARG;
    if (format && format != CF_DIB && format != CF_METAFILEPICT)
        return DV_E_CLIPFORMAT;
    OLE_PAYLOAD payload = {.size = size};
    HGLOBAL locked = nullptr;
    BYTE *metafile = nullptr;
    HRESULT hr = S_OK;
    if (format && medium->tymed == TYMED_ISTREAM && medium->pstm) {
        payload.stream = medium->pstm;
        hr = stream_remaining(payload.stream, size);
    } else if (format && medium->tymed == TYMED_HGLOBAL && medium->hGlobal) {
        if (size > GlobalSize(medium->hGlobal))
            return STG_E_READFAULT;
        locked = medium->hGlobal;
        payload.data = GlobalLock(locked);
        if (size && !payload.data)
            hr = E_INVALIDARG;
    } else if (format == CF_METAFILEPICT && medium->tymed == TYMED_MFPICT && medium->hMetaFilePict &&
               GlobalSize(medium->hMetaFilePict) >= sizeof(METAFILEPICT)) {
        locked = medium->hMetaFilePict;
        const METAFILEPICT *picture = GlobalLock(locked);
        UINT bytes = picture ? GetMetaFileBitsEx(picture->hMF, 0, nullptr) : 0;
        hr = bytes ? S_OK : E_INVALIDARG;
        if (bytes) {
            metafile = OleAlloc(bytes);
            if (!metafile)
                hr = E_OUTOFMEMORY;
            else if (GetMetaFileBitsEx(picture->hMF, bytes, metafile) != bytes)
                hr = STG_E_READFAULT;
            payload.data = metafile;
            payload.size = bytes;
        }
    } else if (format) {
        return DV_E_TYMED;
    }
    if (SUCCEEDED(hr) && format == CF_METAFILEPICT && payload.size > 0xffffffffu - 8)
        hr = STG_E_MEDIUMFULL;
    if (SUCCEEDED(hr))
        hr = export_storage(storage, out, format, width, height, &payload);
    if (locked)
        GlobalUnlock(locked);
    OleFree(metafile);
    return hr;
}
