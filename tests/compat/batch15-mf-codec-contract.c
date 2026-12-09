/*
 * Batch 15 dual-arch (x64 & x86) contract & decode regression for Media Foundation H.264/AAC
 * software MFTs, \Device\MimeCodec ownership/lifecycle, MFTEnum* capability & hardware-priority
 * selection, B-frames, dynamic resolution change, multi-channel AAC, buffer-too-small preservation,
 * drain/flush/seek/corrupt-stream resilience, and parallel decode instances.
 */
#include "batch15-mf-fixtures.h"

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
#ifndef MF_E_NO_MORE_TYPES
#define MF_E_NO_MORE_TYPES              ((HRESULT)0xC00D36B9L)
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
#define MFT_OUTPUT_DATA_BUFFER_FORMAT_CHANGE 0x00000100u

MIME_DEFINE_GUID(CLSID_CMSH264DecoderMFT, 0x62CE7E72, 0x4C71, 0x4D20, 0xB1, 0x5D, 0x45, 0x28, 0x31, 0xA8, 0x7D, 0x9D);
MIME_DEFINE_GUID(CLSID_CMSAACDecMFT, 0x32D186A7, 0x218F, 0x4C75, 0x88, 0x76, 0xDD, 0x77, 0x27, 0x3A, 0x89, 0x99);

static unsigned g_failures;

static void copy_mem(void *dst, const void *src, DWORD n)
{
    BYTE *d = (BYTE *)dst;
    const BYTE *s = (const BYTE *)src;
    for (DWORD i = 0; i < n; i++)
        d[i] = s[i];
}

static void check(BOOL ok, const char *text)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, text, lstrlenA(text), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    if (!ok)
        InterlockedIncrement((volatile LONG *)&g_failures);
}

static UINT64 fnv1a_init(void) { return 0xCBF29CE484222325ULL; }

static UINT64 mul64_u(UINT64 a, UINT64 b)
{
    UINT64 a_lo = (UINT32)a, a_hi = a >> 32;
    UINT64 b_lo = (UINT32)b, b_hi = b >> 32;
    UINT64 lo_lo = a_lo * b_lo;
    UINT64 mid = (lo_lo >> 32) + (UINT32)(a_hi * b_lo) + (UINT32)(a_lo * b_hi);
    return (mid << 32) | (UINT32)lo_lo;
}

static UINT64 fnv1a_update(UINT64 h, const BYTE *data, DWORD len)
{
    for (DWORD i = 0; i < len; i++) {
        h ^= (UINT64)data[i];
        h = mul64_u(h, 0x100000001B3ULL);
    }
    return h;
}

static BOOL cmdline_has(const char *needle)
{
    const char *cmd = GetCommandLineA();
    if (!cmd)
        return FALSE;
    int nlen = lstrlenA(needle);
    for (const char *p = cmd; *p; p++) {
        int i = 0;
        while (i < nlen && p[i] == needle[i])
            i++;
        if (i == nlen)
            return TRUE;
    }
    return FALSE;
}

static HRESULT make_input_sample(const BYTE *data, DWORD len, BOOL has_pts, LONGLONG pts, LONGLONG dur,
                                 IMFSample **out)
{
    IMFSample *s = nullptr;
    IMFMediaBuffer *b = nullptr;
    HRESULT hr = MFCreateSample(&s);
    if (FAILED(hr))
        return hr;
    hr = MFCreateMemoryBuffer(len ? len : 16, &b);
    if (FAILED(hr)) {
        s->lpVtbl->Release(s);
        return hr;
    }
    BYTE *dst = nullptr;
    DWORD max_len = 0, cur_len = 0;
    hr = b->lpVtbl->Lock(b, &dst, &max_len, &cur_len);
    if (SUCCEEDED(hr)) {
        if (len)
            copy_mem(dst, data, len);
        b->lpVtbl->Unlock(b);
        b->lpVtbl->SetCurrentLength(b, len);
    }
    s->lpVtbl->AddBuffer(s, b);
    b->lpVtbl->Release(b);
    if (FAILED(hr)) {
        s->lpVtbl->Release(s);
        return hr;
    }
    if (has_pts)
        s->lpVtbl->SetSampleTime(s, pts);
    if (dur > 0)
        s->lpVtbl->SetSampleDuration(s, dur);
    *out = s;
    return S_OK;
}

static UINT64 hash_sample_bytes(IMFSample *s, DWORD *bytes_out)
{
    IMFMediaBuffer *b = nullptr;
    *bytes_out = 0;
    if (FAILED(s->lpVtbl->ConvertToContiguousBuffer(s, &b)) || !b)
        return 0;
    BYTE *p = nullptr;
    DWORD max_len = 0, cur_len = 0;
    UINT64 h = 0;
    if (SUCCEEDED(b->lpVtbl->Lock(b, &p, &max_len, &cur_len))) {
        h = fnv1a_update(fnv1a_init(), p, cur_len);
        *bytes_out = cur_len;
        b->lpVtbl->Unlock(b);
    }
    b->lpVtbl->Release(b);
    return h;
}

/* ------------------------------------------------------------------ 15A device ownership & leak check */

