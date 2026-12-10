/*
 * the process's connection to the host vulkan driver: calls are encoded into
 * per thread scratch memory, then copied into the ring in order. queries wait
 * for their reply; everything else returns at once.
 */
#include "mvk_guest.h"

#include <stdarg.h>

NTSYSCALLAPI NTSTATUS NTAPI NtGdiMimeVkOpen(PVOID *base);
NTSYSCALLAPI NTSTATUS NTAPI NtGdiMimeVkAlloc(SIZE_T size, PVOID *base, PULONG64 pa, ULONG attributes);
NTSYSCALLAPI NTSTATUS NTAPI NtGdiMimeVkFree(PVOID base);
NTSYSCALLAPI NTSTATUS NTAPI NtGdiMimeVkKick(void);
NTSYSCALLAPI NTSTATUS NTAPI NtGdiMimeVkWait(ULONG64 serial, ULONG timeout_ms);

#ifndef MVK_EMBEDDED
int _fltused = 0x9875;
#endif

static uint8_t *g_base;
static MvkHeader *g_header;
static uint8_t *g_ring, *g_reply;
static SRWLOCK g_connect_lock = SRWLOCK_INIT;
static SRWLOCK g_ring_lock = SRWLOCK_INIT;
static uint64_t g_reply_busy __attribute__((aligned(8))) = 0;
static uint64_t g_serial;
static DWORD g_tls = TLS_OUT_OF_INDEXES;

void mvk_log(const char *fmt, ...)
{
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf(text, sizeof(text) - 2, fmt, ap);
    va_end(ap);
    if (n < 0 || n > (int)sizeof(text) - 2)
        n = (int)sizeof(text) - 2;
    text[n++] = '\n';
    text[n] = 0;
    OutputDebugStringA(text);
}

BOOL mvk_connect(void)
{
    if (g_header)
        return TRUE;
    AcquireSRWLockExclusive(&g_connect_lock);
    if (!g_header) {
        PVOID base = nullptr;
        if (NT_SUCCESS(NtGdiMimeVkOpen(&base)) && base) {
            g_base = base;
            g_ring = g_base + MVK_RING_OFFSET;
            g_reply = g_base + MVK_REPLY_OFFSET;
            g_tls = TlsAlloc();
            __atomic_store_n(&g_header, (MvkHeader *)g_base, __ATOMIC_RELEASE);
        }
    }
    ReleaseSRWLockExclusive(&g_connect_lock);
    return g_header != nullptr;
}

/* ------------------------------------------------------------------ ids */

/* ids are reused once their object is destroyed, safe since the host runs both in ring order. */
static SRWLOCK g_id_lock = SRWLOCK_INIT;
static uint64_t g_next_id = 1;
static uint64_t *g_free_ids;
static size_t g_free_count, g_free_capacity;

uint64_t mvk_new_id(void)
{
    if (__atomic_load_n(&g_free_count, __ATOMIC_RELAXED) == 0)
        return __atomic_fetch_add(&g_next_id, 1, __ATOMIC_RELAXED);
    AcquireSRWLockExclusive(&g_id_lock);
    uint64_t id;
    if (g_free_count) {
        size_t next = g_free_count - 1;
        id = g_free_ids[next];
        __atomic_store_n(&g_free_count, next, __ATOMIC_RELEASE);
    } else {
        id = __atomic_fetch_add(&g_next_id, 1, __ATOMIC_RELAXED);
    }
    ReleaseSRWLockExclusive(&g_id_lock);
    return id;
}

void mvk_free_id(uint64_t id)
{
    if (!id)
        return;
    AcquireSRWLockExclusive(&g_id_lock);
    if (g_free_count == g_free_capacity) {
        size_t n = g_free_capacity ? g_free_capacity * 2 : 4096;
        uint64_t *list = HeapAlloc(GetProcessHeap(), 0, n * sizeof(uint64_t));
        if (list) {
            if (g_free_ids) {
                memcpy(list, g_free_ids, g_free_count * sizeof(uint64_t));
                HeapFree(GetProcessHeap(), 0, g_free_ids);
            }
            g_free_ids = list;
            g_free_capacity = n;
        }
    }
    if (g_free_count < g_free_capacity) {
        g_free_ids[g_free_count] = id;
        __atomic_store_n(&g_free_count, g_free_count + 1, __ATOMIC_RELEASE);
    }
    ReleaseSRWLockExclusive(&g_id_lock);
}

