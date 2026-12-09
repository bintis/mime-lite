/*
 * Self-developed AAC Media Foundation Transform (CLSID_CMSAACDecMFT) backed by
 * \Device\MimeCodec -> MIME_HC_CODEC (host libavcodec when available).
 *
 * Adapted from upstream 8bd00a10 with:
 * - dedicated \Device\MimeCodec handle ownership and automatic cleanup
 * - accurate HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED) when host lacks FFmpeg
 * - raw AAC (HEAACWAVEINFO / RAW_AAC1 AudioSpecificConfig) + ADTS + LOAS input support
 * - dynamic IEEE Float / PCM16 output switching without losing decoder state or pending frames
 * - standard Windows channel masks for mono/stereo/5.1/7.1 multi-channel output
 * - MF_E_BUFFERTOOSMALL preservation without frame loss or truncation
 * - strict PTS/duration/CleanPoint propagation and post-drain reuse
 */
#include <mime/codec.h>
#include <mime/win32/evr.h>
#include <mime/win32/mfapi.h>
#include <mime/win32/mfobjects.h>

#ifndef MF_E_BUFFERTOOSMALL
#define MF_E_BUFFERTOOSMALL             ((HRESULT)0xC00D36B1L)
#endif
#ifndef MF_E_INVALIDSTREAMNUMBER
#define MF_E_INVALIDSTREAMNUMBER        ((HRESULT)0xC00D36B3L)
#endif
#ifndef MF_E_INVALIDMEDIATYPE
#define MF_E_INVALIDMEDIATYPE           ((HRESULT)0xC00D36B4L)
#endif
#ifndef MF_E_NOTACCEPTING
#define MF_E_NOTACCEPTING               ((HRESULT)0xC00D36B5L)
#endif
#ifndef MF_E_NO_MORE_TYPES
#define MF_E_NO_MORE_TYPES              ((HRESULT)0xC00D36B9L)
#endif
#ifndef MF_E_INVALIDSTREAMDATA
#define MF_E_INVALIDSTREAMDATA          ((HRESULT)0xC00D36E1L)
#endif
#ifndef MF_E_TRANSFORM_TYPE_NOT_SET
#define MF_E_TRANSFORM_TYPE_NOT_SET     ((HRESULT)0xC00D6D60L)
#endif
#ifndef MF_E_TRANSFORM_STREAM_CHANGE
#define MF_E_TRANSFORM_STREAM_CHANGE    ((HRESULT)0xC00D6D61L)
#endif
#ifndef MF_E_TRANSFORM_NEED_MORE_INPUT
#define MF_E_TRANSFORM_NEED_MORE_INPUT  ((HRESULT)0xC00D6D72L)
#endif

#define MFT_OUTPUT_STREAM_WHOLE_SAMPLES             0x00000001u
#define MFT_OUTPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER  0x00000002u
#define MFT_OUTPUT_STREAM_PROVIDES_SAMPLES          0x00000100u
#define MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES       0x00000200u
#define MFT_OUTPUT_DATA_BUFFER_FORMAT_CHANGE        0x00000100u

MIME_DEFINE_GUID(CLSID_CMSAACDecMFT, 0x32D186A7, 0x218F, 0x4C75, 0x88, 0x76, 0xDD, 0x77, 0x27, 0x3A, 0x89, 0x99);
MIME_MF_FORMAT_GUID(MEDIASUBTYPE_RAW_AAC1_LOCAL, 0x00FF);
MIME_MF_FORMAT_GUID(MFAudioFormat_ADTS_LOCAL, 0x1600);
MIME_MF_FORMAT_GUID(MEDIASUBTYPE_MPEG_LOAS_LOCAL, 0x1602);

static volatile LONG g_objects;

static BOOL is_aac_subtype(const GUID *sub)
{
    return IsEqualGUID(sub, &MFAudioFormat_AAC) || IsEqualGUID(sub, &MEDIASUBTYPE_RAW_AAC1_LOCAL) ||
           IsEqualGUID(sub, &MFAudioFormat_ADTS_LOCAL) || IsEqualGUID(sub, &MEDIASUBTYPE_MPEG_LOAS_LOCAL);
}

static UINT32 default_channel_mask(UINT32 ch)
{
    switch (ch) {
    case 1:
        return 0x00000004u; /* SPEAKER_FRONT_CENTER */
    case 2:
        return 0x00000003u; /* FL | FR */
    case 3:
        return 0x00000007u; /* FL | FR | FC */
    case 4:
        return 0x00000033u; /* FL | FR | BL | BR */
    case 5:
        return 0x00000037u; /* FL | FR | FC | BL | BR */
    case 6:
        return 0x0000003Fu; /* 5.1 */
    case 7:
        return 0x0000013Fu; /* 6.1 */
    case 8:
        return 0x0000063Fu; /* 7.1 */
    default:
        return 0x00000003u;
    }
}