static void test_device_ownership_and_cleanup(void)
{
    HANDLE h1 = CreateFileW(MIME_CODEC_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
    HANDLE h2 = CreateFileW(MIME_CODEC_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
    check(h1 != INVALID_HANDLE_VALUE && h2 != INVALID_HANDLE_VALUE, "15A open \\\\.\\MimeCodec handles");
    if (h1 == INVALID_HANDLE_VALUE || h2 == INVALID_HANDLE_VALUE)
        return;

    ULONG caps = 0;
    DWORD got = 0;
    BOOL ok = DeviceIoControl(h1, IOCTL_MIME_CODEC_CAPS, nullptr, 0, &caps, sizeof(caps), &got, nullptr);
    check(ok && got == sizeof(ULONG) && (caps & (MIME_CODEC_CAP_H264 | MIME_CODEC_CAP_AAC)) ==
                                            (MIME_CODEC_CAP_H264 | MIME_CODEC_CAP_AAC),
          "15A IOCTL_MIME_CODEC_CAPS reports H264+AAC");

    /* Open slot on h1 and verify h2 cannot touch or close it */
    MimeCodecConfig cfg = {.codec_id = MIME_CODEC_ID_AAC, .sample_rate = 48000, .channels = 2};
    ULONG slot = 0;
    ok = DeviceIoControl(h1, IOCTL_MIME_CODEC_OPEN, &cfg, sizeof(cfg), &slot, sizeof(slot), &got, nullptr);
    check(ok && slot >= 1 && slot <= MIME_CODEC_MAX_SLOTS, "15A open codec slot on h1");

    check(!DeviceIoControl(h2, IOCTL_MIME_CODEC_FLUSH, &slot, sizeof(slot), nullptr, 0, &got, nullptr),
          "15A foreign handle h2 cannot FLUSH h1's slot");
    check(!DeviceIoControl(h2, IOCTL_MIME_CODEC_CLOSE, &slot, sizeof(slot), nullptr, 0, &got, nullptr),
          "15A foreign handle h2 cannot CLOSE h1's slot");
    check(DeviceIoControl(h1, IOCTL_MIME_CODEC_FLUSH, &slot, sizeof(slot), nullptr, 0, &got, nullptr),
          "15A owner h1 still controls its slot after rejected foreign close");

    /* Bad parameter bounds */
    MimeCodecConfig bad_cfg = {.codec_id = 999, .extradata_len = 0};
    ULONG bad_slot = 0;
    check(!DeviceIoControl(h1, IOCTL_MIME_CODEC_OPEN, &bad_cfg, sizeof(bad_cfg), &bad_slot, sizeof(bad_slot), &got,
                           nullptr),
          "15A invalid codec_id rejected");
    check(!DeviceIoControl(h1, IOCTL_MIME_CODEC_OPEN, &cfg, 4, &bad_slot, sizeof(bad_slot), &got, nullptr),
          "15A short OPEN buffer rejected");

    check(DeviceIoControl(h1, IOCTL_MIME_CODEC_CLOSE, &slot, sizeof(slot), nullptr, 0, &got, nullptr),
          "15A owner h1 closes slot");
    check(!DeviceIoControl(h1, IOCTL_MIME_CODEC_CLOSE, &slot, sizeof(slot), nullptr, 0, &got, nullptr),
          "15A double-close rejected");

    CloseHandle(h1);
    CloseHandle(h2);

    /* Open 80 slots (> MIME_CODEC_MAX_SLOTS=64) and close only the file handle without IOCTL_CLOSE:
     * proves IRP_MJ_CLEANUP / IRP_MJ_CLOSE reclaims host slots with zero leaks! */
    BOOL leak_reclaimed = TRUE;
    for (UINT32 i = 0; i < 80; i++) {
        HANDLE h = CreateFileW(MIME_CODEC_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            leak_reclaimed = FALSE;
            break;
        }
        ULONG s = 0;
        if (!DeviceIoControl(h, IOCTL_MIME_CODEC_OPEN, &cfg, sizeof(cfg), &s, sizeof(s), &got, nullptr) || !s) {
            CloseHandle(h);
            leak_reclaimed = FALSE;
            break;
        }
        CloseHandle(h);
    }
    check(leak_reclaimed, "15A CloseHandle reclaims 80 unclosed codec slots (>64 limit)");
}

/* ------------------------------------------------------------------ 15B/15C MFTEnum + Hardware priority */

static void test_mft_enum_and_hardware_priority(void)
{
    MFT_REGISTER_TYPE_INFO in_h264 = {MFMediaType_Video, MFVideoFormat_H264};
    MFT_REGISTER_TYPE_INFO out_nv12 = {MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO in_aac = {MFMediaType_Audio, MFAudioFormat_AAC};
    MFT_REGISTER_TYPE_INFO out_flt = {MFMediaType_Audio, MFAudioFormat_Float};
    MFT_REGISTER_TYPE_INFO out_pcm = {MFMediaType_Audio, MFAudioFormat_PCM};

    /* 15C: hardware-only and async-only queries must NOT return sync software decoders! */
    IMFActivate **acts = nullptr;
    UINT32 count = 99;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_HARDWARE, &in_h264, &out_nv12, &acts, &count);
    check(SUCCEEDED(hr) && count == 0 && acts == nullptr, "15C MFT_ENUM_FLAG_HARDWARE excludes software H.264 MFT");

    count = 99;
    hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_ASYNCMFT, &in_h264, &out_nv12, &acts, &count);
    check(SUCCEEDED(hr) && count == 0 && acts == nullptr, "15C MFT_ENUM_FLAG_ASYNCMFT excludes sync H.264 MFT");

    /* Default flags (0) and SYNCMFT return H.264 decoder with valid IMFActivate attributes */
    hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in_h264, &out_nv12,
                   &acts, &count);
    check(SUCCEEDED(hr) && count == 1 && acts != nullptr, "15B MFTEnumEx finds H.264 software MFT");
    if (SUCCEEDED(hr) && count >= 1 && acts) {
        GUID clsid = {}, cat = {};
        UINT32 flags = 0;
        WCHAR fname[128] = {};
        check(SUCCEEDED(acts[0]->lpVtbl->GetGUID(acts[0], &MFT_TRANSFORM_CLSID_Attribute, &clsid)) &&
                  IsEqualGUID(&clsid, &CLSID_CMSH264DecoderMFT),
              "15B H.264 IMFActivate exposes CLSID_CMSH264DecoderMFT");
        check(SUCCEEDED(acts[0]->lpVtbl->GetGUID(acts[0], &MF_TRANSFORM_CATEGORY_Attribute, &cat)) &&
                  IsEqualGUID(&cat, &MFT_CATEGORY_VIDEO_DECODER),
              "15B H.264 IMFActivate exposes category");
        check(SUCCEEDED(acts[0]->lpVtbl->GetUINT32(acts[0], &MF_TRANSFORM_FLAGS_Attribute, &flags)) &&
                  flags == MFT_ENUM_FLAG_SYNCMFT,
              "15C H.264 IMFActivate flags == MFT_ENUM_FLAG_SYNCMFT (not hardware)");
        check(SUCCEEDED(acts[0]->lpVtbl->GetString(acts[0], &MFT_FRIENDLY_NAME_Attribute, fname, 128, nullptr)) &&
                  fname[0] != 0,
              "15B H.264 IMFActivate exposes friendly name");

        IMFTransform *mft = nullptr;
        check(SUCCEEDED(acts[0]->lpVtbl->ActivateObject(acts[0], &IID_IMFTransform, (void **)&mft)) && mft != nullptr,
              "15B H.264 IMFActivate::ActivateObject succeeds");
        if (mft) {
            IMFAttributes *attrs = nullptr;
            UINT32 d3d11_aware = 99, d3d9_aware = 99;
            check(SUCCEEDED(mft->lpVtbl->GetAttributes(mft, &attrs)) && attrs != nullptr, "15C H.264 GetAttributes");
            if (attrs) {
                check(SUCCEEDED(attrs->lpVtbl->GetUINT32(attrs, &MF_SA_D3D11_AWARE, &d3d11_aware)) && d3d11_aware == 0,
                      "15C H.264 MFT reports MF_SA_D3D11_AWARE == 0");
                check(SUCCEEDED(attrs->lpVtbl->GetUINT32(attrs, &MF_SA_D3D_AWARE, &d3d9_aware)) && d3d9_aware == 0,
                      "15C H.264 MFT reports MF_SA_D3D_AWARE == 0");
                attrs->lpVtbl->Release(attrs);
            }
            check(mft->lpVtbl->ProcessMessage(mft, MFT_MESSAGE_SET_D3D_MANAGER, 0) == E_NOTIMPL,
                  "15C H.264 MFT ProcessMessage(SET_D3D_MANAGER) returns E_NOTIMPL");
            mft->lpVtbl->Release(mft);
        }
        acts[0]->lpVtbl->ShutdownObject(acts[0]);
        for (UINT32 i = 0; i < count; i++)
            acts[i]->lpVtbl->Release(acts[i]);
        CoTaskMemFree(acts);
    }

    /* AAC enumeration via MFTEnum2 & MFTEnum */
    acts = nullptr;
    count = 0;
    hr = MFTEnum2(MFT_CATEGORY_AUDIO_DECODER, 0, &in_aac, &out_flt, nullptr, &acts, &count);
    check(SUCCEEDED(hr) && count == 1 && acts != nullptr, "15B MFTEnum2 finds AAC software MFT (Float)");
    if (acts) {
        GUID clsid = {};
        check(SUCCEEDED(acts[0]->lpVtbl->GetGUID(acts[0], &MFT_TRANSFORM_CLSID_Attribute, &clsid)) &&
                  IsEqualGUID(&clsid, &CLSID_CMSAACDecMFT),
              "15B AAC IMFActivate exposes CLSID_CMSAACDecMFT");
        for (UINT32 i = 0; i < count; i++)
            acts[i]->lpVtbl->Release(acts[i]);
        CoTaskMemFree(acts);
    }

    CLSID *clsids = nullptr;
    count = 0;
    hr = MFTEnum(MFT_CATEGORY_AUDIO_DECODER, MFT_ENUM_FLAG_SYNCMFT, &in_aac, &out_pcm, nullptr, &clsids, &count);
    check(SUCCEEDED(hr) && count == 1 && clsids != nullptr && IsEqualGUID(&clsids[0], &CLSID_CMSAACDecMFT),
          "15B MFTEnum returns CLSID_CMSAACDecMFT (PCM16)");
    if (clsids)
        CoTaskMemFree(clsids);
}