uint64_t mvk_dispatch_id(const void *object)
{
    return object ? ((const MvkObject *)object)->id : 0;
}

/* ------------------------------------------------------------------ blocks */

typedef struct Deferred {
    struct Deferred *next;
    void *base;
    uint64_t serial;
} Deferred;

static SRWLOCK g_block_lock = SRWLOCK_INIT;
static Deferred *g_deferred;

void *mvk_block_alloc(SIZE_T size, ULONG64 *pa)
{
    PVOID base = nullptr;
    *pa = 0;
    if (!mvk_connect() || !NT_SUCCESS(NtGdiMimeVkAlloc(size, &base, pa, 0)))
        return nullptr;
    return base;
}

void *mvk_aperture_map(SIZE_T size, ULONG64 vk_ipa, BOOL write_combine)
{
    PVOID base = nullptr;
    ULONG64 pa = vk_ipa;
    if (!vk_ipa || !mvk_connect() ||
        !NT_SUCCESS(NtGdiMimeVkAlloc(size, &base, &pa, write_combine ? SEC_WRITECOMBINE : 0)))
        return nullptr;
    return base;
}

static void release_deferred(BOOL all)
{
    uint64_t done = g_header ? __atomic_load_n(&g_header->done, __ATOMIC_ACQUIRE) : ~0ull;
    AcquireSRWLockExclusive(&g_block_lock);
    for (Deferred **link = &g_deferred; *link;) {
        Deferred *d = *link;
        if (all || d->serial <= done) {
            *link = d->next;
            NtGdiMimeVkFree(d->base);
            HeapFree(GetProcessHeap(), 0, d);
        } else {
            link = &d->next;
        }
    }
    ReleaseSRWLockExclusive(&g_block_lock);
}

void mvk_block_free(void *base)
{
    if (base)
        NtGdiMimeVkFree(base);
}

/* frees the block once the host ran the call that stopped using it. */
void mvk_block_free_after(void *base, uint64_t serial)
{
    Deferred *d = HeapAlloc(GetProcessHeap(), 0, sizeof(*d));
    if (!d)
        return;
    d->base = base;
    d->serial = serial;
    AcquireSRWLockExclusive(&g_block_lock);
    d->next = g_deferred;
    g_deferred = d;
    ReleaseSRWLockExclusive(&g_block_lock);
}

/* ------------------------------------------------------------------ calls */

typedef struct Scratch {
    MvkEncoder enc;
    MvkDecoder dec;
    uint8_t *buffer;
    size_t size;
    uint8_t *jumbo_base;
    uint64_t jumbo_pa;
    size_t jumbo_size;
    uint64_t ring_put;
    int in_ring;
    int reply_slot;
    int reply_count;
} Scratch;

static int grow(MvkEncoder *e, size_t n)
{
    Scratch *s = (Scratch *)e;
    size_t used = (size_t)(e->p - e->start);
    size_t cur_size = s->jumbo_base ? s->jumbo_size : s->size;
    size_t want = cur_size ? cur_size : (64u << 10);
    while (want - used < n + 64) {
        if (want > (size_t)(128u << 20))
            return 0;
        want *= 2;
    }
    if (want > MVK_MAX_CALL) {
        /* spill jumbo payloads (e.g. multi-MiB shader modules or pipeline caches) into a zero-copy shared block. */
        ULONG64 pa = 0;
        uint8_t *blk = mvk_block_alloc(want, &pa);
        if (!blk)
            return 0;
        memcpy(blk, e->start, used);
        if (s->jumbo_base)
            mvk_block_free(s->jumbo_base);
        s->jumbo_base = blk;
        s->jumbo_pa = pa;
        s->jumbo_size = want;
        e->start = blk;
        e->p = blk + used;
        e->end = blk + want;
        return 1;
    }
    uint8_t *buffer = HeapAlloc(GetProcessHeap(), 0, want);
    if (!buffer)
        return 0;
    memcpy(buffer, s->buffer, used);
    HeapFree(GetProcessHeap(), 0, s->buffer);
    s->buffer = buffer;
    s->size = want;
    e->start = buffer;
    e->p = buffer + used;
    e->end = buffer + want;
    return 1;
}

