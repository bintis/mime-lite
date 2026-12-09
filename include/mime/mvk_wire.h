/*
 * Vulkan wire protocol shared by guest vulkan-1.dll and the host. each process has a contiguous guest-memory
 * connection with a header, call ring and reply space, accessed directly by the host. calls run in ring
 * order. guest-assigned object ids mean creations never wait for the host; queries wait for replies. command
 * buffers are transferred as complete streams when ended.
 *
 * items use natural alignment: scalars at their width, handles as 64-bit ids, structs member by member,
 * pointed data after a presence word. pNext chains use sType tags and end with zero sType.
 */
#ifndef MIME_MVK_WIRE_H
#define MIME_MVK_WIRE_H

#include <stddef.h>
#include <stdint.h>
#ifdef _WIN32
/* the guest is freestanding: its runtime has these. */
void *(memcpy)(void *dst, const void *src, size_t n);
void *(memset)(void *dst, int c, size_t n);
size_t strlen(const char *s);
#else
#include <stdlib.h>
#include <string.h>
#endif

/* the guest implements the API, the host calls its driver through tables. */
#ifndef MVK_GUEST
#define VK_NO_PROTOTYPES 1
#endif
#include <vulkan/vulkan_core.h>

#define MVK_CONNECTION_SIZE (3u << 20) /* the header, the call ring, then reply space (10.7x smaller than 32 MiB). */
#define MVK_HEADER_SIZE 4096u
#define MVK_RING_OFFSET MVK_HEADER_SIZE
#define MVK_RING_SIZE (1u << 20)
#define MVK_REPLY_OFFSET (MVK_RING_OFFSET + MVK_RING_SIZE)
#define MVK_REPLY_SIZE (MVK_CONNECTION_SIZE - MVK_REPLY_OFFSET)
#define MVK_REPLY_SLOTS 64u
#define MVK_REPLY_SLOT_SIZE 32512u /* 64 * 32512 B <= MVK_REPLY_SIZE (2 MiB - 4 KiB), 256-byte aligned. */
#define MVK_MAX_CALL (MVK_RING_SIZE / 2)

#define MVK_MIRRORS 384
/* set on the slot of MVK_OP_MIRROR_SEMAPHORE for internal queue fence timelines watched lazily. */
#define MVK_MIRROR_LAZY 0x80000000u
/* bit 31 of importable memoryTypeBits: host allocates HOST_VISIBLE memory as DMA-BUF GEM BOs in SLOT_VK. */
#define MVK_IMPORT_DMABUF_APERTURE (1u << 31)
/* sentinel pa in MVK_OP_ALLOCATE_MEMORY requesting host-side SLOT_VK DMA-BUF allocation. */
#define MVK_ALLOC_HOST_APERTURE (~0ull)

/* extra flags passed in MVK_OP_CREATE_SWAPCHAIN (after compositeAlpha). */
#define MVK_SWAPCHAIN_FLAG_MUTABLE_FORMAT (1u << 0)
#define MVK_SWAPCHAIN_FLAG_VIEWPORT_SCALE (1u << 1)
/* guest pNext on VkPresentInfoKHR to pass DXGI SetSourceSize crop (src_width x src_height) without blitting. */
#define MVK_STRUCTURE_TYPE_PRESENT_CROP ((VkStructureType)0x7FFF0001u)
typedef struct MvkPresentCrop {
    VkStructureType sType;
    const void *pNext;
    uint32_t width;
    uint32_t height;
} MvkPresentCrop;

typedef struct MvkHeader {
    /* written by the guest. */
    volatile uint64_t put;            /* bytes written to the ring since creation. */
    volatile uint64_t wait_serial;    /* legacy wait serial, or 0 when using per-slot waits. */
    volatile uint64_t slot_wait_mask; /* bit s set while a guest thread sleeps on reply slot s. */
    uint64_t guest_pad[5];
    /* written by the host. */
    volatile uint64_t get;         /* bytes run. */
    volatile uint64_t done;        /* serial of the last call run. */
    volatile uint32_t host_idle;   /* the host sleeps until kicked. */
    volatile uint32_t lost;        /* the host stopped running this connection after an error. */
    volatile uint64_t events;      /* counts the watched semaphores that reached their values. */
    uint64_t host_pad[4];
    /* per-slot completed call serial (written by host with release semantics after reply payload). */
    volatile uint64_t slot_done[MVK_REPLY_SLOTS];
    /* mirrored timeline values advance with the host and never run ahead. */
    volatile uint64_t mirror[MVK_MIRRORS];
} MvkHeader;

_Static_assert(sizeof(MvkHeader) <= MVK_HEADER_SIZE, "the header fits its page");
_Static_assert((size_t)MVK_REPLY_SLOTS * (size_t)MVK_REPLY_SLOT_SIZE <= MVK_REPLY_SIZE,
               "reply slots fit in reply space");

