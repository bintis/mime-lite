/*
 * Shared IOCTL contract between \Device\MimeCodec and guest Media Foundation software decoder MFTs.
 */
#ifndef MIME_CODEC_H
#define MIME_CODEC_H

#include <mime/abi.h>

#define MIME_CODEC_DEVICE_PATH L"\\\\.\\MimeCodec"

#define MIME_CODEC_MAX_SLOTS 64u
#define MIME_CODEC_MAX_EXTRADATA (65536u - (uint32_t)sizeof(MimeCodecConfig))
#define MIME_CODEC_MAX_PACKET (16u << 20)
#define MIME_CODEC_MAX_FRAME_BYTES (64u << 20)

#define IOCTL_MIME_CODEC_OPEN       0x00222100u
#define IOCTL_MIME_CODEC_CLOSE      0x00222104u
#define IOCTL_MIME_CODEC_FLUSH      0x00222108u
#define IOCTL_MIME_CODEC_DRAIN      0x0022210Cu
#define IOCTL_MIME_CODEC_SEND       0x00222110u
#define IOCTL_MIME_CODEC_RECV       0x00222114u
#define IOCTL_MIME_CODEC_READ       0x00222118u
#define IOCTL_MIME_CODEC_CAPS       0x0022211Cu
#define IOCTL_MIME_CODEC_SET_OUTPUT 0x00222120u

enum {
    MIME_CODEC_RECV_READY = 0,
    MIME_CODEC_RECV_NEED_MORE = 1,
    MIME_CODEC_RECV_EOF = 2,
    MIME_CODEC_RECV_BUFFER_TOO_SMALL = 3,
};

typedef struct MimeCodecSendIn {
    uint32_t handle;
    uint32_t flags; /* MIME_CODEC_SEND_* */
    int64_t pts;
    int64_t duration;
} MimeCodecSendIn;

typedef struct MimeCodecRecvOut {
    uint32_t status; /* MIME_CODEC_RECV_* */
    uint32_t reserved;
    MimeCodecFrameInfo info;
} MimeCodecRecvOut;

typedef struct MimeCodecSetOutputIn {
    uint32_t handle;
    uint32_t out_format; /* MIME_CODEC_OUT_* */
} MimeCodecSetOutputIn;

#endif