/* a call encoding directly into the ring that outgrows contiguous room spills to scratch and frees the ring lock. */
static int ring_spill(MvkEncoder *e, size_t n)
{
    Scratch *s = (Scratch *)e;
    size_t used = (size_t)(e->p - e->start);
    memcpy(s->buffer, e->start, used);
    s->in_ring = 0;
    ReleaseSRWLockExclusive(&g_ring_lock);
    e->start = s->buffer;
    e->p = s->buffer + used;
    e->end = s->buffer + s->size;
    e->grow = grow;
    if ((size_t)(e->end - e->p) < n)
        return grow(e, n);
    return 1;
}

static Scratch *scratch(void)
{
    Scratch *s = TlsGetValue(g_tls);
    if (!s) {
        s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
        if (!s)
            return nullptr;
        s->size = 64 << 10;
        s->buffer = HeapAlloc(GetProcessHeap(), 0, s->size);
        s->reply_slot = -1;
        TlsSetValue(g_tls, s);
    }
    return s;
}

MvkEncoder *mvk_call_begin(uint32_t op)
{
    if (!mvk_connect())
        return nullptr;
    Scratch *s = scratch();
    if (!s || !s->buffer)
        return nullptr;
    /*
     * encode directly into the ring when uncontended and contiguous room is available, eliminating the
     * scratch->ring copy. skip ops whose caller takes another lock or may exit on overflow before submit.
     */
    if (op != MVK_OP_PRESENT && op != MVK_OP_VIDEO_DECODE && TryAcquireSRWLockExclusive(&g_ring_lock)) {
        uint64_t put = g_header->put;
        uint64_t get = __atomic_load_n(&g_header->get, __ATOMIC_ACQUIRE);
        uint64_t used_ring = put - get;
        uint64_t free_bytes = used_ring < MVK_RING_SIZE ? MVK_RING_SIZE - used_ring : 0;
        uint32_t at = (uint32_t)(put % MVK_RING_SIZE);
        uint32_t tail = MVK_RING_SIZE - at;
        size_t avail = free_bytes < tail ? (size_t)free_bytes : (size_t)tail;
        if (avail > s->size)
            avail = s->size;
        if (avail > MVK_MAX_CALL)
            avail = MVK_MAX_CALL;
        avail &= ~(size_t)7;
        if (avail >= 4096 && !__atomic_load_n(&g_header->lost, __ATOMIC_RELAXED)) {
            s->in_ring = 1;
            s->ring_put = put;
            s->enc = (MvkEncoder){g_ring + at, g_ring + at, g_ring + at + avail, 0, s, ring_spill};
            MvkCallHeader *h = mvk_reserve(&s->enc, sizeof(MvkCallHeader), 8);
            h->op = op;
            return &s->enc;
        }
        ReleaseSRWLockExclusive(&g_ring_lock);
    }
    s->in_ring = 0;
    s->enc = (MvkEncoder){s->buffer, s->buffer, s->buffer + s->size, 0, s, grow};
    MvkCallHeader *h = mvk_reserve(&s->enc, sizeof(MvkCallHeader), 8);
    h->op = op;
    return &s->enc;
}