/* ------------------------------------------------------------------ 15B H.264 MFT full decode test */

static void test_h264_mft_decode(void)
{
    IMFTransform *mft = nullptr;
    HRESULT hr = CoCreateInstance(&CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, &IID_IMFTransform,
                                  (void **)&mft);
    check(SUCCEEDED(hr) && mft != nullptr, "H264 CoCreateInstance succeeds");
    if (!mft)
        return;

    /* Negative contract checks before type setup */
    IMFMediaType *mt = nullptr;
    check(mft->lpVtbl->GetOutputAvailableType(mft, 0, 0, &mt) == MF_E_TRANSFORM_TYPE_NOT_SET,
          "H264 GetOutputAvailableType before input returns TYPE_NOT_SET");
    check(mft->lpVtbl->GetInputAvailableType(mft, 1, 0, &mt) == MF_E_INVALIDSTREAMNUMBER,
          "H264 invalid stream ID returns INVALIDSTREAMNUMBER");

    /* Set bad input media type */
    IMFMediaType *bad = nullptr;
    MFCreateMediaType(&bad);
    bad->lpVtbl->SetGUID(bad, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    bad->lpVtbl->SetGUID(bad, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
    check(mft->lpVtbl->SetInputType(mft, 0, bad, 0) == MF_E_INVALIDMEDIATYPE, "H264 rejects audio input type");
    bad->lpVtbl->Release(bad);

    /* Configure H.264 64x64 input */
    IMFMediaType *in_mt = nullptr;
    MFCreateMediaType(&in_mt);
    in_mt->lpVtbl->SetGUID(in_mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    in_mt->lpVtbl->SetGUID(in_mt, &MF_MT_SUBTYPE, &MFVideoFormat_H264);
    in_mt->lpVtbl->SetUINT64(in_mt, &MF_MT_FRAME_SIZE, (64ULL << 32) | 64ULL);
    in_mt->lpVtbl->SetUINT64(in_mt, &MF_MT_FRAME_RATE, (30ULL << 32) | 1ULL);
    check(mft->lpVtbl->SetInputType(mft, 0, in_mt, MFT_SET_TYPE_TEST_ONLY) == S_OK, "H264 SetInputType TEST_ONLY");
    check(mft->lpVtbl->GetOutputAvailableType(mft, 0, 0, &mt) == MF_E_TRANSFORM_TYPE_NOT_SET,
          "H264 TEST_ONLY does not mutate state");
    check(SUCCEEDED(mft->lpVtbl->SetInputType(mft, 0, in_mt, 0)), "H264 SetInputType 64x64");
    in_mt->lpVtbl->Release(in_mt);

    /* Negotiate NV12 output */
    IMFMediaType *out_mt = nullptr;
    check(SUCCEEDED(mft->lpVtbl->GetOutputAvailableType(mft, 0, 0, &out_mt)) && out_mt != nullptr,
          "H264 GetOutputAvailableType(0) NV12");
    check(SUCCEEDED(mft->lpVtbl->SetOutputType(mft, 0, out_mt, 0)), "H264 SetOutputType NV12");
    out_mt->lpVtbl->Release(out_mt);

    /* Feed Part A (10 frames with B-frames) + Part B (6 frames at 96x64 for mid-stream resolution change!) */
    UINT32 got_a = 0, got_b = 0;
    LONGLONG last_pts = -1;
    BOOL saw_stream_change = FALSE;
    BOOL all_hashes_ok = TRUE;
    BOOL tested_too_small = FALSE;

    for (UINT32 pass = 0; pass < 2; pass++) {
        UINT32 count = pass == 0 ? H264_A_COUNT : H264_B_COUNT;
        for (UINT32 i = 0; i < count; i++) {
            const BYTE *pkt = pass == 0 ? (h264_a_blob + h264_a_off[i]) : (h264_b_blob + h264_b_off[i]);
            DWORD plen = pass == 0 ? h264_a_len[i] : h264_b_len[i];
            LONGLONG pts = pass == 0 ? h264_a_pts[i] : h264_b_pts[i];
            LONGLONG dur = pass == 0 ? h264_a_dur[i] : h264_b_dur[i];
            IMFSample *in_s = nullptr;
            check(SUCCEEDED(make_input_sample(pkt, plen, TRUE, pts, dur, &in_s)), "H264 make_input_sample");
            hr = mft->lpVtbl->ProcessInput(mft, 0, in_s, 0);
            in_s->lpVtbl->Release(in_s);
            if (FAILED(hr)) {
                all_hashes_ok = FALSE;
                break;
            }

            for (;;) {
                MFT_OUTPUT_DATA_BUFFER odb = {};
                DWORD st = 0;
                /* Test MF_E_BUFFERTOOSMALL preservation on first output frame! */
                if (!tested_too_small && got_a == 0) {
                    IMFSample *tiny = nullptr;
                    IMFMediaBuffer *tb = nullptr;
                    MFCreateSample(&tiny);
                    MFCreateMemoryBuffer(16, &tb);
                    tiny->lpVtbl->AddBuffer(tiny, tb);
                    tb->lpVtbl->Release(tb);
                    odb.pSample = tiny;
                    hr = mft->lpVtbl->ProcessOutput(mft, 0, 1, &odb, &st);
                    tiny->lpVtbl->Release(tiny);
                    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT)
                        break;
                    check(hr == MF_E_BUFFERTOOSMALL, "H264 small caller buffer returns MF_E_BUFFERTOOSMALL");
                    DWORD ost = 0;
                    check(mft->lpVtbl->GetOutputStatus(mft, &ost) == S_OK && (ost & MFT_OUTPUT_STATUS_SAMPLE_READY),
                          "H264 GetOutputStatus reports SAMPLE_READY after BUFFERTOOSMALL");
                    tested_too_small = TRUE;
                    continue;
                }

                hr = mft->lpVtbl->ProcessOutput(mft, 0, 1, &odb, &st);
                if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT)
                    break;
                if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                    check((odb.dwStatus & MFT_OUTPUT_DATA_BUFFER_FORMAT_CHANGE) != 0,
                          "H264 STREAM_CHANGE sets FORMAT_CHANGE flag");
                    IMFMediaType *new_mt = nullptr;
                    check(SUCCEEDED(mft->lpVtbl->GetOutputAvailableType(mft, 0, 0, &new_mt)) && new_mt != nullptr,
                          "H264 GetOutputAvailableType after resolution change");
                    UINT64 fsz = 0;
                    new_mt->lpVtbl->GetUINT64(new_mt, &MF_MT_FRAME_SIZE, &fsz);
                    check((UINT32)(fsz >> 32) == 96 && (UINT32)(fsz & 0xFFFFFFFFu) == 64,
                          "H264 resolution changed to 96x64");
                    check(SUCCEEDED(mft->lpVtbl->SetOutputType(mft, 0, new_mt, 0)), "H264 renegotiate 96x64 NV12");
                    new_mt->lpVtbl->Release(new_mt);
                    saw_stream_change = TRUE;
                    continue;
                }
                if (FAILED(hr) || !odb.pSample) {
                    all_hashes_ok = FALSE;
                    break;
                }
                LONGLONG out_pts = -1;
                check(SUCCEEDED(odb.pSample->lpVtbl->GetSampleTime(odb.pSample, &out_pts)) && out_pts > last_pts,
                      "H264 output PTS strictly monotonic (B-frames reordered)");
                last_pts = out_pts;
                DWORD nbytes = 0;
                UINT64 hval = hash_sample_bytes(odb.pSample, &nbytes);
                if (!saw_stream_change) {
                    if (got_a >= H264_A_COUNT || nbytes != 64 * 96 || hval != ref_a_nv12_hash[got_a])
                        all_hashes_ok = FALSE;
                    got_a++;
                } else {
                    if (got_b >= H264_B_COUNT || nbytes != 96 * 96 || hval != ref_b_nv12_hash[got_b])
                        all_hashes_ok = FALSE;
                    got_b++;
                }
                odb.pSample->lpVtbl->Release(odb.pSample);
            }
        }
    }

    /* Drain remaining buffered frames */
    check(SUCCEEDED(mft->lpVtbl->ProcessMessage(mft, MFT_MESSAGE_COMMAND_DRAIN, 0)), "H264 COMMAND_DRAIN");
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER odb = {};
        DWORD st = 0;
        hr = mft->lpVtbl->ProcessOutput(mft, 0, 1, &odb, &st);
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT)
            break;
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            IMFMediaType *new_mt = nullptr;
            mft->lpVtbl->GetOutputAvailableType(mft, 0, 0, &new_mt);
            mft->lpVtbl->SetOutputType(mft, 0, new_mt, 0);
            new_mt->lpVtbl->Release(new_mt);
            saw_stream_change = TRUE;
            continue;
        }
        if (FAILED(hr) || !odb.pSample) {
            all_hashes_ok = FALSE;
            break;
        }
        DWORD nbytes = 0;
        UINT64 hval = hash_sample_bytes(odb.pSample, &nbytes);
        if (!saw_stream_change) {
            if (got_a >= H264_A_COUNT || nbytes != 64 * 96 || hval != ref_a_nv12_hash[got_a])
                all_hashes_ok = FALSE;
            got_a++;
        } else {
            if (got_b >= H264_B_COUNT || nbytes != 96 * 96 || hval != ref_b_nv12_hash[got_b])
                all_hashes_ok = FALSE;
            got_b++;
        }
        odb.pSample->lpVtbl->Release(odb.pSample);
    }
    check(got_a == H264_A_COUNT && got_b == H264_B_COUNT && saw_stream_change && tested_too_small && all_hashes_ok,
          "H264 decoded all 10+6 frames byte-for-byte matching FFmpeg reference with B-frames + res-change");

    /* Test FLUSH (seek) + I420 output + corrupt packet recovery */
    check(SUCCEEDED(mft->lpVtbl->ProcessMessage(mft, MFT_MESSAGE_COMMAND_FLUSH, 0)), "H264 COMMAND_FLUSH");
    IMFMediaType *i420_mt = nullptr;
    check(SUCCEEDED(mft->lpVtbl->GetOutputAvailableType(mft, 0, 2, &i420_mt)) && i420_mt != nullptr,
          "H264 GetOutputAvailableType(2) I420");
    check(SUCCEEDED(mft->lpVtbl->SetOutputType(mft, 0, i420_mt, 0)), "H264 SetOutputType I420");
    i420_mt->lpVtbl->Release(i420_mt);

    /* Corrupt/truncated stream must fail cleanly without crashing */
    static const BYTE corrupt[24] = {0xFF, 0xEE, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06};
    IMFSample *bad_s = nullptr;
    make_input_sample(corrupt, sizeof(corrupt), FALSE, 0, 0, &bad_s);
    check(FAILED(mft->lpVtbl->ProcessInput(mft, 0, bad_s, 0)), "H264 corrupt packet returns error cleanly");
    bad_s->lpVtbl->Release(bad_s);

    /* Recover after FLUSH and decode 96x64 frame 0 in I420 */
    check(SUCCEEDED(mft->lpVtbl->ProcessMessage(mft, MFT_MESSAGE_COMMAND_FLUSH, 0)), "H264 FLUSH after corrupt packet");
    IMFSample *f0 = nullptr;
    make_input_sample(h264_b_blob + h264_b_off[0], h264_b_len[0], TRUE, 5000000LL, 333333LL, &f0);
    check(SUCCEEDED(mft->lpVtbl->ProcessInput(mft, 0, f0, 0)), "H264 ProcessInput after recovery");
    f0->lpVtbl->Release(f0);
    mft->lpVtbl->ProcessMessage(mft, MFT_MESSAGE_COMMAND_DRAIN, 0);
    MFT_OUTPUT_DATA_BUFFER odb = {};
    DWORD st = 0;
    hr = mft->lpVtbl->ProcessOutput(mft, 0, 1, &odb, &st);
    check(SUCCEEDED(hr) && odb.pSample != nullptr, "H264 I420 frame decoded after recovery");
    if (odb.pSample) {
        IMFMediaBuffer *b = nullptr;
        odb.pSample->lpVtbl->ConvertToContiguousBuffer(odb.pSample, &b);
        BYTE *p = nullptr;
        DWORD ml = 0, cl = 0;
        b->lpVtbl->Lock(b, &p, &ml, &cl);
        check(cl == 96 * 96 && fnv1a_update(fnv1a_init(), p, 96 * 64) == REF_B0_Y_HASH,
              "H264 I420 Y plane matches reference byte-for-byte");
        b->lpVtbl->Unlock(b);
        b->lpVtbl->Release(b);
        odb.pSample->lpVtbl->Release(odb.pSample);
    }

    mft->lpVtbl->Release(mft);
}