/* NtGdiMimeVkWait flags: bit 63 waits for events; bit 62 waits for slot_done[slot] >= serial. */
#define MVK_WAIT_EVENTS (1ull << 63)
#define MVK_WAIT_SLOT (1ull << 62)
#define MVK_WAIT_SLOT_SHIFT 56
#define MVK_WAIT_SLOT_MASK 0x3Full
#define MVK_WAIT_SERIAL_MASK ((1ull << 56) - 1ull)

/*
 * calls contain a header followed by arguments. serial counts calls; reply_offset locates any expected result
 * in reply space.
 */
typedef struct MvkCallHeader {
    uint32_t op;
    uint32_t size;      /* bytes, header included, multiple of 8. */
    uint64_t serial;
    uint32_t reply;     /* offset in the reply space, or MVK_NO_REPLY. */
    uint32_t reply_size;
} MvkCallHeader;

#define MVK_NO_REPLY 0xFFFFFFFFu

/* handwritten protocol operations start here. */
enum {
    MVK_OP_HAND = 0x10000,
    MVK_OP_NOP = MVK_OP_HAND,       /* padding to the end of the ring. */
    MVK_OP_CREATE_INSTANCE,
    MVK_OP_DESTROY_INSTANCE,
    MVK_OP_INSTANCE_EXTENSIONS,
    MVK_OP_PHYSICAL_DEVICES,
    MVK_OP_DEVICE_EXTENSIONS,
    MVK_OP_CREATE_DEVICE,
    MVK_OP_DESTROY_DEVICE,
    MVK_OP_GET_QUEUE,
    MVK_OP_ALLOCATE_MEMORY,
    MVK_OP_FREE_MEMORY,
    MVK_OP_ALLOCATE_COMMAND_BUFFERS,
    MVK_OP_FREE_COMMAND_BUFFERS,
    MVK_OP_RECORD,                  /* a command buffer's commands, from its stream. */
    MVK_OP_RESET_COMMAND_BUFFER,
    MVK_OP_RESET_COMMAND_POOL,
    MVK_OP_DESTROY_COMMAND_POOL,
    MVK_OP_QUEUE_SUBMIT,
    MVK_OP_QUEUE_SUBMIT2,
    MVK_OP_QUEUE_WAIT_IDLE,
    MVK_OP_DEVICE_WAIT_IDLE,
    MVK_OP_CREATE_FENCE,
    MVK_OP_DESTROY_FENCE,
    MVK_OP_WAIT_FENCES,
    MVK_OP_FENCE_STATUS,
    MVK_OP_RESET_FENCES,
    MVK_OP_CREATE_SEMAPHORE,
    MVK_OP_DESTROY_SEMAPHORE,
    MVK_OP_WAIT_SEMAPHORES,
    MVK_OP_SEMAPHORE_VALUE,
    MVK_OP_SIGNAL_SEMAPHORE,
    MVK_OP_CREATE_EVENT,
    MVK_OP_DESTROY_EVENT,
    MVK_OP_EVENT_STATUS,
    MVK_OP_SET_EVENT,
    MVK_OP_RESET_EVENT,
    MVK_OP_CREATE_DESCRIPTOR_POOL,
    MVK_OP_DESTROY_DESCRIPTOR_POOL,
    MVK_OP_RESET_DESCRIPTOR_POOL,
    MVK_OP_ALLOCATE_DESCRIPTOR_SETS,
    MVK_OP_FREE_DESCRIPTOR_SETS,
    MVK_OP_QUERY_POOL_RESULTS,
    MVK_OP_QUEUE_BIND_SPARSE,
    MVK_OP_CREATE_SWAPCHAIN,
    MVK_OP_DESTROY_SWAPCHAIN,
    MVK_OP_ACQUIRE_IMAGE,
    MVK_OP_PRESENT,
    MVK_OP_GET_DESCRIPTOR,
    MVK_OP_WATCH_SEMAPHORES,        /* timeline values counted in events when reached. */
    MVK_OP_MIRROR_SEMAPHORE,        /* timeline semaphore mirrored into a header slot. */
    MVK_OP_VIDEO_CAPS,              /* the decoding profiles of the GPU, see mvk_video.h. */
    MVK_OP_VIDEO_CREATE,            /* a decoder session. */
    MVK_OP_VIDEO_DESTROY,
    MVK_OP_VIDEO_DECODE,            /* a picture, from DXVA buffers. */
    MVK_OP_SHARE_EXPORT_MEMORY,     /* device memory retained for other processes under a shared object id. */
    MVK_OP_SHARE_IMPORT_MEMORY,     /* shared object memory imported into this device. */
    MVK_OP_SHARE_EXPORT_SEMAPHORE,  /* a timeline semaphore, kept for other processes. */
    MVK_OP_SHARE_IMPORT_SEMAPHORE,  /* shared semaphore payload imported into this device. */
    MVK_OP_HDR_METADATA,            /* the mastering display a swapchain's frames were made for. */
    MVK_OP_INDIRECT,                /* jumbo call payload stored in a temporary shared guest block (zero-copy). */
    MVK_OP_GET_PIPELINE_CACHE_DATA, /* zero-copy GPA pipeline cache serialization with no reply-slot ceiling. */
    MVK_OP_HAND_END,
};