/* waits for room in the ring, and wakes the host when it sleeps. */
static uint64_t submit(MvkEncoder *e, uint32_t reply, uint32_t reply_size)
{
    Scratch *s = (Scratch *)e;
    mvk_align(e, 8);
    uint32_t size = (uint32_t)(e->p - e->start);
    MvkCallHeader *h = (MvkCallHeader *)e->start;
    h->size = size;
    h->reply = reply;
    h->reply_size = reply_size;
    if (s->in_ring) {
        uint64_t serial = g_serial + 1;
        __atomic_store_n(&g_serial, serial, __ATOMIC_RELEASE);
        h->serial = serial;
        uint64_t put = s->ring_put;
        s->in_ring = 0;
        __atomic_store_n(&g_header->put, put + size, __ATOMIC_SEQ_CST);
        ReleaseSRWLockExclusive(&g_ring_lock);
        if (__atomic_load_n(&g_header->host_idle, __ATOMIC_SEQ_CST))
            NtGdiMimeVkKick();
        return serial;
    }
    AcquireSRWLockExclusive(&g_ring_lock);
    uint64_t serial = g_serial + 1;
    __atomic_store_n(&g_serial, serial, __ATOMIC_RELEASE);
    uint8_t *jbase = s->jumbo_base;
    struct {
        MvkCallHeader hdr;
        uint32_t real_op;
        uint32_t real_size;
        uint64_t gpa;
    } indirect;
    const void *wire_src = e->start;
    uint32_t wire_size = size;
    if (jbase) {
        indirect.hdr = (MvkCallHeader){MVK_OP_INDIRECT, (uint32_t)sizeof(indirect), serial, reply, reply_size};
        indirect.real_op = h->op;
        indirect.real_size = size;
        indirect.gpa = s->jumbo_pa;
        s->jumbo_base = nullptr;
        s->jumbo_pa = 0;
        s->jumbo_size = 0;
        wire_src = &indirect;
        wire_size = (uint32_t)sizeof(indirect);
    } else {
        h->serial = serial;
    }
    uint64_t put = g_header->put;
    uint32_t at = (uint32_t)(put % MVK_RING_SIZE);
    uint64_t needed = wire_size;
    if (MVK_RING_SIZE - at < wire_size)
        needed += MVK_RING_SIZE - at;
    unsigned round = 0;
    while (put + needed - __atomic_load_n(&g_header->get, __ATOMIC_ACQUIRE) > MVK_RING_SIZE) {
        if (g_header->lost)
            break;
        if (__atomic_load_n(&g_header->host_idle, __ATOMIC_SEQ_CST))
            NtGdiMimeVkKick();
        mvk_spin(round++);
    }
    if (MVK_RING_SIZE - at < wire_size) {
        /* pad the end of the ring with a nop when one fits. */
        if (MVK_RING_SIZE - at >= sizeof(MvkCallHeader)) {
            MvkCallHeader nop = {MVK_OP_NOP, MVK_RING_SIZE - at, serial, MVK_NO_REPLY, 0};
            memcpy(g_ring + at, &nop, sizeof(nop));
        }
        put += MVK_RING_SIZE - at;
        at = 0;
    }
    memcpy(g_ring + at, wire_src, wire_size);
    __atomic_store_n(&g_header->put, put + wire_size, __ATOMIC_SEQ_CST);
    ReleaseSRWLockExclusive(&g_ring_lock);
    if (__atomic_load_n(&g_header->host_idle, __ATOMIC_SEQ_CST))
        NtGdiMimeVkKick();
    if (jbase)
        mvk_block_free_after(jbase, serial);
    return serial;
}

void mvk_call_end(MvkEncoder *e)
{
    if (!e)
        return;
    Scratch *s = (Scratch *)e;
    if (e->overflow) {
        if (s->in_ring) {
            s->in_ring = 0;
            ReleaseSRWLockExclusive(&g_ring_lock);
        }
        if (s->jumbo_base) {
            mvk_block_free(s->jumbo_base);
            s->jumbo_base = nullptr;
            s->jumbo_pa = 0;
            s->jumbo_size = 0;
        }
        mvk_log("vulkan: call too large for the ring");
        return;
    }
    submit(e, MVK_NO_REPLY, 0);
    if (g_deferred)
        release_deferred(FALSE);
}

uint64_t mvk_last_serial(void)
{
    return __atomic_load_n(&g_serial, __ATOMIC_ACQUIRE);
}

void mvk_wait_serial(uint64_t serial)
{
    /* a short spin catches a quick reply without sleeping. */
    for (unsigned i = 0; i < 20000; i++) {
        if (__atomic_load_n(&g_header->done, __ATOMIC_ACQUIRE) >= serial)
            return;
        mvk_spin(i);
    }
    while (__atomic_load_n(&g_header->done, __ATOMIC_ACQUIRE) < serial && !g_header->lost)
        NtGdiMimeVkWait(serial, 0xFFFFFFFF);
}

/* how many watched semaphores the host saw reach their values. */
uint64_t mvk_events(void)
{
    return g_header ? __atomic_load_n(&g_header->events, __ATOMIC_ACQUIRE) : 0;
}