typedef struct AacMft {
    IMFTransform iface;
    LONG refs;
    CRITICAL_SECTION lock;
    HANDLE dev;
    ULONG codec;
    IMFAttributes *attrs;
    IMFMediaType *in_type;
    IMFMediaType *out_type;
    UINT32 sample_rate;
    UINT32 channels;
    UINT32 out_rate;
    UINT32 out_channels;
    BOOL out_float;
    BOOL has_pending;
    MimeCodecFrameInfo pending_info;
    BYTE *scratch;
    DWORD scratch_cap;
    BYTE *send_buf;
    DWORD send_cap;
} AacMft;

static inline AacMft *from_mft(IMFTransform *p) { return (AacMft *)p; }

static BOOL ensure_scratch(BYTE **buf, DWORD *cap, DWORD need)
{
    if (need <= *cap)
        return TRUE;
    DWORD ncap = *cap ? *cap : 65536u;
    while (ncap < need) {
        if (ncap > (0x7FFFFFFFu / 2u))
            return FALSE;
        ncap *= 2u;
    }
    BYTE *p = *buf ? HeapReAlloc(GetProcessHeap(), 0, *buf, ncap) : HeapAlloc(GetProcessHeap(), 0, ncap);
    if (!p)
        return FALSE;
    *buf = p;
    *cap = ncap;
    return TRUE;
}

static void close_codec(AacMft *m)
{
    if (m->codec && m->dev != INVALID_HANDLE_VALUE) {
        DWORD got = 0;
        DeviceIoControl(m->dev, IOCTL_MIME_CODEC_CLOSE, &m->codec, sizeof(m->codec), nullptr, 0, &got, nullptr);
    }
    m->codec = 0;
    m->has_pending = FALSE;
}

static HRESULT open_codec(AacMft *m, IMFMediaType *type)
{
    close_codec(m);
    if (!type)
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    if (m->dev == INVALID_HANDLE_VALUE) {
        m->dev = CreateFileW(MIME_CODEC_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             nullptr, OPEN_EXISTING, 0, nullptr);
        if (m->dev == INVALID_HANDLE_VALUE) {
            DWORD err = GetLastError();
            return err ? HRESULT_FROM_WIN32(err) : E_FAIL;
        }
    }

    UINT32 payload_type = 0;
    type->lpVtbl->GetUINT32(type, &MF_MT_AAC_PAYLOAD_TYPE, &payload_type);
    GUID sub = {};
    type->lpVtbl->GetGUID(type, &MF_MT_SUBTYPE, &sub);

    BYTE ud[4096];
    UINT32 asc_len = 0;
    const BYTE *asc = nullptr;
    /* ADTS (payload_type == 1 or MFAudioFormat_ADTS) carries framing headers per packet without extradata. */
    if (payload_type == 0 && !IsEqualGUID(&sub, &MFAudioFormat_ADTS_LOCAL)) {
        UINT32 ud_len = 0;
        type->lpVtbl->GetBlobSize(type, &MF_MT_USER_DATA, &ud_len);
        if (ud_len > 0 && ud_len <= sizeof(ud)) {
            UINT32 got_len = 0;
            if (SUCCEEDED(type->lpVtbl->GetBlob(type, &MF_MT_USER_DATA, ud, ud_len, &got_len))) {
                if (IsEqualGUID(&sub, &MEDIASUBTYPE_RAW_AAC1_LOCAL)) {
                    asc = ud;
                    asc_len = got_len;
                } else if (got_len > 12) {
                    /* HEAACWAVEINFO starts with a 12-byte header before AudioSpecificConfig. */
                    asc = ud + 12;
                    asc_len = got_len - 12;
                }
            }
        }
    }

    DWORD total = (DWORD)sizeof(MimeCodecConfig) + asc_len;
    BYTE *req = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, total);
    if (!req)
        return E_OUTOFMEMORY;
    MimeCodecConfig *cfg = (MimeCodecConfig *)req;
    cfg->codec_id = MIME_CODEC_ID_AAC;
    cfg->sample_rate = m->sample_rate ? m->sample_rate : 48000u;
    cfg->channels = m->channels ? m->channels : 2u;
    cfg->out_format = m->out_float ? MIME_CODEC_OUT_AUDIO_FLOAT : MIME_CODEC_OUT_DEFAULT;
    cfg->extradata_len = asc_len;
    if (asc_len)
        memcpy(req + sizeof(*cfg), asc, asc_len);

    ULONG handle = 0;
    DWORD got = 0;
    BOOL ok = DeviceIoControl(m->dev, IOCTL_MIME_CODEC_OPEN, req, total, &handle, sizeof(handle), &got, nullptr);
    DWORD err = ok ? 0 : GetLastError();
    HeapFree(GetProcessHeap(), 0, req);
    if (!ok || !handle) {
        if (err == ERROR_NOT_SUPPORTED)
            return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
        return err ? HRESULT_FROM_WIN32(err) : E_FAIL;
    }
    m->codec = handle;
    return S_OK;
}