/* the stream of a command buffer: chunks of guest memory linked by guest physical address. */
#define MVK_STREAM_CHUNK (64u << 10)
typedef struct MvkStreamChunk {
    uint64_t next_pa; /* 0 at the end. */
    uint32_t used;    /* bytes of commands after this header. */
    uint32_t pad;
} MvkStreamChunk;

/* stream command opcode and byte size, including this header, aligned to 8 bytes. */
typedef struct MvkStreamCommand {
    uint32_t op;
    uint32_t size;
} MvkStreamCommand;

/* ------------------------------------------------------------------ items. */

typedef struct MvkEncoder {
    uint8_t *start, *p, *end;
    int overflow;
    void *owner; /* the side's own context. */
    /* makes room for n more bytes, for encoders over memory that can grow. */
    int (*grow)(struct MvkEncoder *e, size_t n);
} MvkEncoder;

typedef struct MvkOverflowBlock {
    struct MvkOverflowBlock *next;
    uint64_t pad; /* keep data 16-byte aligned. */
    uint8_t data[];
} MvkOverflowBlock;

typedef struct MvkDecoder {
    const uint8_t *start, *p, *end;
    int error;
    void *owner;
    /* arena for decoded pointed data, reset after each call; overflow blocks chain off the heap. */
    uint8_t *arena;
    size_t arena_used, arena_size;
    MvkOverflowBlock *overflow;
} MvkDecoder;

/* fixed sizes inline even where the runtime is built without builtins. */
#if defined(__GNUC__) || defined(__clang__)
#define MVK_COPY __builtin_memcpy
#define MVK_NOINLINE __attribute__((noinline))
#else
#define MVK_COPY memcpy
#define MVK_NOINLINE
#endif

static inline MVK_NOINLINE void mvk_align(MvkEncoder *e, size_t a)
{
    size_t pad = (size_t)(-(uintptr_t)(e->p - e->start)) & (a - 1);
    if ((size_t)(e->end - e->p) < pad && e->grow)
        e->grow(e, pad);
    if ((size_t)(e->end - e->p) < pad) {
        e->overflow = 1;
        e->p = e->end;
        return;
    }
    for (size_t i = 0; i < pad; i++)
        e->p[i] = 0;
    e->p += pad;
}

static inline MVK_NOINLINE void *mvk_reserve(MvkEncoder *e, size_t n, size_t a)
{
    mvk_align(e, a);
    if ((size_t)(e->end - e->p) < n && e->grow)
        e->grow(e, n);
    if ((size_t)(e->end - e->p) < n) {
        e->overflow = 1;
        return nullptr;
    }
    void *at = e->p;
    e->p += n;
    return at;
}

static inline MVK_NOINLINE void mvk_put_u8(MvkEncoder *e, uint8_t v)
{
    uint8_t *at = mvk_reserve(e, 1, 1);
    if (at)
        *at = v;
}

static inline MVK_NOINLINE void mvk_put_u16(MvkEncoder *e, uint16_t v)
{
    void *at = mvk_reserve(e, 2, 2);
    if (at)
        MVK_COPY(at, &v, 2);
}

static inline MVK_NOINLINE void mvk_put_u32(MvkEncoder *e, uint32_t v)
{
    void *at = mvk_reserve(e, 4, 4);
    if (at)
        MVK_COPY(at, &v, 4);
}

static inline MVK_NOINLINE void mvk_put_u64(MvkEncoder *e, uint64_t v)
{
    void *at = mvk_reserve(e, 8, 8);
    if (at)
        MVK_COPY(at, &v, 8);
}

static inline MVK_NOINLINE void mvk_put_bytes(MvkEncoder *e, const void *data, size_t n)
{
    void *at = mvk_reserve(e, n, 4);
    if (at && n)
        MVK_COPY(at, data, n);
}

/* bytes of a known length, NULL as an all ones length. */
static inline MVK_NOINLINE void mvk_put_blob(MvkEncoder *e, const void *data, size_t n)
{
    mvk_put_u64(e, data ? (uint64_t)n : ~0ull);
    if (data)
        mvk_put_bytes(e, data, n);
}

static inline MVK_NOINLINE void mvk_put_string(MvkEncoder *e, const char *s)
{
    if (!s) {
        mvk_put_u32(e, 0xFFFFFFFFu);
        return;
    }
    uint32_t n = (uint32_t)strlen(s);
    mvk_put_u32(e, n);
    mvk_put_bytes(e, s, n + 1);
}