/* FALSE when no event ended the wait: the time ran out or the connection is lost. */
BOOL mvk_wait_events(uint64_t seen, ULONG timeout_ms, BOOL spin)
{
    /* a short spin catches work about to finish without sleeping. */
    for (unsigned i = 0; i < (spin ? 20000u : 1u); i++) {
        if (g_header->lost)
            return FALSE;
        if (__atomic_load_n(&g_header->events, __ATOMIC_ACQUIRE) != seen)
            return TRUE;
        mvk_spin(i);
    }
    return NtGdiMimeVkWait(MVK_WAIT_EVENTS | seen, timeout_ms) == STATUS_SUCCESS;
}

static uint32_t reply_slots_for_op(uint32_t op)
{
    switch (op) {
    case MVK_OP_INSTANCE_EXTENSIONS:
    case MVK_OP_DEVICE_EXTENSIONS:
    case MVK_OP_vkGetPipelineExecutablePropertiesKHR:
    case MVK_OP_vkGetPipelineExecutableStatisticsKHR:
    case MVK_OP_vkGetPipelineExecutableInternalRepresentationsKHR:
        return 4u; /* 130 KiB span covers ~500 extension/executable structs comfortably. */
    default:
        return 1u;
    }
}

static int try_alloc_reply_slots(uint32_t count)
{
    uint64_t mask = (count >= 64u) ? ~0ull : ((1ull << count) - 1ull);
    uint64_t busy = __atomic_load_n(&g_reply_busy, __ATOMIC_RELAXED);
    for (;;) {
        int picked = -1;
        if (count == 1u) {
            uint64_t avail = ~busy;
            if (!avail)
                return -1;
            picked = (int)__builtin_ctzll(avail);
        } else {
            for (uint32_t slot = 0; slot <= MVK_REPLY_SLOTS - count; slot++) {
                if ((busy & (mask << slot)) == 0) {
                    picked = (int)slot;
                    break;
                }
            }
            if (picked < 0)
                return -1;
        }
        uint64_t bits = mask << (uint32_t)picked;
        if (__atomic_compare_exchange_n(&g_reply_busy, &busy, busy | bits, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return picked;
    }
}

static uint32_t alloc_reply_slots(uint32_t count)
{
    for (unsigned round = 0;; round++) {
        int slot = try_alloc_reply_slots(count);
        if (slot >= 0)
            return (uint32_t)slot;
        if (round < 64)
            mvk_spin(round);
        else if (round < 128)
            SwitchToThread();
        else
            Sleep(1);
    }
}

static void free_reply_slots(uint32_t slot, uint32_t count)
{
    uint64_t mask = (count >= 64u) ? ~0ull : ((1ull << count) - 1ull);
    __atomic_fetch_and(&g_reply_busy, ~(mask << slot), __ATOMIC_RELEASE);
}

void mvk_wait_slot(uint32_t slot, uint64_t serial)
{
    /* a short spin catches a quick reply without sleeping. */
    for (unsigned i = 0; i < 20000; i++) {
        if (__atomic_load_n(&g_header->slot_done[slot], __ATOMIC_ACQUIRE) >= serial)
            return;
        if (__atomic_load_n(&g_header->lost, __ATOMIC_ACQUIRE))
            return;
        mvk_spin(i);
    }
    uint64_t arg = MVK_WAIT_SLOT | ((uint64_t)slot << MVK_WAIT_SLOT_SHIFT) | (serial & MVK_WAIT_SERIAL_MASK);
    while (__atomic_load_n(&g_header->slot_done[slot], __ATOMIC_ACQUIRE) < serial &&
           !__atomic_load_n(&g_header->lost, __ATOMIC_ACQUIRE))
        NtGdiMimeVkWait(arg, 0xFFFFFFFF);
}

/* up to 64 threads hold independent reply slots concurrently with no global reply lock. */
MvkDecoder *mvk_call_wait(MvkEncoder *e)
{
    if (!e)
        return nullptr;
    Scratch *s = (Scratch *)e;
    if (e->overflow) {
        if (s->in_ring) {
            s->in_ring = 0;
            ReleaseSRWLockExclusive(&g_ring_lock);
        }
        if (s->jumbo_base) {
            mvk_block_free(s->jumbo_base);
            s->jumbo_base = nullptr;
            s->jumbo_pa = 0;
            s->jumbo_size = 0;
        }
        return nullptr;
    }
    uint32_t op = ((const MvkCallHeader *)e->start)->op;
    uint32_t want_slots = reply_slots_for_op(op);
    int picked = try_alloc_reply_slots(want_slots);
    if (picked < 0) {
        if (s->in_ring)
            ring_spill(e, 0);
        picked = (int)alloc_reply_slots(want_slots);
    }
    uint32_t slot = (uint32_t)picked;
    uint32_t offset = slot * MVK_REPLY_SLOT_SIZE;
    uint32_t reply_bytes = want_slots * MVK_REPLY_SLOT_SIZE;
    uint8_t *reply_base = g_reply + offset;
    uint32_t pending = 1;
    memcpy(reply_base, &pending, 4);
    uint64_t serial = submit(e, offset, reply_bytes);
    mvk_wait_slot(slot, serial);
    uint32_t status = 1;
    memcpy(&status, reply_base, 4);
    if (__atomic_load_n(&g_header->lost, __ATOMIC_ACQUIRE) || status != 0) {
        free_reply_slots(slot, want_slots);
        return nullptr;
    }
    s->reply_slot = (int)slot;
    s->reply_count = (int)want_slots;
    s->dec = (MvkDecoder){reply_base, reply_base + 8, reply_base + reply_bytes, 0, s, nullptr, 0, 0, nullptr};
    return &s->dec;
}

void mvk_call_done(MvkDecoder *d)
{
    if (!d)
        return;
    Scratch *s = d->owner;
    if (s && s->reply_slot >= 0) {
        uint32_t slot = (uint32_t)s->reply_slot;
        uint32_t count = s->reply_count > 0 ? (uint32_t)s->reply_count : 1u;
        s->reply_slot = -1;
        s->reply_count = 0;
        free_reply_slots(slot, count);
    }
}

/* ------------------------------------------------------------------ chains */

void mvk_put_chain(MvkEncoder *e, const void *next)
{
    const VkBaseInStructure *s = next;
    while (s && !mvk_struct_size(s->sType))
        s = s->pNext;
    if (!s) {
        mvk_put_u32(e, 0);
        return;
    }
    mvk_put_u32(e, (uint32_t)s->sType);
    mvk_put_chain_struct(e, s);
}

/* the sType of an output struct and the known sTypes of its chain, ending with 0. */
void mvk_put_out_shape(MvkEncoder *e, const VkBaseOutStructure *s)
{
    mvk_put_u32(e, (uint32_t)s->sType);
    for (const VkBaseOutStructure *n = s->pNext; n; n = n->pNext)
        if (mvk_struct_size(n->sType))
            mvk_put_u32(e, (uint32_t)n->sType);
    mvk_put_u32(e, 0);
}

/* the reply chain holds the known structs in the caller's order. */
void mvk_out_chain(MvkDecoder *d, void *next)
{
    uint32_t type = mvk_get_u32(d);
    if (!type)
        return;
    VkBaseOutStructure *s = next;
    while (s && (uint32_t)s->sType != type)
        s = s->pNext;
    if (!s) {
        d->error = 1;
        d->p = d->end;
        return;
    }
    mvk_out_chain_struct(d, s);
}

void mvk_skip_pointer(MvkDecoder *d)
{
    mvk_get_u32(d);
}

/* input struct decoders only run on the host. */
void *mvk_get_chain(MvkDecoder *d)
{
    return nullptr;
}

uint64_t mvk_get_handle(MvkDecoder *d, int dispatchable)
{
    return mvk_get_u64(d);
}

void mvk_process_detach(void)
{
    if (g_header)
        release_deferred(TRUE);
}

#ifndef MVK_EMBEDDED
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_DETACH)
        mvk_process_detach();
    return TRUE;
}
#endif

volatile uint64_t *mvk_mirrors(void) { return g_header ? g_header->mirror : nullptr; }

uint64_t mvk_done_serial(void)
{
    return g_header ? __atomic_load_n(&g_header->done, __ATOMIC_ACQUIRE) : 0;
}

BOOL mvk_lost(void)
{
    return g_header && g_header->lost;
}