static HRESULT build_pcm_type(AacMft *m, BOOL is_float, IMFMediaType **out)
{
    IMFMediaType *mt = nullptr;
    HRESULT hr = MFCreateMediaType(&mt);
    if (FAILED(hr))
        return hr;
    UINT32 sr = m->sample_rate ? m->sample_rate : 48000u;
    UINT32 ch = m->channels ? m->channels : 2u;
    UINT32 bits = is_float ? 32u : 16u;
    UINT32 align = ch * (bits / 8u);
    mt->lpVtbl->SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    mt->lpVtbl->SetGUID(mt, &MF_MT_SUBTYPE, is_float ? &MFAudioFormat_Float : &MFAudioFormat_PCM);
    mt->lpVtbl->SetUINT32(mt, &MF_MT_AUDIO_NUM_CHANNELS, ch);
    mt->lpVtbl->SetUINT32(mt, &MF_MT_AUDIO_SAMPLES_PER_SECOND, sr);
    mt->lpVtbl->SetUINT32(mt, &MF_MT_AUDIO_BITS_PER_SAMPLE, bits);
    mt->lpVtbl->SetUINT32(mt, &MF_MT_AUDIO_BLOCK_ALIGNMENT, align);
    mt->lpVtbl->SetUINT32(mt, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, sr * align);
    mt->lpVtbl->SetUINT32(mt, &MF_MT_AUDIO_CHANNEL_MASK, default_channel_mask(ch));
    mt->lpVtbl->SetUINT32(mt, &MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    *out = mt;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE aac_qi(IMFTransform *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMFTransform)) {
        *out = iface;
        iface->lpVtbl->AddRef(iface);
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE aac_addref(IMFTransform *iface)
{
    return (ULONG)InterlockedIncrement(&from_mft(iface)->refs);
}

static ULONG STDMETHODCALLTYPE aac_release(IMFTransform *iface)
{
    AacMft *m = from_mft(iface);
    ULONG r = (ULONG)InterlockedDecrement(&m->refs);
    if (r == 0) {
        close_codec(m);
        if (m->dev != INVALID_HANDLE_VALUE)
            CloseHandle(m->dev);
        if (m->attrs)
            m->attrs->lpVtbl->Release(m->attrs);
        if (m->in_type)
            m->in_type->lpVtbl->Release(m->in_type);
        if (m->out_type)
            m->out_type->lpVtbl->Release(m->out_type);
        if (m->scratch)
            HeapFree(GetProcessHeap(), 0, m->scratch);
        if (m->send_buf)
            HeapFree(GetProcessHeap(), 0, m->send_buf);
        DeleteCriticalSection(&m->lock);
        HeapFree(GetProcessHeap(), 0, m);
        InterlockedDecrement(&g_objects);
    }
    return r;
}

static HRESULT STDMETHODCALLTYPE aac_get_stream_limits(IMFTransform *iface, DWORD *in_min, DWORD *in_max,
                                                       DWORD *out_min, DWORD *out_max)
{
    (void)iface;
    if (!in_min || !in_max || !out_min || !out_max)
        return E_POINTER;
    *in_min = *in_max = *out_min = *out_max = 1;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE aac_get_stream_count(IMFTransform *iface, DWORD *in, DWORD *out)
{
    (void)iface;
    if (!in || !out)
        return E_POINTER;
    *in = *out = 1;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE aac_get_stream_ids(IMFTransform *iface, DWORD in_sz, DWORD *in, DWORD out_sz,
                                                    DWORD *out)
{
    (void)iface;
    (void)in_sz;
    (void)in;
    (void)out_sz;
    (void)out;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE aac_get_input_stream_info(IMFTransform *iface, DWORD id, MFT_INPUT_STREAM_INFO *info)
{
    (void)iface;
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!info)
        return E_POINTER;
    memset(info, 0, sizeof(*info));
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE aac_get_output_stream_info(IMFTransform *iface, DWORD id,
                                                            MFT_OUTPUT_STREAM_INFO *info)
{
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!info)
        return E_POINTER;
    AacMft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    UINT32 ch = m->channels ? m->channels : 2u;
    info->dwFlags = MFT_OUTPUT_STREAM_WHOLE_SAMPLES | MFT_OUTPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER |
                    MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES;
    info->cbSize = 2048u * ch * (m->out_float ? 4u : 2u);
    info->cbAlignment = 16;
    LeaveCriticalSection(&m->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE aac_get_attributes(IMFTransform *iface, IMFAttributes **attrs)
{
    if (!attrs)
        return E_POINTER;
    AacMft *m = from_mft(iface);
    m->attrs->lpVtbl->AddRef(m->attrs);
    *attrs = m->attrs;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE aac_get_input_stream_attrs(IMFTransform *iface, DWORD id, IMFAttributes **attrs)
{
    (void)iface;
    (void)id;
    (void)attrs;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE aac_get_output_stream_attrs(IMFTransform *iface, DWORD id, IMFAttributes **attrs)
{
    (void)iface;
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!attrs)
        return E_POINTER;
    return MFCreateAttributes(attrs, 4);
}

static HRESULT STDMETHODCALLTYPE aac_delete_input_stream(IMFTransform *iface, DWORD id)
{
    (void)iface;
    (void)id;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE aac_add_input_streams(IMFTransform *iface, DWORD count, DWORD *ids)
{
    (void)iface;
    (void)count;
    (void)ids;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE aac_get_input_available_type(IMFTransform *iface, DWORD id, DWORD index,
                                                              IMFMediaType **type)
{
    (void)iface;
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!type)
        return E_POINTER;
    const GUID *sub = nullptr;
    if (index == 0)
        sub = &MFAudioFormat_AAC;
    else if (index == 1)
        sub = &MEDIASUBTYPE_RAW_AAC1_LOCAL;
    else if (index == 2)
        sub = &MFAudioFormat_ADTS_LOCAL;
    else if (index == 3)
        sub = &MEDIASUBTYPE_MPEG_LOAS_LOCAL;
    else
        return MF_E_NO_MORE_TYPES;

    IMFMediaType *mt = nullptr;
    HRESULT hr = MFCreateMediaType(&mt);
    if (FAILED(hr))
        return hr;
    mt->lpVtbl->SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    mt->lpVtbl->SetGUID(mt, &MF_MT_SUBTYPE, sub);
    *type = mt;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE aac_get_output_available_type(IMFTransform *iface, DWORD id, DWORD index,
                                                               IMFMediaType **type)
{
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!type)
        return E_POINTER;
    AacMft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    if (!m->in_type) {
        LeaveCriticalSection(&m->lock);
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    }
    if (index > 1) {
        LeaveCriticalSection(&m->lock);
        return MF_E_NO_MORE_TYPES;
    }
    HRESULT hr = build_pcm_type(m, index == 0, type);
    LeaveCriticalSection(&m->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE aac_set_input_type(IMFTransform *iface, DWORD id, IMFMediaType *type, DWORD flags)
{
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    AacMft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    if (!type) {
        if (!(flags & MFT_SET_TYPE_TEST_ONLY)) {
            if (m->in_type) {
                m->in_type->lpVtbl->Release(m->in_type);
                m->in_type = nullptr;
            }
            if (m->out_type) {
                m->out_type->lpVtbl->Release(m->out_type);
                m->out_type = nullptr;
            }
            m->out_rate = 0;
            m->out_channels = 0;
            close_codec(m);
        }
        LeaveCriticalSection(&m->lock);
        return S_OK;
    }
    GUID major = {}, sub = {};
    if (FAILED(type->lpVtbl->GetGUID(type, &MF_MT_MAJOR_TYPE, &major)) || !IsEqualGUID(&major, &MFMediaType_Audio) ||
        FAILED(type->lpVtbl->GetGUID(type, &MF_MT_SUBTYPE, &sub)) || !is_aac_subtype(&sub)) {
        LeaveCriticalSection(&m->lock);
        return MF_E_INVALIDMEDIATYPE;
    }
    UINT32 ch_check = 0;
    if (SUCCEEDED(type->lpVtbl->GetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, &ch_check)) && ch_check > 8u) {
        LeaveCriticalSection(&m->lock);
        return MF_E_INVALIDMEDIATYPE;
    }
    if (flags & MFT_SET_TYPE_TEST_ONLY) {
        LeaveCriticalSection(&m->lock);
        return S_OK;
    }
    UINT32 sr = 0, ch = 0;
    if (SUCCEEDED(type->lpVtbl->GetUINT32(type, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr)) && sr)
        m->sample_rate = sr;
    if (SUCCEEDED(type->lpVtbl->GetUINT32(type, &MF_MT_AUDIO_NUM_CHANNELS, &ch)) && ch)
        m->channels = ch;
    HRESULT hr = open_codec(m, type);
    if (FAILED(hr)) {
        LeaveCriticalSection(&m->lock);
        return hr;
    }
    if (m->in_type)
        m->in_type->lpVtbl->Release(m->in_type);
    m->in_type = type;
    m->in_type->lpVtbl->AddRef(m->in_type);
    LeaveCriticalSection(&m->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE aac_set_output_type(IMFTransform *iface, DWORD id, IMFMediaType *type, DWORD flags)
{
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    AacMft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    if (!type) {
        if (!(flags & MFT_SET_TYPE_TEST_ONLY) && m->out_type) {
            m->out_type->lpVtbl->Release(m->out_type);
            m->out_type = nullptr;
        }
        LeaveCriticalSection(&m->lock);
        return S_OK;
    }
    if (!m->in_type) {
        LeaveCriticalSection(&m->lock);
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    }
    GUID major = {}, sub = {};
    if (FAILED(type->lpVtbl->GetGUID(type, &MF_MT_MAJOR_TYPE, &major)) || !IsEqualGUID(&major, &MFMediaType_Audio) ||
        FAILED(type->lpVtbl->GetGUID(type, &MF_MT_SUBTYPE, &sub)) ||
        (!IsEqualGUID(&sub, &MFAudioFormat_Float) && !IsEqualGUID(&sub, &MFAudioFormat_PCM))) {
        LeaveCriticalSection(&m->lock);
        return MF_E_INVALIDMEDIATYPE;
    }
    UINT32 bits = 0;
    BOOL want_float = IsEqualGUID(&sub, &MFAudioFormat_Float);
    if (SUCCEEDED(type->lpVtbl->GetUINT32(type, &MF_MT_AUDIO_BITS_PER_SAMPLE, &bits))) {
        if ((want_float && bits != 32u) || (!want_float && bits != 16u)) {
            LeaveCriticalSection(&m->lock);
            return MF_E_INVALIDMEDIATYPE;
        }
    }
    if (flags & MFT_SET_TYPE_TEST_ONLY) {
        LeaveCriticalSection(&m->lock);
        return S_OK;
    }
    if (m->codec && want_float != m->out_float) {
        MimeCodecSetOutputIn req = {m->codec, want_float ? MIME_CODEC_OUT_AUDIO_FLOAT : MIME_CODEC_OUT_DEFAULT};
        ULONG new_size = 0;
        DWORD got = 0;
        if (!DeviceIoControl(m->dev, IOCTL_MIME_CODEC_SET_OUTPUT, &req, sizeof(req), &new_size, sizeof(new_size), &got,
                             nullptr)) {
            LeaveCriticalSection(&m->lock);
            return E_FAIL;
        }
        if (m->has_pending && got >= sizeof(ULONG) && new_size > 0)
            m->pending_info.data_size = new_size;
    }
    m->out_float = want_float;
    if (m->out_type)
        m->out_type->lpVtbl->Release(m->out_type);
    m->out_type = type;
    m->out_type->lpVtbl->AddRef(m->out_type);
    m->out_rate = m->sample_rate;
    m->out_channels = m->channels;
    LeaveCriticalSection(&m->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE aac_get_input_current_type(IMFTransform *iface, DWORD id, IMFMediaType **type)
{
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!type)
        return E_POINTER;
    AacMft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    if (!m->in_type) {
        LeaveCriticalSection(&m->lock);
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    }
    m->in_type->lpVtbl->AddRef(m->in_type);
    *type = m->in_type;
    LeaveCriticalSection(&m->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE aac_get_output_current_type(IMFTransform *iface, DWORD id, IMFMediaType **type)
{
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!type)
        return E_POINTER;
    AacMft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    if (!m->out_type) {
        LeaveCriticalSection(&m->lock);
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    }
    HRESULT hr = build_pcm_type(m, m->out_float, type);
    LeaveCriticalSection(&m->lock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE aac_get_input_status(IMFTransform *iface, DWORD id, DWORD *flags)
{
    (void)iface;
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!flags)
        return E_POINTER;
    *flags = MFT_INPUT_STATUS_ACCEPT_DATA;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE aac_get_output_status(IMFTransform *iface, DWORD *flags)
{
    if (!flags)
        return E_POINTER;
    AacMft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    BOOL ready = m->has_pending;
    LeaveCriticalSection(&m->lock);
    if (ready) {
        *flags = MFT_OUTPUT_STATUS_SAMPLE_READY;
        return S_OK;
    }
    *flags = 0;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE aac_set_output_bounds(IMFTransform *iface, LONGLONG lower, LONGLONG upper)
{
    (void)iface;
    (void)lower;
    (void)upper;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE aac_process_event(IMFTransform *iface, DWORD id, IMFMediaEvent *event)
{
    (void)iface;
    (void)id;
    (void)event;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE aac_process_message(IMFTransform *iface, MFT_MESSAGE_TYPE msg, ULONG_PTR param)
{
    (void)param;
    AacMft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    DWORD got = 0;
    if ((msg == MFT_MESSAGE_COMMAND_FLUSH || msg == MFT_MESSAGE_DROP_SAMPLES) && m->codec) {
        DeviceIoControl(m->dev, IOCTL_MIME_CODEC_FLUSH, &m->codec, sizeof(m->codec), nullptr, 0, &got, nullptr);
        m->has_pending = FALSE;
    } else if (msg == MFT_MESSAGE_COMMAND_DRAIN && m->codec) {
        DeviceIoControl(m->dev, IOCTL_MIME_CODEC_DRAIN, &m->codec, sizeof(m->codec), nullptr, 0, &got, nullptr);
    }
    LeaveCriticalSection(&m->lock);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE aac_process_input(IMFTransform *iface, DWORD id, IMFSample *sample, DWORD flags)
{
    (void)flags;
    if (id != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    if (!sample)
        return E_POINTER;
    AacMft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    if (!m->codec || !m->in_type) {
        LeaveCriticalSection(&m->lock);
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    }
    IMFMediaBuffer *buf = nullptr;
    HRESULT hr = sample->lpVtbl->ConvertToContiguousBuffer(sample, &buf);
    if (FAILED(hr)) {
        LeaveCriticalSection(&m->lock);
        return hr;
    }
    BYTE *data = nullptr;
    DWORD max_len = 0, cur_len = 0;
    hr = buf->lpVtbl->Lock(buf, &data, &max_len, &cur_len);
    if (FAILED(hr)) {
        buf->lpVtbl->Release(buf);
        LeaveCriticalSection(&m->lock);
        return hr;
    }
    if (cur_len == 0) {
        buf->lpVtbl->Unlock(buf);
        buf->lpVtbl->Release(buf);
        LeaveCriticalSection(&m->lock);
        return S_OK;
    }
    if (cur_len > MIME_CODEC_MAX_PACKET) {
        buf->lpVtbl->Unlock(buf);
        buf->lpVtbl->Release(buf);
        LeaveCriticalSection(&m->lock);
        return E_INVALIDARG;
    }

    LONGLONG pts = 0, dur = 0;
    ULONG send_flags = 0;
    if (SUCCEEDED(sample->lpVtbl->GetSampleTime(sample, &pts)))
        send_flags |= MIME_CODEC_SEND_HAS_PTS;
    sample->lpVtbl->GetSampleDuration(sample, &dur);

    DWORD req_len = (DWORD)sizeof(MimeCodecSendIn) + cur_len;
    if (!ensure_scratch(&m->send_buf, &m->send_cap, req_len)) {
        buf->lpVtbl->Unlock(buf);
        buf->lpVtbl->Release(buf);
        LeaveCriticalSection(&m->lock);
        return E_OUTOFMEMORY;
    }
    MimeCodecSendIn hdr = {m->codec, send_flags, pts, dur};
    memcpy(m->send_buf, &hdr, sizeof(hdr));
    memcpy(m->send_buf + sizeof(hdr), data, cur_len);
    buf->lpVtbl->Unlock(buf);
    buf->lpVtbl->Release(buf);

    ULONG res = 0;
    DWORD got = 0;
    BOOL ok = DeviceIoControl(m->dev, IOCTL_MIME_CODEC_SEND, m->send_buf, req_len, &res, sizeof(res), &got, nullptr);
    LeaveCriticalSection(&m->lock);
    if (!ok)
        return MF_E_INVALIDSTREAMDATA;
    return res == 1 ? MF_E_NOTACCEPTING : S_OK;
}

static HRESULT write_pcm_sample(const BYTE *src, const MimeCodecFrameInfo *info, IMFSample **sample_inout)
{
    IMFSample *sample = *sample_inout;
    IMFMediaBuffer *buf = nullptr;
    BOOL own_sample = FALSE;
    HRESULT hr;
    if (!sample) {
        hr = MFCreateSample(&sample);
        if (FAILED(hr))
            return hr;
        hr = MFCreateMemoryBuffer(info->data_size, &buf);
        if (FAILED(hr)) {
            sample->lpVtbl->Release(sample);
            return hr;
        }
        sample->lpVtbl->AddBuffer(sample, buf);
        own_sample = TRUE;
    } else {
        hr = sample->lpVtbl->GetBufferByIndex(sample, 0, &buf);
        if (FAILED(hr))
            return hr;
    }
    BYTE *dst = nullptr;
    DWORD max_len = 0, cur_len = 0;
    hr = buf->lpVtbl->Lock(buf, &dst, &max_len, &cur_len);
    if (SUCCEEDED(hr)) {
        if (max_len < info->data_size) {
            buf->lpVtbl->Unlock(buf);
            hr = MF_E_BUFFERTOOSMALL;
        } else {
            memcpy(dst, src, info->data_size);
            buf->lpVtbl->Unlock(buf);
            buf->lpVtbl->SetCurrentLength(buf, info->data_size);
        }
    }
    buf->lpVtbl->Release(buf);
    if (FAILED(hr)) {
        if (own_sample)
            sample->lpVtbl->Release(sample);
        return hr;
    }
    if (info->flags & MIME_CODEC_FRAME_HAS_PTS)
        sample->lpVtbl->SetSampleTime(sample, info->pts);
    if (info->duration > 0)
        sample->lpVtbl->SetSampleDuration(sample, info->duration);
    sample->lpVtbl->SetUINT32(sample, &MFSampleExtension_CleanPoint, 1);
    *sample_inout = sample;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE aac_process_output(IMFTransform *iface, DWORD flags, DWORD count,
                                                    MFT_OUTPUT_DATA_BUFFER *buffers, DWORD *status)
{
    (void)flags;
    if (!buffers || !status || count < 1)
        return E_INVALIDARG;
    if (buffers[0].dwStreamID != 0)
        return MF_E_INVALIDSTREAMNUMBER;
    *status = 0;
    buffers[0].dwStatus = 0;
    buffers[0].pEvents = nullptr;
    AacMft *m = from_mft(iface);
    EnterCriticalSection(&m->lock);
    if (!m->codec || !m->in_type || !m->out_type) {
        LeaveCriticalSection(&m->lock);
        return MF_E_TRANSFORM_TYPE_NOT_SET;
    }

    MimeCodecFrameInfo info;
    const BYTE *frame_ptr = nullptr;
    if (m->has_pending) {
        info = m->pending_info;
        m->has_pending = FALSE;
        if (!ensure_scratch(&m->scratch, &m->scratch_cap, info.data_size)) {
            m->has_pending = TRUE;
            LeaveCriticalSection(&m->lock);
            return E_OUTOFMEMORY;
        }
        DWORD got = 0;
        if (!DeviceIoControl(m->dev, IOCTL_MIME_CODEC_READ, &m->codec, sizeof(m->codec), m->scratch, info.data_size,
                             &got, nullptr) ||
            got < info.data_size) {
            LeaveCriticalSection(&m->lock);
            return E_FAIL;
        }
        frame_ptr = m->scratch;
    } else {
        if (!ensure_scratch(&m->scratch, &m->scratch_cap, 262144u)) {
            LeaveCriticalSection(&m->lock);
            return E_OUTOFMEMORY;
        }
        DWORD got = 0;
        if (!DeviceIoControl(m->dev, IOCTL_MIME_CODEC_RECV, &m->codec, sizeof(m->codec), m->scratch, m->scratch_cap,
                             &got, nullptr) ||
            got < sizeof(MimeCodecRecvOut)) {
            LeaveCriticalSection(&m->lock);
            return E_FAIL;
        }
        MimeCodecRecvOut *ro = (MimeCodecRecvOut *)m->scratch;
        if (ro->status == MIME_CODEC_RECV_NEED_MORE || ro->status == MIME_CODEC_RECV_EOF) {
            LeaveCriticalSection(&m->lock);
            return MF_E_TRANSFORM_NEED_MORE_INPUT;
        }
        info = ro->info;
        if (info.sample_rate && info.channels &&
            (info.sample_rate != m->out_rate || info.channels != m->out_channels)) {
            m->sample_rate = info.sample_rate;
            m->channels = info.channels;
            m->pending_info = info;
            m->has_pending = TRUE;
            buffers[0].dwStatus = MFT_OUTPUT_DATA_BUFFER_FORMAT_CHANGE;
            LeaveCriticalSection(&m->lock);
            return MF_E_TRANSFORM_STREAM_CHANGE;
        }
        if (ro->status == MIME_CODEC_RECV_BUFFER_TOO_SMALL) {
            if (!ensure_scratch(&m->scratch, &m->scratch_cap, info.data_size)) {
                m->pending_info = info;
                m->has_pending = TRUE;
                LeaveCriticalSection(&m->lock);
                return E_OUTOFMEMORY;
            }
            if (!DeviceIoControl(m->dev, IOCTL_MIME_CODEC_READ, &m->codec, sizeof(m->codec), m->scratch, info.data_size,
                                 &got, nullptr) ||
                got < info.data_size) {
                LeaveCriticalSection(&m->lock);
                return E_FAIL;
            }
            frame_ptr = m->scratch;
        } else {
            frame_ptr = m->scratch + sizeof(MimeCodecRecvOut);
        }
    }

    HRESULT hr = write_pcm_sample(frame_ptr, &info, &buffers[0].pSample);
    if (hr == MF_E_BUFFERTOOSMALL) {
        m->pending_info = info;
        m->has_pending = TRUE;
    }
    LeaveCriticalSection(&m->lock);
    return hr;
}

static const IMFTransformVtbl g_aac_vtbl = {
    aac_qi,
    aac_addref,
    aac_release,
    aac_get_stream_limits,
    aac_get_stream_count,
    aac_get_stream_ids,
    aac_get_input_stream_info,
    aac_get_output_stream_info,
    aac_get_attributes,
    aac_get_input_stream_attrs,
    aac_get_output_stream_attrs,
    aac_delete_input_stream,
    aac_add_input_streams,
    aac_get_input_available_type,
    aac_get_output_available_type,
    aac_set_input_type,
    aac_set_output_type,
    aac_get_input_current_type,
    aac_get_output_current_type,
    aac_get_input_status,
    aac_get_output_status,
    aac_set_output_bounds,
    aac_process_event,
    aac_process_message,
    aac_process_input,
    aac_process_output,
};

static HRESULT create_aac_mft(REFIID riid, void **out)
{
    AacMft *m = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*m));
    if (!m)
        return E_OUTOFMEMORY;
    m->iface.lpVtbl = &g_aac_vtbl;
    m->refs = 1;
    m->dev = INVALID_HANDLE_VALUE;
    m->out_float = TRUE;
    m->sample_rate = 48000u;
    m->channels = 2u;
    InitializeCriticalSection(&m->lock);
    HRESULT hr = MFCreateAttributes(&m->attrs, 4);
    if (FAILED(hr)) {
        DeleteCriticalSection(&m->lock);
        HeapFree(GetProcessHeap(), 0, m);
        return hr;
    }
    InterlockedIncrement(&g_objects);
    hr = aac_qi(&m->iface, riid, out);
    aac_release(&m->iface);
    return hr;
}

static HRESULT STDMETHODCALLTYPE cf_qi(IClassFactory *iface, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IClassFactory)) {
        *out = iface;
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE cf_addref(IClassFactory *iface)
{
    (void)iface;
    return 2;
}
static ULONG STDMETHODCALLTYPE cf_release(IClassFactory *iface)
{
    (void)iface;
    return 1;
}
static HRESULT STDMETHODCALLTYPE cf_create(IClassFactory *iface, IUnknown *outer, REFIID riid, void **out)
{
    (void)iface;
    if (outer)
        return CLASS_E_NOAGGREGATION;
    return create_aac_mft(riid, out);
}
static HRESULT STDMETHODCALLTYPE cf_lock(IClassFactory *iface, BOOL lock)
{
    (void)iface;
    (void)lock;
    return S_OK;
}

static const IClassFactoryVtbl g_cf_vtbl = {cf_qi, cf_addref, cf_release, cf_create, cf_lock};
static IClassFactory g_cf = {&g_cf_vtbl};

HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualCLSID(clsid, &CLSID_CMSAACDecMFT))
        return cf_qi(&g_cf, riid, out);
    *out = nullptr;
    return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllCanUnloadNow(void) { return g_objects == 0 ? S_OK : S_FALSE; }

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, void *reserved)
{
    (void)module;
    (void)reason;
    (void)reserved;
    return TRUE;
}