static inline void mvk_put_handle(MvkEncoder *e, int dispatchable, uint64_t id)
{
    (void)dispatchable;
    mvk_put_u64(e, id);
}

static inline uint32_t mvk_f32_bits(float f)
{
    uint32_t v;
    MVK_COPY(&v, &f, 4);
    return v;
}

static inline uint64_t mvk_f64_bits(double f)
{
    uint64_t v;
    MVK_COPY(&v, &f, 8);
    return v;
}

static inline float mvk_bits_f32(uint32_t v)
{
    float f;
    MVK_COPY(&f, &v, 4);
    return f;
}

static inline double mvk_bits_f64(uint64_t v)
{
    double f;
    MVK_COPY(&f, &v, 8);
    return f;
}

static inline MVK_NOINLINE const void *mvk_take(MvkDecoder *d, size_t n, size_t a)
{
    size_t pad = (size_t)(-(uintptr_t)(d->p - d->start)) & (a - 1);
    size_t avail = (size_t)(d->end - d->p);
    if (avail < pad || avail - pad < n) {
        d->error = 1;
        d->p = d->end;
        return nullptr;
    }
    d->p += pad;
    const void *at = d->p;
    d->p += n;
    return at;
}

static inline MVK_NOINLINE uint8_t mvk_get_u8(MvkDecoder *d)
{
    const uint8_t *at = mvk_take(d, 1, 1);
    return at ? *at : 0;
}

static inline MVK_NOINLINE uint16_t mvk_get_u16(MvkDecoder *d)
{
    uint16_t v = 0;
    const void *at = mvk_take(d, 2, 2);
    if (at)
        MVK_COPY(&v, at, 2);
    return v;
}

static inline MVK_NOINLINE uint32_t mvk_get_u32(MvkDecoder *d)
{
    uint32_t v = 0;
    const void *at = mvk_take(d, 4, 4);
    if (at)
        MVK_COPY(&v, at, 4);
    return v;
}

static inline MVK_NOINLINE uint64_t mvk_get_u64(MvkDecoder *d)
{
    uint64_t v = 0;
    const void *at = mvk_take(d, 8, 8);
    if (at)
        MVK_COPY(&v, at, 8);
    return v;
}

static inline MVK_NOINLINE void mvk_get_bytes(MvkDecoder *d, void *out, size_t n)
{
    const void *at = mvk_take(d, n, 4);
    if (at && n)
        MVK_COPY(out, at, n);
    else if (n)
        memset(out, 0, n);
}

static inline void mvk_decoder_reset(MvkDecoder *d)
{
    if (!d)
        return;
#ifndef _WIN32
    MvkOverflowBlock *b = d->overflow;
    while (b) {
        MvkOverflowBlock *next = b->next;
        free(b);
        b = next;
    }
#endif
    d->overflow = nullptr;
    d->arena_used = 0;
    d->error = 0;
}

static inline void mvk_decoder_destroy(MvkDecoder *d)
{
    mvk_decoder_reset(d);
}

static inline MVK_NOINLINE void *mvk_alloc(MvkDecoder *d, size_t n)
{
    if (n > SIZE_MAX - 15 - sizeof(MvkOverflowBlock)) {
        d->error = 1;
        return nullptr;
    }
    n = (n + 15) & ~(size_t)15;
    if (!n)
        n = 16;
    if (d->arena && d->arena_used <= d->arena_size && d->arena_size - d->arena_used >= n) {
        void *p = d->arena + d->arena_used;
        d->arena_used += n;
        memset(p, 0, n);
        return p;
    }
#ifndef _WIN32
    MvkOverflowBlock *b = calloc(1, sizeof(MvkOverflowBlock) + n);
    if (!b) {
        d->error = 1;
        return nullptr;
    }
    b->next = d->overflow;
    d->overflow = b;
    return b->data;
#else
    d->error = 1;
    return nullptr;
#endif
}

/* a string, pointing into the call itself. */
static inline MVK_NOINLINE const char *mvk_get_string(MvkDecoder *d)
{
    uint32_t n = mvk_get_u32(d);
    if (n == 0xFFFFFFFFu)
        return nullptr;
    const char *s = mvk_take(d, (size_t)n + 1, 4);
    if (!s || s[n] != 0) {
        d->error = 1;
        return "";
    }
    return s;
}

static inline MVK_NOINLINE const void *mvk_get_blob(MvkDecoder *d, size_t *size)
{
    uint64_t n = mvk_get_u64(d);
    if (n == ~0ull) {
        if (size)
            *size = 0;
        return nullptr;
    }
    if (size)
        *size = (size_t)n;
    return mvk_take(d, (size_t)n, 4);
}

#endif
