/*
 * Host H.264 and AAC software decoding behind MIME_HC_CODEC for Mime's Media Foundation
 * transforms (msmpeg2vdec.dll and MSAudDecMFT.dll).
 *
 * Adapted from upstream 8bd00a10 with:
 * - lazy runtime dlopen() of libavcodec/libavutil/libswresample/libswscale on first
 *   MIME_HC_CODEC hypercall (zero DT_NEEDED/RSS/startup overhead on non-media workloads)
 * - per-slot locking for concurrent instances
 * - real capability probing (MIME_CODEC_OP_QUERY_CAPS)
 * - dynamic output format switching (MIME_CODEC_OP_SET_OUTPUT)
 * - AV_NOPTS_VALUE / B-frame PTS propagation, post-drain reuse, and safe linesize/channel-layout handling
 */
#include "codec.h"

#include <mime/codec.h>

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef MIME_HAS_FFMPEG
#include <dlfcn.h>
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

typedef struct FfmpegApi {
    bool tried;
    bool ok;
    void *h_avcodec;
    void *h_avutil;
    void *h_swresample;
    void *h_swscale;

    const AVCodec *(*avcodec_find_decoder)(enum AVCodecID id);
    AVCodecContext *(*avcodec_alloc_context3)(const AVCodec *codec);
    int (*avcodec_open2)(AVCodecContext *avctx, const AVCodec *codec, AVDictionary **options);
    void (*avcodec_free_context)(AVCodecContext **avctx);
    void (*avcodec_flush_buffers)(AVCodecContext *avctx);
    int (*avcodec_send_packet)(AVCodecContext *avctx, const AVPacket *avpkt);
    int (*avcodec_receive_frame)(AVCodecContext *avctx, AVFrame *frame);
    AVPacket *(*av_packet_alloc)(void);
    void (*av_packet_free)(AVPacket **pkt);
    void (*av_packet_unref)(AVPacket *pkt);

    AVFrame *(*av_frame_alloc)(void);
    void (*av_frame_free)(AVFrame **frame);
    void (*av_frame_unref)(AVFrame *frame);
    void *(*av_mallocz)(size_t size);
    void (*av_channel_layout_default)(AVChannelLayout *ch_layout, int nb_channels);
    void (*av_channel_layout_uninit)(AVChannelLayout *channel_layout);

    int (*swr_alloc_set_opts2)(SwrContext **ps, const AVChannelLayout *out_ch_layout, enum AVSampleFormat out_sample_fmt,
                               int out_sample_rate, const AVChannelLayout *in_ch_layout,
                               enum AVSampleFormat in_sample_fmt, int in_sample_rate, int log_offset, void *log_ctx);
    int (*swr_init)(SwrContext *s);
    int (*swr_convert)(SwrContext *s, uint8_t *const *out, int out_count, const uint8_t *const *in, int in_count);
    void (*swr_free)(SwrContext **s);

    struct SwsContext *(*sws_getContext)(int srcW, int srcH, enum AVPixelFormat srcFormat, int dstW, int dstH,
                                         enum AVPixelFormat dstFormat, int flags, SwsFilter *srcFilter,
                                         SwsFilter *dstFilter, const double *param);
    int (*sws_scale)(struct SwsContext *c, const uint8_t *const srcSlice[], const int srcStride[], int srcSliceY,
                     int srcSliceH, uint8_t *const dst[], const int dstStride[]);
    void (*sws_freeContext)(struct SwsContext *swsContext);
} FfmpegApi;

static FfmpegApi g_ff;
static pthread_mutex_t g_ff_lock = PTHREAD_MUTEX_INITIALIZER;

static void *open_soname(const char *base, int major)
{
    char name[96];
    snprintf(name, sizeof(name), "%s.so.%d", base, major);
    void *h = dlopen(name, RTLD_LAZY | RTLD_LOCAL);
    if (!h) {
        snprintf(name, sizeof(name), "%s.so", base);
        h = dlopen(name, RTLD_LAZY | RTLD_LOCAL);
    }
    return h;
}