/* ------------------------------------------------------------------ 15B AAC MFT full decode test */

static void test_aac_mft_decode(void)
{
    /* 1. Raw AAC (HEAACWAVEINFO) -> PCM16 exact hash match + BUFFERTOOSMALL + FLUSH/seek */
    IMFTransform *mft = nullptr;
    HRESULT hr = CoCreateInstance(&CLSID_CMSAACDecMFT, nullptr, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&mft);
    check(SUCCEEDED(hr) && mft != nullptr, "AAC CoCreateInstance succeeds");
    if (!mft)
        return;

    IMFMediaType *in_mt = nullptr;
    MFCreateMediaType(&in_mt);
    in_mt->lpVtbl->SetGUID(in_mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    in_mt->lpVtbl->SetGUID(in_mt, &MF_MT_SUBTYPE, &MFAudioFormat_AAC);
    in_mt->lpVtbl->SetUINT32(in_mt, &MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    in_mt->lpVtbl->SetUINT32(in_mt, &MF_MT_AUDIO_NUM_CHANNELS, 2);
    in_mt->lpVtbl->SetUINT32(in_mt, &MF_MT_AAC_PAYLOAD_TYPE, 0);
    BYTE heaac[14] = {};
    heaac[12] = raw_aac_asc[0];
    heaac[13] = raw_aac_asc[1];
    in_mt->lpVtbl->SetBlob(in_mt, &MF_MT_USER_DATA, heaac, sizeof(heaac));
    check(SUCCEEDED(mft->lpVtbl->SetInputType(mft, 0, in_mt, 0)), "AAC SetInputType raw HEAACWAVEINFO 48k stereo");
    in_mt->lpVtbl->Release(in_mt);

    IMFMediaType *out_pcm = nullptr;
    check(SUCCEEDED(mft->lpVtbl->GetOutputAvailableType(mft, 0, 1, &out_pcm)) && out_pcm != nullptr,
          "AAC GetOutputAvailableType(1) PCM16");
    check(SUCCEEDED(mft->lpVtbl->SetOutputType(mft, 0, out_pcm, 0)), "AAC SetOutputType PCM16");
    out_pcm->lpVtbl->Release(out_pcm);

    UINT64 hash_s16 = fnv1a_init();
    DWORD total_s16 = 0;
    BOOL pts_ok = TRUE;
    for (UINT32 i = 0; i < RAW_AAC_STEREO_COUNT; i++) {
        IMFSample *in_s = nullptr;
        make_input_sample(raw_aac_stereo_blob + raw_aac_stereo_off[i], raw_aac_stereo_len[i], TRUE,
                          (LONGLONG)i * 213333LL, 0, &in_s);
        check(SUCCEEDED(mft->lpVtbl->ProcessInput(mft, 0, in_s, 0)), "AAC raw ProcessInput");
        in_s->lpVtbl->Release(in_s);
        MFT_OUTPUT_DATA_BUFFER odb = {};
        DWORD st = 0;
        hr = mft->lpVtbl->ProcessOutput(mft, 0, 1, &odb, &st);
        if (SUCCEEDED(hr) && odb.pSample) {
            LONGLONG pts = -1, dur = 0;
            odb.pSample->lpVtbl->GetSampleTime(odb.pSample, &pts);
            odb.pSample->lpVtbl->GetSampleDuration(odb.pSample, &dur);
            if (pts != (LONGLONG)i * 213333LL || dur != 213333LL)
                pts_ok = FALSE;
            IMFMediaBuffer *b = nullptr;
            odb.pSample->lpVtbl->ConvertToContiguousBuffer(odb.pSample, &b);
            BYTE *p = nullptr;
            DWORD ml = 0, cl = 0;
            b->lpVtbl->Lock(b, &p, &ml, &cl);
            hash_s16 = fnv1a_update(hash_s16, p, cl);
            total_s16 += cl;
            b->lpVtbl->Unlock(b);
            b->lpVtbl->Release(b);
            odb.pSample->lpVtbl->Release(odb.pSample);
        }
    }
    check(total_s16 == REF_STEREO_S16_BYTES && hash_s16 == REF_STEREO_S16_HASH && pts_ok,
          "AAC raw HEAACWAVEINFO PCM16 matches FFmpeg reference byte-for-byte with exact PTS/duration");

    /* Switch to ADTS stereo -> Float32 */
    IMFMediaType *adts_mt = nullptr;
    MFCreateMediaType(&adts_mt);
    adts_mt->lpVtbl->SetGUID(adts_mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    adts_mt->lpVtbl->SetGUID(adts_mt, &MF_MT_SUBTYPE, &MFAudioFormat_ADTS);
    adts_mt->lpVtbl->SetUINT32(adts_mt, &MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    adts_mt->lpVtbl->SetUINT32(adts_mt, &MF_MT_AUDIO_NUM_CHANNELS, 2);
    check(SUCCEEDED(mft->lpVtbl->SetInputType(mft, 0, adts_mt, 0)), "AAC SetInputType ADTS stereo");
    adts_mt->lpVtbl->Release(adts_mt);

    IMFMediaType *out_flt = nullptr;
    mft->lpVtbl->GetOutputAvailableType(mft, 0, 0, &out_flt);
    check(SUCCEEDED(mft->lpVtbl->SetOutputType(mft, 0, out_flt, 0)), "AAC SetOutputType Float32");
    out_flt->lpVtbl->Release(out_flt);

    UINT64 hash_f32 = fnv1a_init();
    DWORD total_f32 = 0;
    for (UINT32 i = 0; i < ADTS_STEREO_COUNT; i++) {
        IMFSample *in_s = nullptr;
        make_input_sample(adts_stereo_blob + adts_stereo_off[i], adts_stereo_len[i], TRUE, (LONGLONG)i * 213333LL, 0,
                          &in_s);
        mft->lpVtbl->ProcessInput(mft, 0, in_s, 0);
        in_s->lpVtbl->Release(in_s);
        MFT_OUTPUT_DATA_BUFFER odb = {};
        DWORD st = 0;
        if (SUCCEEDED(mft->lpVtbl->ProcessOutput(mft, 0, 1, &odb, &st)) && odb.pSample) {
            IMFMediaBuffer *b = nullptr;
            odb.pSample->lpVtbl->ConvertToContiguousBuffer(odb.pSample, &b);
            BYTE *p = nullptr;
            DWORD ml = 0, cl = 0;
            b->lpVtbl->Lock(b, &p, &ml, &cl);
            hash_f32 = fnv1a_update(hash_f32, p, cl);
            total_f32 += cl;
            b->lpVtbl->Unlock(b);
            b->lpVtbl->Release(b);
            odb.pSample->lpVtbl->Release(odb.pSample);
        }
    }
    check(total_f32 == REF_STEREO_F32_BYTES && hash_f32 == REF_STEREO_F32_HASH,
          "AAC ADTS stereo Float32 matches FFmpeg reference byte-for-byte");

    /* 5.1 (6-channel) ADTS -> Float32 + channel mask check */
    IMFMediaType *mt51 = nullptr;
    MFCreateMediaType(&mt51);
    mt51->lpVtbl->SetGUID(mt51, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    mt51->lpVtbl->SetGUID(mt51, &MF_MT_SUBTYPE, &MFAudioFormat_ADTS);
    mt51->lpVtbl->SetUINT32(mt51, &MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    mt51->lpVtbl->SetUINT32(mt51, &MF_MT_AUDIO_NUM_CHANNELS, 6);
    check(SUCCEEDED(mft->lpVtbl->SetInputType(mft, 0, mt51, 0)), "AAC SetInputType 5.1 ADTS");
    mt51->lpVtbl->Release(mt51);

    IMFMediaType *out51 = nullptr;
    mft->lpVtbl->GetOutputAvailableType(mft, 0, 0, &out51);
    UINT32 mask = 0;
    out51->lpVtbl->GetUINT32(out51, &MF_MT_AUDIO_CHANNEL_MASK, &mask);
    check(mask == 0x3Fu, "AAC 5.1 output type reports channel mask 0x3F");
    check(SUCCEEDED(mft->lpVtbl->SetOutputType(mft, 0, out51, 0)), "AAC SetOutputType 5.1 Float32");
    out51->lpVtbl->Release(out51);

    UINT64 hash_51 = fnv1a_init();
    DWORD total_51 = 0;
    for (UINT32 i = 0; i < ADTS_51_COUNT; i++) {
        IMFSample *in_s = nullptr;
        make_input_sample(adts_51_blob + adts_51_off[i], adts_51_len[i], TRUE, (LONGLONG)i * 213333LL, 0, &in_s);
        mft->lpVtbl->ProcessInput(mft, 0, in_s, 0);
        in_s->lpVtbl->Release(in_s);
        MFT_OUTPUT_DATA_BUFFER odb = {};
        DWORD st = 0;
        if (SUCCEEDED(mft->lpVtbl->ProcessOutput(mft, 0, 1, &odb, &st)) && odb.pSample) {
            IMFMediaBuffer *b = nullptr;
            odb.pSample->lpVtbl->ConvertToContiguousBuffer(odb.pSample, &b);
            BYTE *p = nullptr;
            DWORD ml = 0, cl = 0;
            b->lpVtbl->Lock(b, &p, &ml, &cl);
            hash_51 = fnv1a_update(hash_51, p, cl);
            total_51 += cl;
            b->lpVtbl->Unlock(b);
            b->lpVtbl->Release(b);
            odb.pSample->lpVtbl->Release(odb.pSample);
        }
    }
    check(total_51 == REF_51_F32_BYTES && hash_51 == REF_51_F32_HASH,
          "AAC 5.1 multi-channel Float32 matches FFmpeg reference byte-for-byte");

    mft->lpVtbl->Release(mft);
}

/* ------------------------------------------------------------------ 15C parallel instances */

static DWORD WINAPI parallel_mft_thread(void *param)
{
    UINT32 id = (UINT32)(ULONG_PTR)param;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    BOOL ok = TRUE;

    if (id % 2 == 0) {
        IMFTransform *mft = nullptr;
        if (FAILED(CoCreateInstance(&CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, &IID_IMFTransform,
                                    (void **)&mft)))
            ok = FALSE;
        if (ok) {
            IMFMediaType *in_mt = nullptr, *out_mt = nullptr;
            MFCreateMediaType(&in_mt);
            in_mt->lpVtbl->SetGUID(in_mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
            in_mt->lpVtbl->SetGUID(in_mt, &MF_MT_SUBTYPE, &MFVideoFormat_H264);
            in_mt->lpVtbl->SetUINT64(in_mt, &MF_MT_FRAME_SIZE, (64ULL << 32) | 64ULL);
            mft->lpVtbl->SetInputType(mft, 0, in_mt, 0);
            in_mt->lpVtbl->Release(in_mt);
            mft->lpVtbl->GetOutputAvailableType(mft, 0, 0, &out_mt);
            mft->lpVtbl->SetOutputType(mft, 0, out_mt, 0);
            out_mt->lpVtbl->Release(out_mt);

            UINT32 got = 0;
            for (UINT32 i = 0; i < H264_A_COUNT; i++) {
                IMFSample *s = nullptr;
                make_input_sample(h264_a_blob + h264_a_off[i], h264_a_len[i], TRUE, h264_a_pts[i], h264_a_dur[i], &s);
                mft->lpVtbl->ProcessInput(mft, 0, s, 0);
                s->lpVtbl->Release(s);
                for (;;) {
                    MFT_OUTPUT_DATA_BUFFER odb = {};
                    DWORD st = 0;
                    if (mft->lpVtbl->ProcessOutput(mft, 0, 1, &odb, &st) != S_OK)
                        break;
                    DWORD nb = 0;
                    UINT64 h = hash_sample_bytes(odb.pSample, &nb);
                    if (got >= H264_A_COUNT || nb != 64 * 96 || h != ref_a_nv12_hash[got])
                        ok = FALSE;
                    got++;
                    odb.pSample->lpVtbl->Release(odb.pSample);
                }
            }
            mft->lpVtbl->ProcessMessage(mft, MFT_MESSAGE_COMMAND_DRAIN, 0);
            for (;;) {
                MFT_OUTPUT_DATA_BUFFER odb = {};
                DWORD st = 0;
                if (mft->lpVtbl->ProcessOutput(mft, 0, 1, &odb, &st) != S_OK)
                    break;
                DWORD nb = 0;
                UINT64 h = hash_sample_bytes(odb.pSample, &nb);
                if (got >= H264_A_COUNT || nb != 64 * 96 || h != ref_a_nv12_hash[got])
                    ok = FALSE;
                got++;
                odb.pSample->lpVtbl->Release(odb.pSample);
            }
            if (got != H264_A_COUNT)
                ok = FALSE;
            mft->lpVtbl->Release(mft);
        }
    } else {
        IMFTransform *mft = nullptr;
        if (FAILED(CoCreateInstance(&CLSID_CMSAACDecMFT, nullptr, CLSCTX_INPROC_SERVER, &IID_IMFTransform,
                                    (void **)&mft)))
            ok = FALSE;
        if (ok) {
            IMFMediaType *in_mt = nullptr, *out_mt = nullptr;
            MFCreateMediaType(&in_mt);
            in_mt->lpVtbl->SetGUID(in_mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
            in_mt->lpVtbl->SetGUID(in_mt, &MF_MT_SUBTYPE, &MFAudioFormat_ADTS);
            in_mt->lpVtbl->SetUINT32(in_mt, &MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
            in_mt->lpVtbl->SetUINT32(in_mt, &MF_MT_AUDIO_NUM_CHANNELS, 2);
            mft->lpVtbl->SetInputType(mft, 0, in_mt, 0);
            in_mt->lpVtbl->Release(in_mt);
            mft->lpVtbl->GetOutputAvailableType(mft, 0, 0, &out_mt);
            mft->lpVtbl->SetOutputType(mft, 0, out_mt, 0);
            out_mt->lpVtbl->Release(out_mt);

            UINT64 h = fnv1a_init();
            DWORD tot = 0;
            for (UINT32 i = 0; i < ADTS_STEREO_COUNT; i++) {
                IMFSample *s = nullptr;
                make_input_sample(adts_stereo_blob + adts_stereo_off[i], adts_stereo_len[i], TRUE,
                                  (LONGLONG)i * 213333LL, 0, &s);
                mft->lpVtbl->ProcessInput(mft, 0, s, 0);
                s->lpVtbl->Release(s);
                MFT_OUTPUT_DATA_BUFFER odb = {};
                DWORD st = 0;
                if (mft->lpVtbl->ProcessOutput(mft, 0, 1, &odb, &st) == S_OK && odb.pSample) {
                    IMFMediaBuffer *b = nullptr;
                    odb.pSample->lpVtbl->ConvertToContiguousBuffer(odb.pSample, &b);
                    BYTE *p = nullptr;
                    DWORD ml = 0, cl = 0;
                    b->lpVtbl->Lock(b, &p, &ml, &cl);
                    h = fnv1a_update(h, p, cl);
                    tot += cl;
                    b->lpVtbl->Unlock(b);
                    b->lpVtbl->Release(b);
                    odb.pSample->lpVtbl->Release(odb.pSample);
                }
            }
            if (tot != REF_STEREO_F32_BYTES || h != REF_STEREO_F32_HASH)
                ok = FALSE;
            mft->lpVtbl->Release(mft);
        }
    }

    CoUninitialize();
    return ok ? 0 : 1;
}

static void test_parallel_instances(void)
{
    HANDLE threads[4];
    for (UINT32 i = 0; i < 4; i++)
        threads[i] = CreateThread(nullptr, 0, parallel_mft_thread, (void *)(ULONG_PTR)i, 0, nullptr);
    WaitForMultipleObjects(4, threads, TRUE, 30000);
    BOOL all_ok = TRUE;
    for (UINT32 i = 0; i < 4; i++) {
        DWORD code = 1;
        GetExitCodeThread(threads[i], &code);
        CloseHandle(threads[i]);
        if (code != 0)
            all_ok = FALSE;
    }
    check(all_ok, "15C 4 parallel H.264 + AAC MFT decode threads match exact reference hashes");
}

/* ------------------------------------------------------------------ 15C unsupported host path */

static void test_unsupported_mode(void)
{
    HANDLE h = CreateFileW(MIME_CODEC_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    check(h != INVALID_HANDLE_VALUE, "15C-no-ffmpeg device opens");
    if (h != INVALID_HANDLE_VALUE) {
        ULONG caps = 0xDEADBEEFu;
        DWORD got = 0;
        BOOL ok = DeviceIoControl(h, IOCTL_MIME_CODEC_CAPS, nullptr, 0, &caps, sizeof(caps), &got, nullptr);
        check(!ok && GetLastError() == ERROR_NOT_SUPPORTED,
              "15C-no-ffmpeg IOCTL_MIME_CODEC_CAPS returns ERROR_NOT_SUPPORTED");
        CloseHandle(h);
    }

    MFT_REGISTER_TYPE_INFO in_h264 = {MFMediaType_Video, MFVideoFormat_H264};
    MFT_REGISTER_TYPE_INFO in_aac = {MFMediaType_Audio, MFAudioFormat_AAC};
    IMFActivate **acts = nullptr;
    UINT32 count = 99;
    check(SUCCEEDED(MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_ALL, &in_h264, nullptr, &acts, &count)) &&
              count == 0 && acts == nullptr,
          "15C-no-ffmpeg MFTEnumEx hides unavailable H.264 MFT");
    count = 99;
    check(SUCCEEDED(MFTEnumEx(MFT_CATEGORY_AUDIO_DECODER, MFT_ENUM_FLAG_ALL, &in_aac, nullptr, &acts, &count)) &&
              count == 0 && acts == nullptr,
          "15C-no-ffmpeg MFTEnumEx hides unavailable AAC MFT");

    IMFTransform *mft = nullptr;
    if (SUCCEEDED(CoCreateInstance(&CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, &IID_IMFTransform,
                                   (void **)&mft)) &&
        mft) {
        IMFMediaType *mt = nullptr;
        MFCreateMediaType(&mt);
        mt->lpVtbl->SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
        mt->lpVtbl->SetGUID(mt, &MF_MT_SUBTYPE, &MFVideoFormat_H264);
        HRESULT hr = mft->lpVtbl->SetInputType(mft, 0, mt, 0);
        check(hr == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED),
              "15C-no-ffmpeg direct H.264 SetInputType returns HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)");
        mt->lpVtbl->Release(mt);
        mft->lpVtbl->Release(mft);
    } else {
        check(FALSE, "15C-no-ffmpeg direct H.264 CoCreateInstance");
    }
}

void mainCRTStartup(void)
{
    check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), "CoInitializeEx succeeds");
    check(SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET)), "MFStartup succeeds");

    if (cmdline_has("--expect-unsupported")) {
        test_unsupported_mode();
    } else {
        test_device_ownership_and_cleanup();
        test_mft_enum_and_hardware_priority();
        test_h264_mft_decode();
        test_aac_mft_decode();
        test_parallel_instances();
    }

    MFShutdown();
    CoUninitialize();
    if (!g_failures)
        check(TRUE, "REGRESSION PASS batch15-mf-codec-contract");
    ExitProcess(g_failures ? 1 : 0);
}