static bool ffmpeg_ensure_loaded(void)
{
    pthread_mutex_lock(&g_ff_lock);
    if (g_ff.tried) {
        bool ok = g_ff.ok;
        pthread_mutex_unlock(&g_ff_lock);
        return ok;
    }
    g_ff.tried = true;

    const char *disable = getenv("MIME_DISABLE_FFMPEG");
    if (disable && disable[0] && strcmp(disable, "0") != 0) {
        pthread_mutex_unlock(&g_ff_lock);
        return false;
    }

    g_ff.h_avutil = open_soname("libavutil", LIBAVUTIL_VERSION_MAJOR);
    g_ff.h_avcodec = open_soname("libavcodec", LIBAVCODEC_VERSION_MAJOR);
    g_ff.h_swresample = open_soname("libswresample", LIBSWRESAMPLE_VERSION_MAJOR);
    g_ff.h_swscale = open_soname("libswscale", LIBSWSCALE_VERSION_MAJOR);
    if (!g_ff.h_avutil || !g_ff.h_avcodec || !g_ff.h_swresample || !g_ff.h_swscale)
        goto fail;

#define LOAD_SYM(handle, field)                                                                                        \
    do {                                                                                                               \
        *(void **)(&g_ff.field) = dlsym((handle), #field);                                                             \
        if (!g_ff.field)                                                                                               \
            goto fail;                                                                                                 \
    } while (0)

    LOAD_SYM(g_ff.h_avcodec, avcodec_find_decoder);
    LOAD_SYM(g_ff.h_avcodec, avcodec_alloc_context3);
    LOAD_SYM(g_ff.h_avcodec, avcodec_open2);
    LOAD_SYM(g_ff.h_avcodec, avcodec_free_context);
    LOAD_SYM(g_ff.h_avcodec, avcodec_flush_buffers);
    LOAD_SYM(g_ff.h_avcodec, avcodec_send_packet);
    LOAD_SYM(g_ff.h_avcodec, avcodec_receive_frame);
    LOAD_SYM(g_ff.h_avcodec, av_packet_alloc);
    LOAD_SYM(g_ff.h_avcodec, av_packet_free);
    LOAD_SYM(g_ff.h_avcodec, av_packet_unref);

    LOAD_SYM(g_ff.h_avutil, av_frame_alloc);
    LOAD_SYM(g_ff.h_avutil, av_frame_free);
    LOAD_SYM(g_ff.h_avutil, av_frame_unref);
    LOAD_SYM(g_ff.h_avutil, av_mallocz);
    LOAD_SYM(g_ff.h_avutil, av_channel_layout_default);
    LOAD_SYM(g_ff.h_avutil, av_channel_layout_uninit);

    LOAD_SYM(g_ff.h_swresample, swr_alloc_set_opts2);
    LOAD_SYM(g_ff.h_swresample, swr_init);
    LOAD_SYM(g_ff.h_swresample, swr_convert);
    LOAD_SYM(g_ff.h_swresample, swr_free);

    LOAD_SYM(g_ff.h_swscale, sws_getContext);
    LOAD_SYM(g_ff.h_swscale, sws_scale);
    LOAD_SYM(g_ff.h_swscale, sws_freeContext);
#undef LOAD_SYM

    g_ff.ok = true;
    pthread_mutex_unlock(&g_ff_lock);
    return true;

fail:
    if (g_ff.h_swscale)
        dlclose(g_ff.h_swscale);
    if (g_ff.h_swresample)
        dlclose(g_ff.h_swresample);
    if (g_ff.h_avcodec)
        dlclose(g_ff.h_avcodec);
    if (g_ff.h_avutil)
        dlclose(g_ff.h_avutil);
    memset(&g_ff, 0, sizeof(g_ff));
    g_ff.tried = true;
    pthread_mutex_unlock(&g_ff_lock);
    return false;
}

typedef struct CodecSlot {
    pthread_mutex_t lock;
    bool used;
    bool eof_reached;
    bool has_frame;
    uint32_t codec_id;
    uint32_t out_format;
    AVCodecContext *ctx;
    AVFrame *frame;
    AVPacket *pkt;
    SwrContext *swr;
    struct SwsContext *sws;
    int sws_w, sws_h, sws_in_fmt, sws_out_fmt;
    int swr_in_rate, swr_in_ch, swr_in_fmt, swr_out_fmt;
    uint64_t swr_in_mask;

    uint8_t *in_buf;
    size_t in_len;
    size_t in_cap;

    uint8_t *out_buf;
    size_t out_len;
    size_t out_cap;

    uint32_t last_w, last_h;
    uint32_t last_sr, last_ch;
} CodecSlot;

static pthread_once_t g_codec_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_codec_table_lock = PTHREAD_MUTEX_INITIALIZER;
static CodecSlot g_slots[MIME_CODEC_MAX_SLOTS];

static void codec_init_once(void)
{
    for (uint32_t i = 0; i < MIME_CODEC_MAX_SLOTS; i++)
        pthread_mutex_init(&g_slots[i].lock, nullptr);
}

static void slot_clear_state(CodecSlot *s)
{
    if (s->sws) {
        g_ff.sws_freeContext(s->sws);
        s->sws = nullptr;
    }
    if (s->swr)
        g_ff.swr_free(&s->swr);
    if (s->pkt)
        g_ff.av_packet_free(&s->pkt);
    if (s->frame)
        g_ff.av_frame_free(&s->frame);
    if (s->ctx)
        g_ff.avcodec_free_context(&s->ctx);
    free(s->in_buf);
    free(s->out_buf);
    s->in_buf = nullptr;
    s->in_len = 0;
    s->in_cap = 0;
    s->out_buf = nullptr;
    s->out_len = 0;
    s->out_cap = 0;
    s->sws_w = s->sws_h = s->sws_in_fmt = s->sws_out_fmt = 0;
    s->swr_in_rate = s->swr_in_ch = s->swr_in_fmt = s->swr_out_fmt = 0;
    s->swr_in_mask = 0;
    s->last_w = s->last_h = s->last_sr = s->last_ch = 0;
    s->codec_id = 0;
    s->out_format = 0;
    s->eof_reached = false;
    s->has_frame = false;
    s->used = false;
}

static bool ensure_buf(uint8_t **buf, size_t *cap, size_t need)
{
    if (need <= *cap)
        return true;
    size_t ncap = *cap ? *cap : 65536u;
    while (ncap < need) {
        if (ncap > (SIZE_MAX / 2u))
            return false;
        ncap *= 2u;
    }
    uint8_t *p = realloc(*buf, ncap);
    if (!p)
        return false;
    *buf = p;
    *cap = ncap;
    return true;
}

static bool convert_video_frame(CodecSlot *s, const AVFrame *f, uint32_t *stride_out)
{
    if (f->width <= 0 || f->height <= 0 || f->width > 8192 || f->height > 8192)
        return false;
    uint32_t w = (uint32_t)f->width;
    uint32_t h = (uint32_t)f->height;
    uint32_t uv_h = (h + 1u) / 2u;
    bool want_i420 = (s->out_format == MIME_CODEC_OUT_VIDEO_I420);

    if (want_i420) {
        uint32_t cw = (w + 1u) / 2u;
        size_t y_size = (size_t)w * h;
        size_t uv_size = (size_t)cw * uv_h;
        size_t total = y_size + 2u * uv_size;
        if (total > MIME_CODEC_MAX_FRAME_BYTES || !ensure_buf(&s->out_buf, &s->out_cap, total))
            return false;
        uint8_t *dst_y = s->out_buf;
        uint8_t *dst_u = dst_y + y_size;
        uint8_t *dst_v = dst_u + uv_size;

        if (f->format == AV_PIX_FMT_YUV420P) {
            for (uint32_t y = 0; y < h; y++)
                memcpy(dst_y + (size_t)y * w, f->data[0] + (ptrdiff_t)y * f->linesize[0], w);
            for (uint32_t y = 0; y < uv_h; y++) {
                memcpy(dst_u + (size_t)y * cw, f->data[1] + (ptrdiff_t)y * f->linesize[1], cw);
                memcpy(dst_v + (size_t)y * cw, f->data[2] + (ptrdiff_t)y * f->linesize[2], cw);
            }
        } else {
            if (!s->sws || s->sws_w != (int)w || s->sws_h != (int)h || s->sws_in_fmt != f->format ||
                s->sws_out_fmt != AV_PIX_FMT_YUV420P) {
                if (s->sws)
                    g_ff.sws_freeContext(s->sws);
                s->sws = g_ff.sws_getContext((int)w, (int)h, (enum AVPixelFormat)f->format, (int)w, (int)h,
                                             AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr);
                if (!s->sws)
                    return false;
                s->sws_w = (int)w;
                s->sws_h = (int)h;
                s->sws_in_fmt = f->format;
                s->sws_out_fmt = AV_PIX_FMT_YUV420P;
            }
            uint8_t *dst_planes[4] = {dst_y, dst_u, dst_v, nullptr};
            int dst_strides[4] = {(int)w, (int)cw, (int)cw, 0};
            if (g_ff.sws_scale(s->sws, (const uint8_t *const *)f->data, f->linesize, 0, (int)h, dst_planes,
                               dst_strides) <= 0)
                return false;
        }
        s->out_len = total;
        *stride_out = w;
        return true;
    }

    uint32_t stride = (w + 1u) & ~1u;
    size_t y_size = (size_t)stride * h;
    size_t uv_size = (size_t)stride * uv_h;
    size_t total = y_size + uv_size;
    if (total > MIME_CODEC_MAX_FRAME_BYTES || !ensure_buf(&s->out_buf, &s->out_cap, total))
        return false;
    uint8_t *dst_y = s->out_buf;
    uint8_t *dst_uv = dst_y + y_size;

    if (f->format == AV_PIX_FMT_NV12) {
        for (uint32_t y = 0; y < h; y++) {
            uint8_t *dy = dst_y + (size_t)y * stride;
            memcpy(dy, f->data[0] + (ptrdiff_t)y * f->linesize[0], w);
            if (stride > w)
                dy[w] = dy[w - 1u];
        }
        uint32_t uv_bytes = ((w + 1u) / 2u) * 2u;
        for (uint32_t y = 0; y < uv_h; y++)
            memcpy(dst_uv + (size_t)y * stride, f->data[1] + (ptrdiff_t)y * f->linesize[1], uv_bytes);
    } else if (f->format == AV_PIX_FMT_YUV420P) {
        for (uint32_t y = 0; y < h; y++) {
            uint8_t *dy = dst_y + (size_t)y * stride;
            memcpy(dy, f->data[0] + (ptrdiff_t)y * f->linesize[0], w);
            if (stride > w)
                dy[w] = dy[w - 1u];
        }
        uint32_t cw = (w + 1u) / 2u;
        for (uint32_t y = 0; y < uv_h; y++) {
            const uint8_t *u = f->data[1] + (ptrdiff_t)y * f->linesize[1];
            const uint8_t *v = f->data[2] + (ptrdiff_t)y * f->linesize[2];
            uint8_t *d = dst_uv + (size_t)y * stride;
            for (uint32_t x = 0; x < cw; x++) {
                d[x * 2u] = u[x];
                d[x * 2u + 1u] = v[x];
            }
        }
    } else {
        if (!s->sws || s->sws_w != (int)w || s->sws_h != (int)h || s->sws_in_fmt != f->format ||
            s->sws_out_fmt != AV_PIX_FMT_NV12) {
            if (s->sws)
                g_ff.sws_freeContext(s->sws);
            s->sws = g_ff.sws_getContext((int)w, (int)h, (enum AVPixelFormat)f->format, (int)w, (int)h,
                                         AV_PIX_FMT_NV12, SWS_BILINEAR, nullptr, nullptr, nullptr);
            if (!s->sws)
                return false;
            s->sws_w = (int)w;
            s->sws_h = (int)h;
            s->sws_in_fmt = f->format;
            s->sws_out_fmt = AV_PIX_FMT_NV12;
        }
        uint8_t *dst_planes[4] = {dst_y, dst_uv, nullptr, nullptr};
        int dst_strides[4] = {(int)stride, (int)stride, 0, 0};
        if (g_ff.sws_scale(s->sws, (const uint8_t *const *)f->data, f->linesize, 0, (int)h, dst_planes,
                           dst_strides) <= 0)
            return false;
    }
    s->out_len = total;
    *stride_out = stride;
    return true;
}

static bool convert_audio_pcm(CodecSlot *s, const AVFrame *f)
{
    int sr = f->sample_rate > 0 ? f->sample_rate : (int)s->last_sr;
    int ch = f->ch_layout.nb_channels > 0 ? f->ch_layout.nb_channels : (int)s->last_ch;
    if (sr <= 0 || ch <= 0 || ch > 8 || f->nb_samples <= 0)
        return false;
    bool out_float = (s->out_format == MIME_CODEC_OUT_AUDIO_FLOAT);
    enum AVSampleFormat dst_fmt = out_float ? AV_SAMPLE_FMT_FLT : AV_SAMPLE_FMT_S16;
    size_t bps = out_float ? 4u : 2u;
    size_t total = (size_t)f->nb_samples * (size_t)ch * bps;
    if (total > MIME_CODEC_MAX_FRAME_BYTES || !ensure_buf(&s->out_buf, &s->out_cap, total))
        return false;

    AVChannelLayout default_layout;
    g_ff.av_channel_layout_default(&default_layout, ch);
    const AVChannelLayout *in_layout =
        (f->ch_layout.order != AV_CHANNEL_ORDER_UNSPEC && f->ch_layout.nb_channels == ch) ? &f->ch_layout
                                                                                         : &default_layout;
    uint64_t in_mask = (in_layout->order == AV_CHANNEL_ORDER_NATIVE) ? in_layout->u.mask : 0;

    if (!s->swr || s->swr_in_rate != sr || s->swr_in_ch != ch || s->swr_in_fmt != f->format ||
        s->swr_out_fmt != (int)dst_fmt || s->swr_in_mask != in_mask) {
        if (s->swr)
            g_ff.swr_free(&s->swr);
        int rc = g_ff.swr_alloc_set_opts2(&s->swr, &default_layout, dst_fmt, sr, in_layout,
                                          (enum AVSampleFormat)f->format, sr, 0, nullptr);
        if (rc < 0 || !s->swr || g_ff.swr_init(s->swr) < 0) {
            g_ff.swr_free(&s->swr);
            g_ff.av_channel_layout_uninit(&default_layout);
            return false;
        }
        s->swr_in_rate = sr;
        s->swr_in_ch = ch;
        s->swr_in_fmt = f->format;
        s->swr_out_fmt = (int)dst_fmt;
        s->swr_in_mask = in_mask;
    }
    g_ff.av_channel_layout_uninit(&default_layout);

    uint8_t *out_planes[1] = {s->out_buf};
    int got = g_ff.swr_convert(s->swr, out_planes, f->nb_samples, (const uint8_t *const *)f->extended_data,
                               f->nb_samples);
    if (got < 0)
        return false;
    s->out_len = (size_t)got * (size_t)ch * bps;
    return true;
}

static uint32_t probe_caps(void)
{
    uint32_t caps = 0;
    if (g_ff.avcodec_find_decoder(AV_CODEC_ID_H264))
        caps |= MIME_CODEC_CAP_H264;
    if (g_ff.avcodec_find_decoder(AV_CODEC_ID_AAC))
        caps |= MIME_CODEC_CAP_AAC;
    return caps;
}

uint64_t mime_codec_hcall(MimeVm *vm, const uint64_t regs[8], uint64_t *value)
{
    pthread_once(&g_codec_once, codec_init_once);
    uint64_t op = regs[1];
    *value = 0;

    if (!ffmpeg_ensure_loaded())
        return MIME_HC_STATUS_UNSUPPORTED;

    if (op == MIME_CODEC_OP_QUERY_CAPS) {
        uint32_t caps = probe_caps();
        *value = caps;
        return caps ? MIME_HC_STATUS_OK : MIME_HC_STATUS_UNSUPPORTED;
    }

    if (op == MIME_CODEC_OP_OPEN) {
        uint64_t cfg_pa = regs[2], cfg_len = regs[3];
        if (cfg_len < sizeof(MimeCodecConfig) || cfg_len > 65536u)
            return MIME_HC_STATUS_INVALID;
        const uint8_t *raw = mime_vm_phys(vm, cfg_pa, (size_t)cfg_len);
        if (!raw)
            return MIME_HC_STATUS_INVALID;
        MimeCodecConfig cfg;
        memcpy(&cfg, raw, sizeof(cfg));
        if (cfg.extradata_len > cfg_len - sizeof(cfg))
            return MIME_HC_STATUS_INVALID;

        enum AVCodecID cid = cfg.codec_id == MIME_CODEC_ID_H264 ? AV_CODEC_ID_H264
                             : cfg.codec_id == MIME_CODEC_ID_AAC ? AV_CODEC_ID_AAC
                                                                 : AV_CODEC_ID_NONE;
        if (cid == AV_CODEC_ID_NONE)
            return MIME_HC_STATUS_UNSUPPORTED;
        if (cfg.codec_id == MIME_CODEC_ID_H264 && cfg.out_format != MIME_CODEC_OUT_DEFAULT &&
            cfg.out_format != MIME_CODEC_OUT_VIDEO_I420)
            return MIME_HC_STATUS_INVALID;
        if (cfg.codec_id == MIME_CODEC_ID_AAC && cfg.out_format != MIME_CODEC_OUT_DEFAULT &&
            cfg.out_format != MIME_CODEC_OUT_AUDIO_FLOAT)
            return MIME_HC_STATUS_INVALID;
        if (cfg.codec_id == MIME_CODEC_ID_AAC && cfg.channels > 8u)
            return MIME_HC_STATUS_INVALID;

        const AVCodec *codec = g_ff.avcodec_find_decoder(cid);
        if (!codec)
            return MIME_HC_STATUS_UNSUPPORTED;

        AVCodecContext *ctx = g_ff.avcodec_alloc_context3(codec);
        AVFrame *frame = g_ff.av_frame_alloc();
        AVPacket *pkt = g_ff.av_packet_alloc();
        if (!ctx || !frame || !pkt) {
            g_ff.av_packet_free(&pkt);
            g_ff.av_frame_free(&frame);
            g_ff.avcodec_free_context(&ctx);
            return MIME_HC_STATUS_NO_MEMORY;
        }
        if (cid == AV_CODEC_ID_H264) {
            ctx->width = (int)cfg.width;
            ctx->height = (int)cfg.height;
            ctx->thread_count = 4;
            ctx->thread_type = FF_THREAD_SLICE;
        } else {
            ctx->sample_rate = cfg.sample_rate ? (int)cfg.sample_rate : 48000;
            int ch = cfg.channels ? (int)cfg.channels : 2;
            g_ff.av_channel_layout_default(&ctx->ch_layout, ch);
        }
        if (cfg.extradata_len > 0) {
            ctx->extradata = g_ff.av_mallocz((size_t)cfg.extradata_len + AV_INPUT_BUFFER_PADDING_SIZE);
            if (!ctx->extradata) {
                g_ff.av_packet_free(&pkt);
                g_ff.av_frame_free(&frame);
                g_ff.avcodec_free_context(&ctx);
                return MIME_HC_STATUS_NO_MEMORY;
            }
            memcpy(ctx->extradata, raw + sizeof(cfg), cfg.extradata_len);
            ctx->extradata_size = (int)cfg.extradata_len;
        }
        if (g_ff.avcodec_open2(ctx, codec, nullptr) < 0) {
            g_ff.av_packet_free(&pkt);
            g_ff.av_frame_free(&frame);
            g_ff.avcodec_free_context(&ctx);
            return MIME_HC_STATUS_IO_ERROR;
        }

        uint32_t handle = 0;
        pthread_mutex_lock(&g_codec_table_lock);
        for (uint32_t i = 0; i < MIME_CODEC_MAX_SLOTS; i++) {
            if (!g_slots[i].used) {
                CodecSlot *s = &g_slots[i];
                pthread_mutex_lock(&s->lock);
                s->used = true;
                s->eof_reached = false;
                s->has_frame = false;
                s->codec_id = cfg.codec_id;
                s->out_format = cfg.out_format;
                s->ctx = ctx;
                s->frame = frame;
                s->pkt = pkt;
                s->swr = nullptr;
                s->sws = nullptr;
                s->sws_w = s->sws_h = s->sws_in_fmt = s->sws_out_fmt = 0;
                s->swr_in_rate = s->swr_in_ch = s->swr_in_fmt = s->swr_out_fmt = 0;
                s->swr_in_mask = 0;
                s->in_buf = nullptr;
                s->in_len = s->in_cap = 0;
                s->out_buf = nullptr;
                s->out_len = s->out_cap = 0;
                s->last_w = cfg.width;
                s->last_h = cfg.height;
                s->last_sr = cfg.sample_rate ? cfg.sample_rate : 48000u;
                s->last_ch = cfg.channels ? cfg.channels : 2u;
                pthread_mutex_unlock(&s->lock);
                handle = i + 1u;
                break;
            }
        }
        pthread_mutex_unlock(&g_codec_table_lock);
        if (!handle) {
            g_ff.av_packet_free(&pkt);
            g_ff.av_frame_free(&frame);
            g_ff.avcodec_free_context(&ctx);
            return MIME_HC_STATUS_NO_MEMORY;
        }
        *value = handle;
        return MIME_HC_STATUS_OK;
    }

    uint64_t handle = regs[2];
    if (handle == 0 || handle > MIME_CODEC_MAX_SLOTS)
        return MIME_HC_STATUS_INVALID;

    CodecSlot *s = &g_slots[handle - 1u];

    if (op == MIME_CODEC_OP_CLOSE) {
        pthread_mutex_lock(&g_codec_table_lock);
        pthread_mutex_lock(&s->lock);
        if (!s->used) {
            pthread_mutex_unlock(&s->lock);
            pthread_mutex_unlock(&g_codec_table_lock);
            return MIME_HC_STATUS_NOT_FOUND;
        }
        slot_clear_state(s);
        pthread_mutex_unlock(&s->lock);
        pthread_mutex_unlock(&g_codec_table_lock);
        return MIME_HC_STATUS_OK;
    }

    pthread_mutex_lock(&s->lock);
    if (!s->used) {
        pthread_mutex_unlock(&s->lock);
        return MIME_HC_STATUS_NOT_FOUND;
    }

    uint64_t status = MIME_HC_STATUS_OK;
    switch (op) {
    case MIME_CODEC_OP_FLUSH:
        g_ff.avcodec_flush_buffers(s->ctx);
        if (s->swr) {
            g_ff.swr_free(&s->swr);
            s->swr_in_rate = s->swr_in_ch = s->swr_in_fmt = s->swr_out_fmt = 0;
            s->swr_in_mask = 0;
        }
        g_ff.av_frame_unref(s->frame);
        s->in_len = 0;
        s->out_len = 0;
        s->eof_reached = false;
        s->has_frame = false;
        break;
    case MIME_CODEC_OP_DRAIN: {
        int rc = g_ff.avcodec_send_packet(s->ctx, nullptr);
        if (rc < 0 && rc != AVERROR_EOF && rc != AVERROR(EAGAIN))
            status = MIME_HC_STATUS_IO_ERROR;
        break;
    }
    case MIME_CODEC_OP_SET_OUTPUT: {
        uint32_t out_fmt = (uint32_t)regs[3];
        if (s->codec_id == MIME_CODEC_ID_H264 && out_fmt != MIME_CODEC_OUT_DEFAULT &&
            out_fmt != MIME_CODEC_OUT_VIDEO_I420) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        if (s->codec_id == MIME_CODEC_ID_AAC && out_fmt != MIME_CODEC_OUT_DEFAULT &&
            out_fmt != MIME_CODEC_OUT_AUDIO_FLOAT) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        if (s->out_format != out_fmt) {
            s->out_format = out_fmt;
            if (s->has_frame) {
                uint32_t dummy_stride = 0;
                bool ok = (s->codec_id == MIME_CODEC_ID_H264) ? convert_video_frame(s, s->frame, &dummy_stride)
                                                              : convert_audio_pcm(s, s->frame);
                if (!ok)
                    status = MIME_HC_STATUS_IO_ERROR;
            }
        }
        *value = (uint64_t)s->out_len;
        break;
    }
    case MIME_CODEC_OP_SEND_CHUNK: {
        uint64_t data_pa = regs[3], len = regs[4], reset = regs[5];
        if (reset)
            s->in_len = 0;
        if (len > 0) {
            if (len > MIME_CODEC_MAX_PACKET || s->in_len + len > MIME_CODEC_MAX_PACKET) {
                status = MIME_HC_STATUS_NO_MEMORY;
                break;
            }
            const uint8_t *src = mime_vm_phys(vm, data_pa, (size_t)len);
            if (!src) {
                status = MIME_HC_STATUS_INVALID;
                break;
            }
            if (!ensure_buf(&s->in_buf, &s->in_cap, s->in_len + (size_t)len + AV_INPUT_BUFFER_PADDING_SIZE)) {
                status = MIME_HC_STATUS_NO_MEMORY;
                break;
            }
            memcpy(s->in_buf + s->in_len, src, (size_t)len);
            s->in_len += (size_t)len;
        }
        *value = s->in_len;
        break;
    }
    case MIME_CODEC_OP_SEND_COMMIT: {
        int64_t pts = (int64_t)regs[3];
        int64_t duration = (int64_t)regs[4];
        uint64_t flags = regs[5];
        if (s->in_len == 0) {
            *value = 0;
            break;
        }
        if (s->eof_reached) {
            g_ff.avcodec_flush_buffers(s->ctx);
            s->eof_reached = false;
        }
        memset(s->in_buf + s->in_len, 0, AV_INPUT_BUFFER_PADDING_SIZE);
        g_ff.av_packet_unref(s->pkt);
        s->pkt->data = s->in_buf;
        s->pkt->size = (int)s->in_len;
        s->pkt->pts = (flags & MIME_CODEC_SEND_HAS_PTS) ? pts : AV_NOPTS_VALUE;
        s->pkt->dts = AV_NOPTS_VALUE;
        s->pkt->duration = duration;
        int rc = g_ff.avcodec_send_packet(s->ctx, s->pkt);
        if (rc == 0) {
            s->in_len = 0;
            *value = 0;
        } else if (rc == AVERROR(EAGAIN)) {
            *value = 1;
        } else {
            s->in_len = 0;
            status = MIME_HC_STATUS_IO_ERROR;
        }
        break;
    }
    case MIME_CODEC_OP_RECV: {
        uint64_t info_pa = regs[3];
        MimeCodecFrameInfo *out = (MimeCodecFrameInfo *)mime_vm_phys(vm, info_pa, sizeof(MimeCodecFrameInfo));
        if (!out) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        g_ff.av_frame_unref(s->frame);
        s->has_frame = false;
        int rc = g_ff.avcodec_receive_frame(s->ctx, s->frame);
        if (rc == AVERROR(EAGAIN)) {
            *value = MIME_CODEC_RECV_NEED_MORE;
            break;
        }
        if (rc == AVERROR_EOF) {
            s->eof_reached = true;
            *value = MIME_CODEC_RECV_EOF;
            break;
        }
        if (rc < 0) {
            status = MIME_HC_STATUS_IO_ERROR;
            break;
        }
        s->has_frame = true;
        MimeCodecFrameInfo info = {};
        int64_t pts = s->frame->pts != AV_NOPTS_VALUE ? s->frame->pts : s->frame->best_effort_timestamp;
        if (pts != AV_NOPTS_VALUE) {
            info.pts = pts;
            info.flags |= MIME_CODEC_FRAME_HAS_PTS;
        }
        if (s->frame->flags & AV_FRAME_FLAG_KEY)
            info.flags |= MIME_CODEC_FRAME_KEYFRAME;
        info.duration = s->frame->duration > 0 ? s->frame->duration : 0;

        if (s->codec_id == MIME_CODEC_ID_H264) {
            uint32_t stride = 0;
            if (!convert_video_frame(s, s->frame, &stride)) {
                s->has_frame = false;
                status = MIME_HC_STATUS_IO_ERROR;
                break;
            }
            info.width = (uint32_t)s->frame->width;
            info.height = (uint32_t)s->frame->height;
            info.stride = stride;
            info.data_size = (uint32_t)s->out_len;
            if (info.width != s->last_w || info.height != s->last_h) {
                info.format_changed = 1;
                s->last_w = info.width;
                s->last_h = info.height;
            }
        } else {
            if (!convert_audio_pcm(s, s->frame)) {
                s->has_frame = false;
                status = MIME_HC_STATUS_IO_ERROR;
                break;
            }
            info.sample_rate = (uint32_t)(s->frame->sample_rate > 0 ? s->frame->sample_rate : (int)s->last_sr);
            info.channels =
                (uint32_t)(s->frame->ch_layout.nb_channels > 0 ? s->frame->ch_layout.nb_channels : (int)s->last_ch);
            if (info.duration <= 0 && info.sample_rate > 0 && s->frame->nb_samples > 0)
                info.duration = ((int64_t)s->frame->nb_samples * 10000000LL) / (int64_t)info.sample_rate;
            info.data_size = (uint32_t)s->out_len;
            if (info.sample_rate != s->last_sr || info.channels != s->last_ch) {
                info.format_changed = 1;
                s->last_sr = info.sample_rate;
                s->last_ch = info.channels;
            }
        }
        memcpy(out, &info, sizeof(info));
        *value = MIME_CODEC_RECV_READY;
        break;
    }
    case MIME_CODEC_OP_READ_CHUNK: {
        uint64_t offset = regs[3], out_pa = regs[4], len = regs[5];
        if (offset >= s->out_len || len == 0) {
            *value = 0;
            break;
        }
        size_t avail = s->out_len - (size_t)offset;
        if (len > avail)
            len = avail;
        uint8_t *dst = mime_vm_phys(vm, out_pa, (size_t)len);
        if (!dst) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        memcpy(dst, s->out_buf + offset, (size_t)len);
        *value = len;
        break;
    }
    default:
        status = MIME_HC_STATUS_INVALID;
        break;
    }

    pthread_mutex_unlock(&s->lock);
    return status;
}

void mime_codec_close_all(void)
{
    pthread_once(&g_codec_once, codec_init_once);
    pthread_mutex_lock(&g_codec_table_lock);
    for (uint32_t i = 0; i < MIME_CODEC_MAX_SLOTS; i++) {
        pthread_mutex_lock(&g_slots[i].lock);
        if (g_slots[i].used)
            slot_clear_state(&g_slots[i]);
        pthread_mutex_unlock(&g_slots[i].lock);
    }
    pthread_mutex_unlock(&g_codec_table_lock);
}

#else

uint64_t mime_codec_hcall(MimeVm *vm, const uint64_t regs[8], uint64_t *value)
{
    (void)vm;
    (void)regs;
    *value = 0;
    return MIME_HC_STATUS_UNSUPPORTED;
}

void mime_codec_close_all(void) {}

#endif
