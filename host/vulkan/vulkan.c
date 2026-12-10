/*
 * runs guest Vulkan connections on the host driver. each connection executes calls in ring order and maps
 * guest ids to host handles. VK_EXT_external_memory_host imports mapped guest RAM without copies. command
 * buffers arrive as complete streams and are recorded when the guest ends them.
 */
#include "display.h"
#include "mvk_host.h"
#include "video.h"
#include "import-buffer.h"

#ifdef __APPLE__
#include "../vkmetal/vkmetal.h"
#endif

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#ifdef __linux__
#include <sys/resource.h>
#endif
#include <time.h>
#include <unistd.h>

#define MAX_CONNECTIONS 64
#define MAX_PHYSICAL_DEVICES 16
#define MAX_IDS (64u << 20)


static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static MvkConnection *g_connections[MAX_CONNECTIONS];

/* ------------------------------------------------------------------ handles. */

static uint64_t mix(uint64_t v)
{
    v ^= v >> 33;
    v *= 0xff51afd7ed558ccdull;
    v ^= v >> 33;
    return v;
}

static void reverse_put_locked(MvkConnection *c, uint64_t handle, uint64_t id)
{
    if (!handle)
        return;
    if ((c->reverse_used + 1) * 2 > c->reverse_size) {
        size_t old = c->reverse_size;
        size_t next_size = old ? old * 2 : 1024;
        typeof(c->reverse) next = calloc(next_size, sizeof(*c->reverse));
        if (!next)
            return;
        typeof(c->reverse) prev = c->reverse;
        c->reverse = next;
        c->reverse_size = next_size;
        c->reverse_used = 0;
        for (size_t i = 0; i < old; i++)
            if (prev[i].handle)
                reverse_put_locked(c, prev[i].handle, prev[i].id);
        free(prev);
    }
    size_t mask = c->reverse_size - 1;
    for (size_t i = mix(handle) & mask;; i = (i + 1) & mask) {
        if (!c->reverse[i].handle || c->reverse[i].handle == handle) {
            if (!c->reverse[i].handle)
                c->reverse_used++;
            c->reverse[i].handle = handle;
            c->reverse[i].id = id;
            return;
        }
    }
}

static void reverse_put(MvkConnection *c, uint64_t handle, uint64_t id)
{
    if (!handle)
        return;
    pthread_rwlock_wrlock(&c->reverse_lock);
    reverse_put_locked(c, handle, id);
    pthread_rwlock_unlock(&c->reverse_lock);
}

static uint64_t reverse_get(MvkConnection *c, uint64_t handle)
{
    if (!handle)
        return 0;
    uint64_t id = 0;
    pthread_rwlock_rdlock(&c->reverse_lock);
    if (c->reverse_size) {
        size_t mask = c->reverse_size - 1;
        for (size_t i = mix(handle) & mask; c->reverse[i].handle; i = (i + 1) & mask) {
            if (c->reverse[i].handle == handle) {
                id = c->reverse[i].id;
                break;
            }
        }
    }
    pthread_rwlock_unlock(&c->reverse_lock);
    return id;
}

static void reverse_del(MvkConnection *c, uint64_t handle)
{
    if (!handle)
        return;
    pthread_rwlock_wrlock(&c->reverse_lock);
    if (c->reverse_size) {
        size_t mask = c->reverse_size - 1, i = mix(handle) & mask;
        while (c->reverse[i].handle && c->reverse[i].handle != handle)
            i = (i + 1) & mask;
        if (c->reverse[i].handle) {
            c->reverse_used--;
            for (size_t j = (i + 1) & mask; c->reverse[j].handle; j = (j + 1) & mask) {
                size_t nat = mix(c->reverse[j].handle) & mask;
                if (((j - nat) & mask) >= ((j - i) & mask)) {
                    c->reverse[i] = c->reverse[j];
                    i = j;
                }
            }
            c->reverse[i].handle = 0;
            c->reverse[i].id = 0;
        }
    }
    pthread_rwlock_unlock(&c->reverse_lock);
}

/* ------------------------------------------------------------------ objects left alive. */

static void live_put(MvkConnection *c, uint64_t handle, uint32_t kind)
{
    size_t mask = c->live_size - 1, i = mix(handle) & mask;
    while (c->live[i].handle && c->live[i].handle != handle)
        i = (i + 1) & mask;
    if (!c->live[i].handle)
        c->live_used++;
    c->live[i].handle = handle;
    c->live[i].kind = kind;
}

void mvk_track(MvkConnection *c, uint64_t handle, int kind)
{
    if (!handle || kind <= MVK_KIND_NONE)
        return;
    pthread_mutex_lock(&c->live_lock);
    if ((c->live_used + 1) * 2 > c->live_size) {
        size_t old = c->live_size;
        typeof(c->live) prev = c->live, next = calloc(old ? old * 2 : 1024, sizeof(*c->live));
        if (!next) {
            pthread_mutex_unlock(&c->live_lock);
            return;
        }
        c->live = next;
        c->live_size = old ? old * 2 : 1024;
        c->live_used = 0;
        for (size_t i = 0; i < old; i++)
            if (prev[i].handle)
                live_put(c, prev[i].handle, prev[i].kind);
        free(prev);
    }
    live_put(c, handle, (uint32_t)kind);
    pthread_mutex_unlock(&c->live_lock);
}

void mvk_forget(MvkConnection *c, uint64_t handle)
{
    if (!handle)
        return;
    pthread_mutex_lock(&c->live_lock);
    if (c->live_size) {
        size_t mask = c->live_size - 1, i = mix(handle) & mask;
        while (c->live[i].handle && c->live[i].handle != handle)
            i = (i + 1) & mask;
        if (c->live[i].handle) {
            c->live_used--;
            for (size_t j = (i + 1) & mask; c->live[j].handle; j = (j + 1) & mask) {
                size_t nat = mix(c->live[j].handle) & mask;
                if (((j - nat) & mask) >= ((j - i) & mask)) {
                    c->live[i] = c->live[j];
                    i = j;
                }
            }
            c->live[i].handle = 0;
            c->live[i].kind = 0;
        }
    }
    pthread_mutex_unlock(&c->live_lock);
}

static int by_kind(const void *a, const void *b)
{
    const typeof(*((MvkConnection *)0)->live) *x = a, *y = b;
    return (int)x->kind - (int)y->kind;
}

#if defined(__linux__) && defined(__x86_64__)
typedef struct VkApertureSpan {
    uint64_t start;
    uint64_t size;
} VkApertureSpan;

static pthread_mutex_t g_vk_aperture_lock = PTHREAD_MUTEX_INITIALIZER;
static VkApertureSpan *g_vk_free;
static size_t g_vk_free_count, g_vk_free_cap;
static bool g_vk_free_init;

static bool vk_free_reserve(size_t need)
{
    if (need <= g_vk_free_cap)
        return true;
    size_t cap = g_vk_free_cap ? g_vk_free_cap * 2 : 64;
    while (cap < need)
        cap *= 2;
    VkApertureSpan *next = realloc(g_vk_free, cap * sizeof(*next));
    if (!next)
        return false;
    g_vk_free = next;
    g_vk_free_cap = cap;
    return true;
}

static uint64_t vk_aperture_alloc(uint64_t size)
{
    if (!size)
        return 0;
    size = MIME_ALIGN_UP(size, 0x10000ull);
    uint64_t align = size >= (2ull << 20) ? (2ull << 20) : 0x10000ull;
    uint64_t out = 0;
    pthread_mutex_lock(&g_vk_aperture_lock);
    if (!g_vk_free_init) {
        if (vk_free_reserve(1)) {
            g_vk_free[0] = (VkApertureSpan){MIME_VK_BASE, MIME_VK_SIZE};
            g_vk_free_count = 1;
            g_vk_free_init = true;
        }
    }
    for (size_t i = 0; i < g_vk_free_count; i++) {
        uint64_t s = g_vk_free[i].start;
        uint64_t end = s + g_vk_free[i].size;
        uint64_t aligned = MIME_ALIGN_UP(s, align);
        if (aligned < s || aligned > end || end - aligned < size)
            continue;
        uint64_t tail = aligned + size;
        bool has_head = aligned > s;
        bool has_tail = tail < end;
        if (has_head && has_tail) {
            if (!vk_free_reserve(g_vk_free_count + 1))
                break;
            if (i + 1 < g_vk_free_count)
                memmove(&g_vk_free[i + 2], &g_vk_free[i + 1], (g_vk_free_count - i - 1) * sizeof(*g_vk_free));
            g_vk_free[i] = (VkApertureSpan){s, aligned - s};
            g_vk_free[i + 1] = (VkApertureSpan){tail, end - tail};
            g_vk_free_count++;
        } else if (has_head) {
            g_vk_free[i].size = aligned - s;
        } else if (has_tail) {
            g_vk_free[i] = (VkApertureSpan){tail, end - tail};
        } else {
            if (i + 1 < g_vk_free_count)
                memmove(&g_vk_free[i], &g_vk_free[i + 1], (g_vk_free_count - i - 1) * sizeof(*g_vk_free));
            g_vk_free_count--;
        }
        out = aligned;
        break;
    }
    pthread_mutex_unlock(&g_vk_aperture_lock);
    return out;
}

static void vk_aperture_free(MimeVm *vm, uint64_t ipa, uint64_t size)
{
    if (!ipa || !size || ipa < MIME_VK_BASE || ipa - MIME_VK_BASE >= MIME_VK_SIZE)
        return;
    if (vm && vm->vk_host && (ipa - MIME_VK_BASE) + size <= vm->vk_size) {
        void *dst = vm->vk_host + (ipa - MIME_VK_BASE);
        void *r = mmap(dst, (size_t)size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
        if (r == MAP_FAILED)
            mime_warn("vulkan: SLOT_VK PROT_NONE restore failed at %#llx (%llu bytes): %s",
                      (unsigned long long)ipa, (unsigned long long)size, strerror(errno));
    }
    pthread_mutex_lock(&g_vk_aperture_lock);
    size_t i = 0;
    while (i < g_vk_free_count && g_vk_free[i].start < ipa)
        i++;
    bool merge_prev = i > 0 && g_vk_free[i - 1].start + g_vk_free[i - 1].size == ipa;
    bool merge_next = i < g_vk_free_count && ipa + size == g_vk_free[i].start;
    if (merge_prev && merge_next) {
        g_vk_free[i - 1].size += size + g_vk_free[i].size;
        if (i + 1 < g_vk_free_count)
            memmove(&g_vk_free[i], &g_vk_free[i + 1], (g_vk_free_count - i - 1) * sizeof(*g_vk_free));
        g_vk_free_count--;
    } else if (merge_prev) {
        g_vk_free[i - 1].size += size;
    } else if (merge_next) {
        g_vk_free[i].start = ipa;
        g_vk_free[i].size += size;
    } else if (vk_free_reserve(g_vk_free_count + 1)) {
        if (i < g_vk_free_count)
            memmove(&g_vk_free[i + 1], &g_vk_free[i], (g_vk_free_count - i) * sizeof(*g_vk_free));
        g_vk_free[i] = (VkApertureSpan){ipa, size};
        g_vk_free_count++;
    }
    pthread_mutex_unlock(&g_vk_aperture_lock);
}

static bool aperture_track(MvkConnection *c, VkDeviceMemory mem, uint64_t ipa, uint64_t size)
{
    if (c->aperture_count == c->aperture_cap) {
        size_t cap = c->aperture_cap ? c->aperture_cap * 2 : 32;
        typeof(c->aperture_maps) next = realloc(c->aperture_maps, cap * sizeof(*next));
        if (!next)
            return false;
        c->aperture_maps = next;
        c->aperture_cap = cap;
    }
    c->aperture_maps[c->aperture_count++] = (typeof(*c->aperture_maps)){mem, ipa, size};
    return true;
}

static void aperture_unmap_memory(MvkConnection *c, VkDeviceMemory mem)
{
    for (size_t i = 0; i < c->aperture_count; i++) {
        if (c->aperture_maps[i].memory == mem) {
            uint64_t ipa = c->aperture_maps[i].ipa;
            uint64_t size = c->aperture_maps[i].size;
            c->aperture_maps[i] = c->aperture_maps[--c->aperture_count];
            vk_aperture_free(c->vm, ipa, size);
            return;
        }
    }
}

static void aperture_unmap_all(MvkConnection *c)
{
    for (size_t i = 0; i < c->aperture_count; i++)
        vk_aperture_free(c->vm, c->aperture_maps[i].ipa, c->aperture_maps[i].size);
    c->aperture_count = 0;
}
#else
static void aperture_unmap_memory(MvkConnection *c, VkDeviceMemory mem)
{
    (void)c;
    (void)mem;
}

static void aperture_unmap_all(MvkConnection *c)
{
    (void)c;
}
#endif

/* with the device idle, destroys objects the process left alive before destroying the device. */
static void destroy_leftovers(MvkConnection *c)
{
    aperture_unmap_all(c);
    pthread_mutex_lock(&c->live_lock);
    size_t n = 0;
    for (size_t i = 0; i < c->live_size; i++)
        if (c->live[i].handle)
            c->live[n++] = c->live[i];
    qsort(c->live, n, sizeof(*c->live), by_kind);
    for (size_t i = 0; i < n && c->device; i++)
        mvk_destroy_kind(&c->fn, c->device, (int)c->live[i].kind, c->live[i].handle);
    free(c->live);
    c->live = nullptr;
    c->live_size = c->live_used = 0;
    pthread_mutex_unlock(&c->live_lock);
}

/* command pool ownership prevents concurrent recording through the same pool. */
static void pool_of_put(MvkConnection *c, VkCommandBuffer buffer, VkCommandPool pool)
{
    if (!buffer)
        return;
    if ((c->buffer_pool_used + 1) * 2 > c->buffer_pool_size) {
        size_t old = c->buffer_pool_size;
        typeof(c->buffer_pools) prev = c->buffer_pools;
        c->buffer_pool_size = old ? old * 2 : 256;
        c->buffer_pools = calloc(c->buffer_pool_size, sizeof(*c->buffer_pools));
        c->buffer_pool_used = 0;
        for (size_t i = 0; i < old; i++)
            if (prev[i].buffer)
                pool_of_put(c, prev[i].buffer, prev[i].pool);
        free(prev);
    }
    size_t mask = c->buffer_pool_size - 1;
    for (size_t i = mix((uint64_t)(uintptr_t)buffer) & mask;; i = (i + 1) & mask)
        if (!c->buffer_pools[i].buffer || c->buffer_pools[i].buffer == buffer) {
            if (!c->buffer_pools[i].buffer)
                c->buffer_pool_used++;
            c->buffer_pools[i].buffer = buffer;
            c->buffer_pools[i].pool = pool;
            return;
        }
}

static VkCommandPool pool_of(MvkConnection *c, VkCommandBuffer buffer)
{
    if (!c->buffer_pool_size || !buffer)
        return VK_NULL_HANDLE;
    size_t mask = c->buffer_pool_size - 1;
    for (size_t i = mix((uint64_t)(uintptr_t)buffer) & mask; c->buffer_pools[i].buffer; i = (i + 1) & mask)
        if (c->buffer_pools[i].buffer == buffer)
            return c->buffer_pools[i].pool;
    return VK_NULL_HANDLE;
}

static void pool_of_del(MvkConnection *c, VkCommandBuffer buffer)
{
    if (!c->buffer_pool_size || !buffer)
        return;
    size_t mask = c->buffer_pool_size - 1, i = mix((uint64_t)(uintptr_t)buffer) & mask;
    while (c->buffer_pools[i].buffer && c->buffer_pools[i].buffer != buffer)
        i = (i + 1) & mask;
    if (!c->buffer_pools[i].buffer)
        return;
    c->buffer_pool_used--;
    for (size_t j = (i + 1) & mask; c->buffer_pools[j].buffer; j = (j + 1) & mask) {
        size_t nat = mix((uint64_t)(uintptr_t)c->buffer_pools[j].buffer) & mask;
        if (((j - nat) & mask) >= ((j - i) & mask)) {
            c->buffer_pools[i] = c->buffer_pools[j];
            i = j;
        }
    }
    c->buffer_pools[i].buffer = VK_NULL_HANDLE;
    c->buffer_pools[i].pool = VK_NULL_HANDLE;
}

static void pool_of_del_pool(MvkConnection *c, VkCommandPool pool)
{
    if (!c->buffer_pool_size || !pool)
        return;
    for (size_t i = 0; i < c->buffer_pool_size; i++) {
        while (c->buffer_pools[i].buffer && c->buffer_pools[i].pool == pool)
            pool_of_del(c, c->buffer_pools[i].buffer);
    }
}

#define CHUNK_BITS 16u
#define CHUNK_IDS (1u << CHUNK_BITS)
#define CHUNKS (MAX_IDS >> CHUNK_BITS)

static uint64_t table_get(MvkConnection *c, uint64_t id)
{
    if (!id || id >= MAX_IDS || !c->handle_chunks)
        return 0;
    uint64_t *chunk = __atomic_load_n(&c->handle_chunks[id >> CHUNK_BITS], __ATOMIC_ACQUIRE);
    return chunk ? __atomic_load_n(&chunk[id & (CHUNK_IDS - 1)], __ATOMIC_ACQUIRE) : 0;
}

/* the connection's thread alone sets handles. */
static void table_set(MvkConnection *c, uint64_t id, uint64_t handle)
{
    if (!id || id >= MAX_IDS || !c->handle_chunks)
        return;
    uint64_t *chunk = c->handle_chunks[id >> CHUNK_BITS];
    if (!chunk) {
        if (!handle || !(chunk = calloc(CHUNK_IDS, sizeof(uint64_t))))
            return;
        __atomic_store_n(&c->handle_chunks[id >> CHUNK_BITS], chunk, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&chunk[id & (CHUNK_IDS - 1)], handle, __ATOMIC_RELEASE);
}

static void bind(MvkConnection *c, uint64_t id, uint64_t handle)
{
    if (!id || id >= MAX_IDS)
        return;
    uint64_t old = table_get(c, id);
    table_set(c, id, handle);
    if (old && old != handle)
        reverse_del(c, old);
    if (handle)
        reverse_put(c, handle, id);
}

static uint64_t await_id(MvkConnection *c, uint64_t id);
static void stop_watcher(MvkConnection *c);

static uint64_t await_id_aside(MvkConnection *c, uint64_t id);

/* the recording worker, separate from the connection thread. */
static __thread bool t_recorder;

/*
 * an unbound id may be an asynchronous pipeline creation. the connection thread waits and binds it; recording
 * workers wait and take its handle directly.
 */
static uint64_t lookup(MvkConnection *c, uint64_t id)
{
    uint64_t handle = table_get(c, id);
    if (!handle && id && __atomic_load_n(&c->jobs, __ATOMIC_ACQUIRE))
        handle = t_recorder ? await_id_aside(c, id) : await_id(c, id);
    return handle;
}

uint64_t mvk_lookup(MvkConnection *c, uint64_t id)
{
    return lookup(c, id);
}

void mvk_bind(MvkConnection *c, uint64_t id, uint64_t handle)
{
    bind(c, id, handle);
}

/* an id that names nothing, as an object whose creation failed, is not passed to the driver as null. */
uint64_t mvk_get_handle(MvkDecoder *d, int dispatchable)
{
    uint64_t id = mvk_get_u64(d), handle = lookup(d->owner, id);
    if (id && !handle)
        d->error = 1;
    return handle;
}

void mvk_bind_id(MvkCall *c, uint64_t id, uint64_t handle)
{
    bind(c->conn, id, handle);
}

uint64_t mvk_host_id(MvkEncoder *e, uint64_t handle)
{
    return reverse_get(e->owner, handle);
}

void mvk_check(MvkCall *c, VkResult result, const char *what)
{
    if (result < 0)
        mime_warn("vulkan: %s failed (%d)", what, (int)result);
}

void mvk_unsupported(MvkCall *c, const char *what)
{
    mime_warn("vulkan: the host driver has no %s", what);
    if (c->header.reply != MVK_NO_REPLY) {
        MvkEncoder *e = mvk_reply_begin(c);
        mvk_put_u32(e, (uint32_t)VK_ERROR_FEATURE_NOT_PRESENT);
        mvk_reply_end(c);
    }
}

void mvk_malformed(MvkCall *c, const char *what)
{
    mime_warn("vulkan: malformed %s", what);
    if (c->header.reply != MVK_NO_REPLY) {
        MvkEncoder *e = mvk_reply_begin(c);
        mvk_put_u32(e, (uint32_t)VK_ERROR_INITIALIZATION_FAILED);
        mvk_reply_end(c);
    }
}

/* ------------------------------------------------------------------ replies and chains. */

/* the reply space starts with a status word the guest checks: 1 when the reply did not fit. */
MvkEncoder *mvk_reply_begin(MvkCall *c)
{
    /* calls with no waiting guest discard replies. */
    static uint8_t sink[16];
    if (c->header.reply == MVK_NO_REPLY) {
        c->out = (MvkEncoder){sink, sink + 8, sink + 8, 0, c->conn, nullptr};
        c->replying = 1;
        return &c->out;
    }
    uint8_t *base = c->conn->reply + c->header.reply;
    c->out = (MvkEncoder){base, base + 8, base + c->header.reply_size, 0, c->conn, nullptr};
    c->replying = 1;
    return &c->out;
}

void mvk_reply_end(MvkCall *c)
{
    if (c->header.reply == MVK_NO_REPLY)
        return;
    uint32_t status = c->out.overflow ? 1 : 0;
    memcpy(c->out.start, &status, 4);
}

void *mvk_get_chain(MvkDecoder *d)
{
    uint32_t type = mvk_get_u32(d);
    if (!type || d->error)
        return nullptr;
    void *s = mvk_get_chain_struct(d, (VkStructureType)type);
    if (!s)
        d->error = 1;
    return s;
}

/* allocates and links a zeroed output chain using the requested sTypes. */
void mvk_get_out_shape_into(MvkDecoder *d, void *dst, size_t size)
{
    VkBaseOutStructure *base = dst;
    memset(base, 0, size);
    base->sType = (VkStructureType)mvk_get_u32(d);
    VkBaseOutStructure *tail = base;
    for (;;) {
        uint32_t type = mvk_get_u32(d);
        if (!type || d->error)
            break;
        size_t n = mvk_struct_size((VkStructureType)type);
        if (!n) {
            d->error = 1;
            break;
        }
        VkBaseOutStructure *s = mvk_alloc(d, n);
        s->sType = (VkStructureType)type;
        tail->pNext = s;
        tail = s;
    }
}

void *mvk_get_out_shape(MvkDecoder *d, size_t size)
{
    void *s = mvk_alloc(d, size);
    mvk_get_out_shape_into(d, s, size);
    return s;
}

void mvk_reply_chain(MvkEncoder *e, const void *next)
{
    const VkBaseOutStructure *s = next;
    if (!s) {
        mvk_put_u32(e, 0);
        return;
    }
    mvk_put_u32(e, (uint32_t)s->sType);
    mvk_reply_chain_struct(e, s);
}

void mvk_put_chain(MvkEncoder *e, const void *next)
{
    mvk_put_u32(e, 0);
}

uint64_t mvk_dispatch_id(const void *object)
{
    return 0;
}

/* ------------------------------------------------------------------ instance and devices. */

#ifdef __APPLE__
/* mime's own Vulkan driver on Metal 4 runs in this process, see host/vkmetal. */
static bool load_library(MvkConnection *c)
{
    if (!c->library)
        c->library = dlopen(nullptr, RTLD_NOW);
    c->gipa = vkm_GetInstanceProcAddr;
    return c->library != nullptr;
}
#else
static bool load_library(MvkConnection *c)
{
    if (c->library)
        return true;
    c->library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!c->library) {
        mime_warn("vulkan: no vulkan loader on the host (%s)", dlerror());
        return false;
    }
    c->gipa = (PFN_vkGetInstanceProcAddr)dlsym(c->library, "vkGetInstanceProcAddr");
    return c->gipa != nullptr;
}
#endif

static bool host_has(const VkExtensionProperties *list, uint32_t count, const char *name)
{
    for (uint32_t i = 0; i < count; i++)
        if (!strcmp(list[i].extensionName, name))
            return true;
    return false;
}

static bool protocol_has(const char *name)
{
    for (const char *const *e = mvk_supported_extensions; *e; e++)
        if (!strcmp(*e, name))
            return true;
    return false;
}

/* the instance extensions of the host the protocol carries: (u32 count, then names). */
static void instance_extensions(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkEncoder *e = mvk_reply_begin(call);
    if (!load_library(c)) {
        mvk_put_u32(e, (uint32_t)VK_ERROR_INITIALIZATION_FAILED);
        mvk_reply_end(call);
        return;
    }
    PFN_vkEnumerateInstanceExtensionProperties enumerate =
        (PFN_vkEnumerateInstanceExtensionProperties)c->gipa(nullptr, "vkEnumerateInstanceExtensionProperties");
    PFN_vkEnumerateInstanceVersion version = (PFN_vkEnumerateInstanceVersion)c->gipa(nullptr, "vkEnumerateInstanceVersion");
    uint32_t count = 0, api = VK_API_VERSION_1_0;
    enumerate(nullptr, &count, nullptr);
    VkExtensionProperties *list = calloc(count ? count : 1, sizeof(*list));
    enumerate(nullptr, &count, list);
    if (version)
        version(&api);
    mvk_put_u32(e, (uint32_t)VK_SUCCESS);
    mvk_put_u32(e, api);
    /* the guest's window system stands on the host's surfaces. */
    static const VkExtensionProperties wsi[] = {
        {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_SURFACE_SPEC_VERSION},
        {"VK_KHR_win32_surface", 6},
        {VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME, VK_KHR_GET_SURFACE_CAPABILITIES_2_SPEC_VERSION},
        {VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME, VK_EXT_SWAPCHAIN_COLOR_SPACE_SPEC_VERSION},
    };
    uint32_t wsi_count = host_has(list, count, VK_KHR_SURFACE_EXTENSION_NAME) ? 3 : 0;
    if (wsi_count && host_has(list, count, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME))
        wsi_count++;
    uint32_t n = wsi_count;
    for (uint32_t i = 0; i < count; i++)
        if (protocol_has(list[i].extensionName))
            n++;
    mvk_put_u32(e, n);
    for (uint32_t i = 0; i < wsi_count; i++)
        mvk_put_bytes(e, &wsi[i], sizeof(wsi[i]));
    for (uint32_t i = 0; i < count; i++)
        if (protocol_has(list[i].extensionName))
            mvk_put_bytes(e, &list[i], sizeof(list[i]));
    free(list);
    mvk_reply_end(call);
}

/* ------------------------------------------------------------------ shared instances. */

/* zero request ids so equivalent requests from different processes compare equal with memcmp. */
typedef struct Request {
    uint8_t *bytes;
    size_t size;
} Request;

static void request_free(Request *r)
{
    free(r->bytes);
    *r = (Request){};
}

static bool request_same(const Request *a, const Request *b)
{
    return a->size && a->size == b->size && !memcmp(a->bytes, b->bytes, a->size);
}

/* a copy of the call's payload with the 64 bit ids at the offsets zeroed. */
static bool request_make(Request *r, const MvkDecoder *d, const size_t *ids, size_t count)
{
    size_t size = (size_t)(d->end - d->start);
    uint8_t *bytes = size ? malloc(size) : nullptr;
    if (!bytes)
        return false;
    memcpy(bytes, d->start, size);
    for (size_t i = 0; i < count; i++) {
        if (ids[i] > size || size - ids[i] < 8) {
            free(bytes);
            return false;
        }
        memset(bytes + ids[i], 0, 8);
    }
    r->bytes = bytes;
    r->size = size;
    return true;
}

static bool request_copy(Request *to, const Request *from)
{
    to->bytes = malloc(from->size ? from->size : 1);
    if (!to->bytes)
        return false;
    memcpy(to->bytes, from->bytes, from->size);
    to->size = from->size;
    return true;
}

/*
 * connections with identical requests share an instance, allowing them to reuse spare devices created on it.
 * the last connection destroys the instance unless a spare keeps it alive until machine shutdown.
 */
#define SPARES_MAX 2

/* a device made ahead, with what the host keeps of it and the request it was made for. */
typedef struct Spare {
    MvkConnection *shell;
    Request key;
    uint64_t made; /* when, in the host's nanoseconds. */
} Spare;

typedef struct HostInstance {
    struct HostInstance *next;
    Request key;
    uint32_t refs;
    bool presented; /* made a surface of a window, see instance_release. */
    MvkConnection base; /* the library, the instance and its commands, never a device. */
    /* the extensions the host has, and the ones and the version the instance was made with, see instance_covers. */
    VkExtensionProperties *offered, *enabled;
    uint32_t offered_count, enabled_count;
    uint32_t api_version;
    Spare spares[SPARES_MAX];
} HostInstance;

static HostInstance *g_instances;
static pthread_mutex_t g_instance_lock = PTHREAD_MUTEX_INITIALIZER;

void mime_gpu_teardown_enter(void);
void mime_gpu_teardown_leave(void);
static void spare_destroy(HostInstance *hi);

/* creates an instance with only available host layers and extensions. */
/* the version an instance is asked for, without its patch: none named is vulkan 1.0. */
static uint32_t requested_api(const VkInstanceCreateInfo *info)
{
    uint32_t version = info->pApplicationInfo ? info->pApplicationInfo->apiVersion : 0;
    return version ? VK_MAKE_API_VERSION(0, VK_API_VERSION_MAJOR(version), VK_API_VERSION_MINOR(version), 0)
                   : VK_API_VERSION_1_0;
}

static HostInstance *instance_make(VkInstanceCreateInfo info, MvkDecoder *d, VkResult *result)
{
    *result = VK_ERROR_INITIALIZATION_FAILED;
    HostInstance *hi = calloc(1, sizeof(*hi));
    if (!hi) {
        *result = VK_ERROR_OUT_OF_HOST_MEMORY;
        return nullptr;
    }
    MvkConnection *b = &hi->base;
    if (!load_library(b)) {
        free(hi);
        return nullptr;
    }
    PFN_vkEnumerateInstanceExtensionProperties enumerate =
        (PFN_vkEnumerateInstanceExtensionProperties)b->gipa(nullptr, "vkEnumerateInstanceExtensionProperties");
    uint32_t count = 0;
    enumerate(nullptr, &count, nullptr);
    VkExtensionProperties *list = calloc(count ? count : 1, sizeof(*list));
    enumerate(nullptr, &count, list);
    const char **names = mvk_alloc(d, sizeof(char *) * (info.enabledExtensionCount + 16));
    if (!names) {
        dlclose(b->library);
        free(list);
        free(hi);
        *result = VK_ERROR_OUT_OF_HOST_MEMORY;
        return nullptr;
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < info.enabledExtensionCount; i++)
        if (host_has(list, count, info.ppEnabledExtensionNames[i]) &&
            strcmp(info.ppEnabledExtensionNames[i], VK_KHR_SURFACE_EXTENSION_NAME))
            names[n++] = info.ppEnabledExtensionNames[i];
    /* the host surfaces the presenter makes on the guest's behalf. */
    for (const char *const *x = mvk_wsi_instance_extensions; *x; x++) {
        bool named = false;
        for (uint32_t i = 0; i < n; i++)
            named |= !strcmp(names[i], *x);
        if (!named && host_has(list, count, *x))
            names[n++] = *x;
    }
    info.enabledLayerCount = 0;
    info.ppEnabledLayerNames = nullptr;
    info.enabledExtensionCount = n;
    info.ppEnabledExtensionNames = names;
    hi->offered = list;
    hi->offered_count = count;
    hi->enabled = calloc(n ? n : 1, sizeof(*hi->enabled));
    for (uint32_t i = 0; hi->enabled && i < n; i++)
        snprintf(hi->enabled[i].extensionName, sizeof(hi->enabled[i].extensionName), "%s", names[i]);
    hi->enabled_count = hi->enabled ? n : 0;
    hi->api_version = requested_api(&info);
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)b->gipa(nullptr, "vkCreateInstance");
    *result = hi->enabled ? create(&info, nullptr, &b->instance) : VK_ERROR_OUT_OF_HOST_MEMORY;
    if (*result != VK_SUCCESS) {
        dlclose(b->library);
        free(hi->offered);
        free(hi->enabled);
        free(hi);
        return nullptr;
    }
    mvk_load_dispatch(&b->fn, b->gipa, b->instance, nullptr, nullptr);
    mvk_budget_hook(b);
    hi->refs = 1;
    return hi;
}

/* acquires a reference to an existing matching instance or creates one. */
static HostInstance *instance_hold(Request *key, VkInstanceCreateInfo info, MvkDecoder *d, VkResult *result)
{
    pthread_mutex_lock(&g_instance_lock);
    for (HostInstance *hi = g_instances; hi; hi = hi->next) {
        if (request_same(&hi->key, key)) {
            hi->refs++;
            pthread_mutex_unlock(&g_instance_lock);
            *result = VK_SUCCESS;
            return hi;
        }
    }
    HostInstance *hi = instance_make(info, d, result);
    if (hi) {
        hi->key = *key;
        *key = (Request){};
        hi->next = g_instances;
        g_instances = hi;
    }
    pthread_mutex_unlock(&g_instance_lock);
    return hi;
}

void mvk_instance_presented(MvkConnection *c)
{
    pthread_mutex_lock(&g_instance_lock);
    if (c->host_instance)
        c->host_instance->presented = true;
    pthread_mutex_unlock(&g_instance_lock);
}

static void instance_release(HostInstance *hi)
{
    pthread_mutex_lock(&g_instance_lock);
    bool last = --hi->refs == 0;
    /*
     * the NVIDIA driver keeps its entry points of libwayland-client in one table for the process, and clears it when
     * an instance that made a swapchain on a Wayland surface goes: the next acquire or present of any other instance
     * then calls through null. an instance that presented stays, for the next request like its own.
     */
    bool kept = last && hi->presented;
    if (last && !kept)
        for (HostInstance **link = &g_instances; *link; link = &(*link)->next)
            if (*link == hi) {
                *link = hi->next;
                break;
            }
    pthread_mutex_unlock(&g_instance_lock);
    if (!last)
        return;
    spare_destroy(hi);
    if (kept)
        return;
    mime_gpu_teardown_enter();
    hi->base.fn.vkDestroyInstance(hi->base.instance, nullptr);
    mime_gpu_teardown_leave();
    dlclose(hi->base.library);
    request_free(&hi->key);
    free(hi->offered);
    free(hi->enabled);
    free(hi);
}

/*
 * whether the instance has the version and every extension a request names, leaving out the extensions the host lacks
 * as instance_make does.
 */
static bool instance_covers(const HostInstance *hi, const VkInstanceCreateInfo *info)
{
    if (requested_api(info) > hi->api_version)
        return false;
    for (uint32_t i = 0; i < info->enabledExtensionCount; i++)
        if (host_has(hi->offered, hi->offered_count, info->ppEnabledExtensionNames[i]) &&
            !host_has(hi->enabled, hi->enabled_count, info->ppEnabledExtensionNames[i]))
            return false;
    return true;
}

static void create_instance(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    uint64_t id = mvk_get_u64(d);
    VkInstanceCreateInfo info;
    mvk_get_VkInstanceCreateInfo(d, &info);
    MvkEncoder *e = mvk_reply_begin(call);
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    if (!d->error && c->instance) {
        /*
         * a process has one host instance. another instance of the guest is that one too, as the one a program
         * makes after dxgi made its own to list the adapters, or after it destroyed its first. the first one stays
         * for the life of the connection, with the physical devices and the device bound to it, so a request it
         * does not cover is refused as a driver refuses a version it lacks.
         */
        if (c->host_instance && instance_covers(c->host_instance, &info)) {
            bind(c, id, (uint64_t)(uintptr_t)c->instance);
            result = VK_SUCCESS;
        } else if (c->host_instance) {
            result = VK_ERROR_INCOMPATIBLE_DRIVER;
        }
    } else if (!d->error && load_library(c)) {
        Request key = {};
        static const size_t id_at = 0;
        request_make(&key, d, &id_at, 1);
        HostInstance *hi = instance_hold(&key, info, d, &result);
        request_free(&key);
        if (hi) {
            c->host_instance = hi;
            c->instance = hi->base.instance;
            c->fn = hi->base.fn;
            bind(c, id, (uint64_t)(uintptr_t)c->instance);
        }
    }
    mvk_put_u32(e, (uint32_t)result);
    mvk_reply_end(call);
}

/*
 * whether devices take video memory the driver may page out, as WDDM does. without it NVIDIA moves system memory the
 * cpu does not map into video memory for programs its profiles name by engine, until the gpu is full to the last page
 * and no process can make a device. a device of such a program without pageable memory turns that on for the whole
 * process, so every device takes it. the budget places that memory within its margin instead.
 */
static bool has_pageable(MvkConnection *c, VkPhysicalDevice physical, const VkExtensionProperties *list, uint32_t count)
{
    if (!host_has(list, count, VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME) ||
        !host_has(list, count, VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME))
        return false;
    VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageable = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT};
    VkPhysicalDeviceFeatures2 supported = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &pageable};
    c->fn.vkGetPhysicalDeviceFeatures2(physical, &supported);
    return pageable.pageableDeviceLocalMemory;
}

/* creates a temporary device to query which memory types can be exposed zero-copy via SLOT_VK DMA-BUF or host import. */
static uint32_t probe_importable_types(MvkConnection *c, VkPhysicalDevice physical)
{
    uint32_t count = 0;
    c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
    VkExtensionProperties *list = calloc(count ? count : 1, sizeof(*list));
    c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list);
#if defined(__linux__) && defined(__x86_64__)
    const char *no_aperture = getenv("MIME_VK_NO_DMABUF_APERTURE");
    bool has_dmabuf = (!no_aperture || strcmp(no_aperture, "1") != 0) &&
                      host_has(list, count, VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME) &&
                      host_has(list, count, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME) &&
                      host_has(list, count, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
    if (has_dmabuf) {
        VkPhysicalDeviceMemoryProperties mem_props = {};
        c->fn.vkGetPhysicalDeviceMemoryProperties(physical, &mem_props);
        uint32_t cached_bits = 0, coherent_bits = 0, local_bits = 0;
        for (uint32_t i = 0; i < mem_props.memoryTypeCount && i < 31; i++) {
            VkMemoryPropertyFlags f = mem_props.memoryTypes[i].propertyFlags;
            bool coherent = (f & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                            (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            /* video memory the cpu reaches through a resizable bar: the guest maps it write combined. */
            if (f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
                if (coherent)
                    local_bits |= 1u << i;
                continue;
            }
            if ((f & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                      VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) ==
                (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                 VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
                cached_bits |= 1u << i;
            if (coherent)
                coherent_bits |= 1u << i;
        }
        uint32_t cand = (cached_bits ? cached_bits : coherent_bits) | local_bits;
        if (cand) {
            float priority = 1.0f;
            VkDeviceQueueCreateInfo queue = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, &priority};
            const char *exts[] = {
                VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
                VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
                VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
            };
            VkDeviceCreateInfo info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &queue, 0, nullptr, 3, exts,
                                       nullptr};
            VkDevice device = VK_NULL_HANDLE;
            if (c->fn.vkCreateDevice(physical, &info, nullptr, &device) == VK_SUCCESS) {
                PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)c->gipa(c->instance, "vkGetDeviceProcAddr");
                PFN_vkCreateBuffer create_buf = (PFN_vkCreateBuffer)gdpa(device, "vkCreateBuffer");
                PFN_vkGetBufferMemoryRequirements get_req =
                    (PFN_vkGetBufferMemoryRequirements)gdpa(device, "vkGetBufferMemoryRequirements");
                PFN_vkDestroyBuffer destroy_buf = (PFN_vkDestroyBuffer)gdpa(device, "vkDestroyBuffer");
                PFN_vkAllocateMemory alloc_mem = (PFN_vkAllocateMemory)gdpa(device, "vkAllocateMemory");
                PFN_vkFreeMemory free_mem = (PFN_vkFreeMemory)gdpa(device, "vkFreeMemory");
                PFN_vkGetMemoryFdKHR get_fd = (PFN_vkGetMemoryFdKHR)gdpa(device, "vkGetMemoryFdKHR");
                PFN_vkDestroyDevice destroy = (PFN_vkDestroyDevice)gdpa(device, "vkDestroyDevice");
                uint32_t dmabuf_bits = 0;
                if (create_buf && get_req && destroy_buf && alloc_mem && free_mem && get_fd) {
                    VkExternalMemoryBufferCreateInfo ext_buf = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
                                                                nullptr,
                                                                VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
                    VkBufferCreateInfo bci = {
                        VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                        &ext_buf,
                        0,
                        65536,
                        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                        VK_SHARING_MODE_EXCLUSIVE,
                        0,
                        nullptr,
                    };
                    VkBuffer buf = VK_NULL_HANDLE;
                    if (create_buf(device, &bci, nullptr, &buf) == VK_SUCCESS) {
                        VkMemoryRequirements req = {};
                        get_req(device, buf, &req);
                        destroy_buf(device, buf, nullptr);
                        cand &= req.memoryTypeBits;
                        for (uint32_t i = 0; i < mem_props.memoryTypeCount && i < 31; i++) {
                            if (!(cand & (1u << i)))
                                continue;
                            VkExportMemoryAllocateInfo exp = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, nullptr,
                                                              VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
                            VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &exp, 65536, i};
                            VkDeviceMemory mem = VK_NULL_HANDLE;
                            if (alloc_mem(device, &mai, nullptr, &mem) != VK_SUCCESS)
                                continue;
                            VkMemoryGetFdInfoKHR fi = {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, nullptr, mem,
                                                       VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
                            int fd = -1;
                            if (get_fd(device, &fi, &fd) == VK_SUCCESS && fd >= 0) {
                                void *p = mmap(nullptr, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
                                close(fd);
                                if (p != MAP_FAILED) {
                                    *(volatile uint32_t *)p = 0x5a5a5a5au;
                                    munmap(p, 65536);
                                    dmabuf_bits |= 1u << i;
                                }
                            }
                            free_mem(device, mem, nullptr);
                        }
                    }
                }
                if (destroy)
                    destroy(device, nullptr);
                if (dmabuf_bits) {
                    free(list);
                    return dmabuf_bits | MVK_IMPORT_DMABUF_APERTURE;
                }
            }
        }
    }
#endif
    bool has = host_has(list, count, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
    free(list);
    if (!has)
        return 0;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, &priority};
    const char *ext = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    VkDeviceCreateInfo info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &queue, 0, nullptr, 1, &ext, nullptr};
    VkDevice device;
    if (c->fn.vkCreateDevice(physical, &info, nullptr, &device) != VK_SUCCESS)
        return 0;
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)c->gipa(c->instance, "vkGetDeviceProcAddr");
    PFN_vkGetMemoryHostPointerPropertiesEXT props =
        (PFN_vkGetMemoryHostPointerPropertiesEXT)gdpa(device, "vkGetMemoryHostPointerPropertiesEXT");
    PFN_vkDestroyDevice destroy = (PFN_vkDestroyDevice)gdpa(device, "vkDestroyDevice");
    uint32_t bits = 0;
    void *probe = aligned_alloc(65536, 65536);
    VkMemoryHostPointerPropertiesEXT out = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    if (probe && props &&
        props(device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, probe, &out) == VK_SUCCESS)
        bits = out.memoryTypeBits;
    free(probe);
    destroy(device, nullptr);
    return bits;
}

/*
 * cache importable memory types by device and driver for the process lifetime; creating a query device takes
 * 70 ms.
 */
static struct {
    uint32_t vendor, device, driver;
    char name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    char uuids[2 * VK_UUID_SIZE * 2 + 1]; /* the device's and the driver's, in hex. */
    uint32_t bits;
} g_importable[8];
static uint32_t g_importable_count;
static pthread_mutex_t g_importable_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * persist the result to avoid 70 ms of driver work ahead of the first program at each start. the cache key
 * includes device and driver names, versions and UUIDs, so updates cannot reuse old results. ignore malformed
 * lines and only append to the file.
 */
#define IMPORT_CACHE_NAME "vulkan-import-cache"
#define IMPORT_CACHE_HEADER "mime vulkan import cache 3"

static void import_cache_path(char *out, size_t size)
{
    const MimePaths *paths = mime_daemon_paths();
    snprintf(out, size, "%s/%s", paths ? paths->cache : "", IMPORT_CACHE_NAME);
}

static void import_uuids(MvkConnection *c, VkPhysicalDevice physical, char out[2 * VK_UUID_SIZE * 2 + 1])
{
    out[0] = 0;
    if (!c->fn.vkGetPhysicalDeviceProperties2)
        return;
    VkPhysicalDeviceIDProperties id = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
    c->fn.vkGetPhysicalDeviceProperties2(physical, &props);
    for (uint32_t i = 0; i < VK_UUID_SIZE; i++)
        snprintf(out + i * 2, 3, "%02x", id.deviceUUID[i]);
    for (uint32_t i = 0; i < VK_UUID_SIZE; i++)
        snprintf(out + (VK_UUID_SIZE + i) * 2, 3, "%02x", id.driverUUID[i]);
}

/* the lines of the file that name this device, with the lock held. */
static bool import_cache_find(const VkPhysicalDeviceProperties *props, const char *uuids, uint32_t *bits)
{
    char path[MIME_PATH_MAX];
    import_cache_path(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    char line[512];
    bool found = false, valid = fgets(line, sizeof(line), f) && !strncmp(line, IMPORT_CACHE_HEADER, strlen(IMPORT_CACHE_HEADER));
    while (valid && fgets(line, sizeof(line), f)) {
        unsigned vendor, device, driver, mask;
        char uuid_text[2 * VK_UUID_SIZE * 2 + 8];
        int name_at = 0;
        if (sscanf(line, "%x %x %x %64s %x %n", &vendor, &device, &driver, uuid_text, &mask, &name_at) < 5 || !name_at)
            continue;
        char *name = line + name_at;
        name[strcspn(name, "\n")] = 0;
        if (vendor == props->vendorID && device == props->deviceID && driver == props->driverVersion &&
            !strcmp(uuid_text, uuids[0] ? uuids : "-") && !strcmp(name, props->deviceName)) {
            *bits = mask;
            found = true;
        }
    }
    fclose(f);
    return found;
}

static void import_cache_add(const VkPhysicalDeviceProperties *props, const char *uuids, uint32_t bits)
{
    char path[MIME_PATH_MAX];
    import_cache_path(path, sizeof(path));
    bool fresh = true;
    FILE *check = fopen(path, "r");
    if (check) {
        char line[128];
        fresh = !(fgets(line, sizeof(line), check) && !strncmp(line, IMPORT_CACHE_HEADER, strlen(IMPORT_CACHE_HEADER)));
        fclose(check);
    }
    FILE *f = fopen(path, fresh ? "w" : "a");
    if (!f)
        return;
    if (fresh)
        fprintf(f, "%s\n", IMPORT_CACHE_HEADER);
    fprintf(f, "%x %x %x %s %x %s\n", props->vendorID, props->deviceID, props->driverVersion, uuids[0] ? uuids : "-", bits,
            props->deviceName);
    fclose(f);
}

static uint32_t importable_types(MvkConnection *c, VkPhysicalDevice physical)
{
    const char *no_aperture = getenv("MIME_VK_NO_DMABUF_APERTURE");
    bool skip_cache = no_aperture && !strcmp(no_aperture, "1");
    VkPhysicalDeviceProperties props;
    c->fn.vkGetPhysicalDeviceProperties(physical, &props);
    char uuids[2 * VK_UUID_SIZE * 2 + 1];
    import_uuids(c, physical, uuids);
    pthread_mutex_lock(&g_importable_lock);
    for (uint32_t i = 0; !skip_cache && i < g_importable_count; i++) {
        if (g_importable[i].vendor == props.vendorID && g_importable[i].device == props.deviceID &&
            g_importable[i].driver == props.driverVersion && !strcmp(g_importable[i].name, props.deviceName) &&
            !strcmp(g_importable[i].uuids, uuids)) {
            uint32_t bits = g_importable[i].bits;
            pthread_mutex_unlock(&g_importable_lock);
            return bits;
        }
    }
    uint32_t bits = 0;
    bool known = !skip_cache && import_cache_find(&props, uuids, &bits);
    pthread_mutex_unlock(&g_importable_lock);
    if (!known) {
        bits = probe_importable_types(c, physical);
        if (skip_cache)
            return bits;
        pthread_mutex_lock(&g_importable_lock);
        import_cache_add(&props, uuids, bits);
    } else {
        pthread_mutex_lock(&g_importable_lock);
    }
    if (g_importable_count < sizeof(g_importable) / sizeof(g_importable[0])) {
        g_importable[g_importable_count].vendor = props.vendorID;
        g_importable[g_importable_count].device = props.deviceID;
        g_importable[g_importable_count].driver = props.driverVersion;
        snprintf(g_importable[g_importable_count].name, sizeof(g_importable[0].name), "%s", props.deviceName);
        snprintf(g_importable[g_importable_count].uuids, sizeof(g_importable[0].uuids), "%s", uuids);
        g_importable[g_importable_count++].bits = bits;
    }
    pthread_mutex_unlock(&g_importable_lock);
    return bits;
}

/* binds the guest's ids to the physical devices; replies with their count and importable memory types. */
static void physical_devices(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    uint32_t want = mvk_get_u32(d);
    uint64_t ids[MAX_PHYSICAL_DEVICES];
    for (uint32_t i = 0; i < want && i < MAX_PHYSICAL_DEVICES; i++)
        ids[i] = mvk_get_u64(d);
    MvkEncoder *e = mvk_reply_begin(call);
    VkPhysicalDevice devices[MAX_PHYSICAL_DEVICES];
    uint32_t count = MAX_PHYSICAL_DEVICES;
    VkResult result = c->instance ? c->fn.vkEnumeratePhysicalDevices(c->instance, &count, devices)
                                  : VK_ERROR_INITIALIZATION_FAILED;
    if (result < 0)
        count = 0;
    if (count > want)
        count = want;
    for (uint32_t i = 0; i < count; i++)
        bind(c, ids[i], (uint64_t)(uintptr_t)devices[i]);
    mvk_put_u32(e, (uint32_t)(result < 0 ? result : VK_SUCCESS));
    mvk_put_u32(e, count);
    for (uint32_t i = 0; i < count; i++)
        mvk_put_u32(e, importable_types(c, devices[i]));
    mvk_reply_end(call);
}

static void device_extensions(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkPhysicalDevice physical = (VkPhysicalDevice)mvk_get_handle(d, 1);
    MvkEncoder *e = mvk_reply_begin(call);
    uint32_t count = 0;
    if (!physical || c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) < 0) {
        mvk_put_u32(e, (uint32_t)VK_ERROR_INITIALIZATION_FAILED);
        mvk_reply_end(call);
        return;
    }
    VkExtensionProperties *list = calloc(count ? count : 1, sizeof(*list));
    c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list);
    mvk_put_u32(e, (uint32_t)VK_SUCCESS);
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++)
        if (protocol_has(list[i].extensionName) || mvk_wsi_device_extension(list[i].extensionName))
            n++;
    /* the guest sees one video extension; the host manages device requirements and codec details. */
    bool video = mvk_video_offered(c, physical);
    mvk_put_u32(e, n + (video ? 1 : 0));
    for (uint32_t i = 0; i < count; i++)
        if (protocol_has(list[i].extensionName) || mvk_wsi_device_extension(list[i].extensionName))
            mvk_put_bytes(e, &list[i], sizeof(list[i]));
    if (video) {
        VkExtensionProperties decode = {MVK_VIDEO_DECODE_EXTENSION, 1};
        mvk_put_bytes(e, &decode, sizeof(decode));
    }
    free(list);
    mvk_reply_end(call);
}

/*
 * all buffers allow imported host memory handles so they can bind guest RAM. the wrapper only sees the device, and each
 * device keeps the driver function of its own driver: with two gpus, one driver's function on the other's device
 * crashes. connections that adopt a device share its entry, which goes with the device.
 */
#define IMPORT_DEVICES 256

static pthread_mutex_t g_import_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    VkDevice device;
    PFN_vkCreateBuffer create;
    VkExternalMemoryHandleTypeFlags handle_types;
} g_import_devices[IMPORT_DEVICES];

static bool import_device_add(VkDevice device, PFN_vkCreateBuffer create, VkExternalMemoryHandleTypeFlags handle_types)
{
    bool added = false;
    pthread_mutex_lock(&g_import_lock);
    for (int i = 0; i < IMPORT_DEVICES && !added; i++)
        if (!g_import_devices[i].device) {
            g_import_devices[i].device = device;
            g_import_devices[i].create = create;
            g_import_devices[i].handle_types = handle_types;
            added = true;
        }
    pthread_mutex_unlock(&g_import_lock);
    return added;
}

static void import_device_forget(VkDevice device)
{
    pthread_mutex_lock(&g_import_lock);
    for (int i = 0; device && i < IMPORT_DEVICES; i++)
        if (g_import_devices[i].device == device)
            g_import_devices[i].device = VK_NULL_HANDLE;
    pthread_mutex_unlock(&g_import_lock);
}

static VKAPI_ATTR VkResult VKAPI_CALL create_importable_buffer(VkDevice device, const VkBufferCreateInfo *info,
                                                               const VkAllocationCallbacks *allocator,
                                                               VkBuffer *buffer)
{
    PFN_vkCreateBuffer create = nullptr;
    VkExternalMemoryHandleTypeFlags handle_types = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    pthread_mutex_lock(&g_import_lock);
    for (int i = 0; i < IMPORT_DEVICES && !create; i++)
        if (g_import_devices[i].device == device) {
            create = g_import_devices[i].create;
            handle_types = g_import_devices[i].handle_types;
        }
    pthread_mutex_unlock(&g_import_lock);
    if (!create)
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (const VkBaseInStructure *s = info->pNext; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO)
            return create(device, info, allocator, buffer);
    VkExternalMemoryBufferCreateInfo external = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, info->pNext,
                                                 handle_types};
    VkBufferCreateInfo copy = *info;
    copy.pNext = &external;
    return create(device, &copy, allocator, buffer);
}

/*
 * creates the requested device and binds queue ids from d. spare device requests have zero ids, so they bind
 * nothing.
 */
static VkResult device_create(MvkConnection *c, MvkDecoder *d, VkPhysicalDevice physical, uint64_t id,
                              VkDeviceCreateInfo info, uint32_t queues)
{
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    if (!d->error && physical && !c->device) {
        uint32_t count = 0;
        c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
        VkExtensionProperties *list = calloc(count ? count : 1, sizeof(*list));
        c->fn.vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list);
        const char **names = mvk_alloc(d, sizeof(char *) * (info.enabledExtensionCount + 48));
        if (!names) {
            free(list);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        uint32_t n = 0;
        bool video = false;
        for (uint32_t i = 0; i < info.enabledExtensionCount; i++) {
            if (!strcmp(info.ppEnabledExtensionNames[i], MVK_VIDEO_DECODE_EXTENSION))
                video = true;
            else if (host_has(list, count, info.ppEnabledExtensionNames[i]))
                names[n++] = info.ppEnabledExtensionNames[i];
        }
        /* the extensions decoding needs, and the layouts of images decoding keeps. */
        VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR unified_features = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR};
        VkPhysicalDeviceVideoMaintenance1FeaturesKHR maintenance_features = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_MAINTENANCE_1_FEATURES_KHR, &unified_features};
        VkPhysicalDeviceVideoDecodeVP9FeaturesKHR vp9_features = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_DECODE_VP9_FEATURES_KHR, &maintenance_features};
        bool independent = false;
        video = video && mvk_video_offered(c, physical);
        bool unified = false;
        /* the decode queue, which the guest did not ask for. */
        float queue_priority = 1.0f;
        if (video) {
            uint32_t family = mvk_video_queue_family(c, physical);
            bool has_family = family == ~0u;
            for (uint32_t i = 0; i < info.queueCreateInfoCount; i++)
                has_family |= info.pQueueCreateInfos[i].queueFamilyIndex == family;
            if (family == ~0u) {
                video = false;
            } else if (!has_family) {
                VkDeviceQueueCreateInfo *queue_list = mvk_alloc(d, sizeof(*queue_list) * (info.queueCreateInfoCount + 1));
                if (!queue_list) {
                    free(list);
                    return VK_ERROR_OUT_OF_HOST_MEMORY;
                }
                memcpy(queue_list, info.pQueueCreateInfos, sizeof(*queue_list) * info.queueCreateInfoCount);
                queue_list[info.queueCreateInfoCount] = (VkDeviceQueueCreateInfo){
                    VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &queue_priority};
                info.pQueueCreateInfos = queue_list;
                info.queueCreateInfoCount++;
            }
        }
        uint32_t video_codecs = 0;
        bool has_vp9 = false;
        if (video) {
            const char *video_names[8];
            size_t video_count = mvk_video_extensions(c, physical, video_names, &video_codecs);
            for (size_t i = 0; i < video_count; i++) {
                names[n++] = video_names[i];
                has_vp9 |= !strcmp(video_names[i], VK_KHR_VIDEO_DECODE_VP9_EXTENSION_NAME);
            }
            if (host_has(list, count, VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME)) {
                bool dup = false;
                for (uint32_t i = 0; i < n; i++)
                    dup |= !strcmp(names[i], VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME);
                if (!dup)
                    names[n++] = VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME;
                unified = true;
            }
            if (host_has(list, count, VK_KHR_VIDEO_MAINTENANCE_1_EXTENSION_NAME)) {
                names[n++] = VK_KHR_VIDEO_MAINTENANCE_1_EXTENSION_NAME;
                independent = true;
            }
        }
        /* a driver that is not fully conformant says so through an extension that must be on. */
        if (host_has(list, count, "VK_KHR_portability_subset")) {
            bool named = false;
            for (uint32_t i = 0; i < n; i++)
                named |= !strcmp(names[i], "VK_KHR_portability_subset");
            if (!named)
                names[n++] = "VK_KHR_portability_subset";
        }
        c->host_import = host_has(list, count, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
        if (c->host_import)
            names[n++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
        /* host WSI zero-copy DMA-BUF + explicit sync + cross-process sharing extensions (deduplicated). */
        for (const char *const *x = mvk_wsi_host_device_extensions; *x; x++) {
            bool dup = false;
            for (uint32_t i = 0; i < n; i++)
                dup |= !strcmp(names[i], *x);
            if (!dup && host_has(list, count, *x))
                names[n++] = *x;
        }
#ifdef __APPLE__
        /* on macOS they cross as Metal textures and shared events, see vkshare.c. */
        if (host_has(list, count, "VK_EXT_external_memory_metal") && host_has(list, count, "VK_EXT_metal_objects")) {
            names[n++] = "VK_EXT_external_memory_metal";
            names[n++] = "VK_EXT_metal_objects";
        }
#endif
        /* the presenter's swapchains, whether the guest presents or not. */
        bool swapchain = false;
        for (uint32_t i = 0; i < n; i++)
            swapchain |= !strcmp(names[i], VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        if (!swapchain && host_has(list, count, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
            names[n++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        /* and what describes their frames to a compositor that shows high dynamic range. */
        c->hdr_metadata = host_has(list, count, VK_EXT_HDR_METADATA_EXTENSION_NAME);
        bool metadata = false;
        for (uint32_t i = 0; i < n; i++)
            metadata |= !strcmp(names[i], VK_EXT_HDR_METADATA_EXTENSION_NAME);
        if (c->hdr_metadata && !metadata)
            names[n++] = VK_EXT_HDR_METADATA_EXTENSION_NAME;
        /*
         * honor VK_EXT_pageable_device_local_memory when the guest asks for it (or MIME_VK_PAGEABLE=1), instead of
         * forcing it on every device: enabling pageableDeviceLocalMemory adds ~20 ms to NVIDIA vkCreateDevice while
         * budget.c already spills past-budget device-local allocations to system memory at zero device-init cost.
         */
        VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageable = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT, nullptr, VK_TRUE};
        const char *force_pageable = getenv("MIME_VK_PAGEABLE");
        bool want_pageable = force_pageable && !strcmp(force_pageable, "1");
        for (const VkBaseInStructure *s = info.pNext; s && !want_pageable; s = s->pNext)
            if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT &&
                ((const VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT *)s)->pageableDeviceLocalMemory)
                want_pageable = true;
        c->pageable = want_pageable && has_pageable(c, physical, list, count);
        if (c->pageable) {
            bool named_pageable = false, named_priority = false;
            for (uint32_t i = 0; i < n; i++) {
                named_pageable |= !strcmp(names[i], VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME);
                named_priority |= !strcmp(names[i], VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
            }
            if (!named_pageable)
                names[n++] = VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME;
            if (!named_priority)
                names[n++] = VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME;
            bool chained = false;
            for (VkBaseOutStructure *s = (VkBaseOutStructure *)info.pNext; s; s = s->pNext)
                if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT) {
                    ((VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT *)s)->pageableDeviceLocalMemory = VK_TRUE;
                    chained = true;
                }
            if (!chained) {
                pageable.pNext = (void *)info.pNext;
                info.pNext = &pageable;
            }
        }
        bool timeline_extension = host_has(list, count, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
        free(list);
        info.enabledLayerCount = 0;
        /* timeline semaphores hand presents to the presenting thread: on whenever the GPU has them. */
        VkPhysicalDeviceTimelineSemaphoreFeatures timeline = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
        VkPhysicalDeviceFeatures2 query = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &timeline};
        c->fn.vkGetPhysicalDeviceFeatures2(physical, &query);
        bool named = false;
        for (VkBaseOutStructure *s = (VkBaseOutStructure *)info.pNext; s && timeline.timelineSemaphore; s = s->pNext) {
            if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
                ((VkPhysicalDeviceVulkan12Features *)s)->timelineSemaphore = VK_TRUE;
                named = true;
            } else if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES) {
                ((VkPhysicalDeviceTimelineSemaphoreFeatures *)s)->timelineSemaphore = VK_TRUE;
                named = true;
            }
        }
        if (timeline.timelineSemaphore && !named) {
            timeline.pNext = (void *)info.pNext;
            info.pNext = &timeline;
        }
        /* an instance older than vulkan 1.2 has their commands by the extension's names alone. */
        if (timeline.timelineSemaphore && timeline_extension) {
            bool has = false;
            for (uint32_t i = 0; i < n; i++)
                has |= !strcmp(names[i], VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
            if (!has)
                names[n++] = VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME;
        }
        info.enabledExtensionCount = n;
        info.ppEnabledExtensionNames = names;
        VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR *guest_unified = nullptr;
        for (VkBaseOutStructure *s = (VkBaseOutStructure *)info.pNext; s; s = s->pNext)
            if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFIED_IMAGE_LAYOUTS_FEATURES_KHR) {
                guest_unified = (VkPhysicalDeviceUnifiedImageLayoutsFeaturesKHR *)s;
                break;
            }
        if (video) {
            vp9_features.pNext = &maintenance_features;
            VkPhysicalDeviceFeatures2 supported = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &vp9_features};
            c->fn.vkGetPhysicalDeviceFeatures2(physical, &supported);
            bool video_unified =
                unified && unified_features.unifiedImageLayouts && unified_features.unifiedImageLayoutsVideo;
            bool keep_unified_ext =
                video_unified ||
                (guest_unified && guest_unified->unifiedImageLayouts && unified_features.unifiedImageLayouts);
            independent = independent && maintenance_features.videoMaintenance1;
            for (uint32_t i = 0; i < n; i++)
                if ((!keep_unified_ext && !strcmp(names[i], VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME)) ||
                    (!independent && !strcmp(names[i], VK_KHR_VIDEO_MAINTENANCE_1_EXTENSION_NAME)))
                    names[i--] = names[--n];
            /* retains only features supported by the GPU without chaining a duplicate pNext entry. */
            if (guest_unified) {
                guest_unified->unifiedImageLayouts =
                    (guest_unified->unifiedImageLayouts || video_unified) && unified_features.unifiedImageLayouts
                        ? VK_TRUE
                        : VK_FALSE;
                guest_unified->unifiedImageLayoutsVideo = video_unified ? VK_TRUE : VK_FALSE;
                maintenance_features.pNext = (void *)info.pNext;
            } else {
                unified_features.pNext = (void *)info.pNext;
                maintenance_features.pNext = video_unified ? (void *)&unified_features : (void *)info.pNext;
            }
            vp9_features.pNext = independent ? (void *)&maintenance_features : maintenance_features.pNext;
            info.pNext = has_vp9 ? (void *)&vp9_features : vp9_features.pNext;
            info.enabledExtensionCount = n;
            unified = video_unified;
        } else if (guest_unified) {
            unified_features.pNext = nullptr;
            VkPhysicalDeviceFeatures2 supported = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &unified_features};
            c->fn.vkGetPhysicalDeviceFeatures2(physical, &supported);
            if (!unified_features.unifiedImageLayouts)
                guest_unified->unifiedImageLayouts = VK_FALSE;
            if (!unified_features.unifiedImageLayoutsVideo)
                guest_unified->unifiedImageLayoutsVideo = VK_FALSE;
        }
        result = c->fn.vkCreateDevice(physical, &info, nullptr, &c->device);
        if (result == VK_SUCCESS) {
            c->physical_device = physical;
            PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)c->gipa(c->instance, "vkGetDeviceProcAddr");
            mvk_load_dispatch(&c->fn, c->gipa, c->instance, gdpa, c->device);
            c->timelines = timeline.timelineSemaphore && c->fn.vkWaitSemaphores && c->fn.vkSignalSemaphore &&
                           c->fn.vkGetSemaphoreCounterValue;
            mvk_budget_hook(c);
            c->dmabuf_aperture = (importable_types(c, physical) & MVK_IMPORT_DMABUF_APERTURE) != 0;
            c->get_memory_fd = (PFN_vkGetMemoryFdKHR)gdpa(c->device, "vkGetMemoryFdKHR");
            if (c->dmabuf_aperture && !c->get_memory_fd)
                c->dmabuf_aperture = false;
            VkExternalMemoryHandleTypeFlags buf_handle_types =
                c->dmabuf_aperture ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT
                                   : VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
            if ((c->dmabuf_aperture || c->host_import) && c->fn.vkCreateBuffer &&
                import_device_add(c->device, c->fn.vkCreateBuffer, buf_handle_types))
                c->fn.vkCreateBuffer = create_importable_buffer;
            mvk_share_device_created(c);
            if (video)
                mvk_video_device_created(c, gdpa, unified, independent, video_codecs);
            bind(c, id, (uint64_t)(uintptr_t)c->device);
            VkPhysicalDeviceExternalMemoryHostPropertiesEXT host = {
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
            VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &host};
            c->fn.vkGetPhysicalDeviceProperties2(physical, &props);
            c->import_alignment = host.minImportedHostPointerAlignment ? host.minImportedHostPointerAlignment : 4096;
            for (uint32_t i = 0; i < queues; i++) {
                uint32_t family = mvk_get_u32(d), index = mvk_get_u32(d);
                uint64_t qid = mvk_get_u64(d);
                VkQueue q = VK_NULL_HANDLE;
                c->fn.vkGetDeviceQueue(c->device, family, index, &q);
                bind(c, qid, (uint64_t)(uintptr_t)q);
                if (q && c->queue_count < sizeof(c->queues) / sizeof(c->queues[0])) {
                    MvkQueueEntry *qe = &c->queues[c->queue_count++];
                    qe->queue = q;
                    qe->family = family;
                    qe->presented = false;
                }
            }
        }
    }
    return result;
}

/* ------------------------------------------------------------------ the spare device. */

/*
 * device creation costs a browser GPU process 78 ms with one queue. save requests on disk and pre-create
 * devices for the last two requests when the driver loads, using their shared instances. reuse requires
 * identical extensions, features and queues. replenish a spare after use and destroy unused spares at
 * shutdown.
 */
#define LEARNED_MAX 4
#define LEARNED_NAME "vulkan-device-requests"
#define LEARNED_HEADER "mime vulkan device requests 1"
#define UUID_TEXT (2 * VK_UUID_SIZE * 2 + 1)
#define REFILL_DELAY_NS 1500000000ull
#define SPARE_IDLE_NS 600000000000ull /* release idle spares after this interval so they do not keep the GPU awake. */
#define FILL_ARENA (1u << 20)

typedef struct Learned {
    char uuids[UUID_TEXT];
    Request instance, device;
} Learned;

static Learned g_learned[LEARNED_MAX]; /* the most recent first. */
static unsigned g_learned_count;
static bool g_learned_dirty;
static pthread_mutex_t g_learned_lock = PTHREAD_MUTEX_INITIALIZER;

static void learned_path(char *out, size_t size)
{
    const MimePaths *paths = mime_daemon_paths();
    snprintf(out, size, "%s/%s", paths ? paths->cache : "", LEARNED_NAME);
}

static bool hex_get(const char *text, Request *r)
{
    size_t digits = strlen(text);
    if (!digits || digits % 2)
        return false;
    r->bytes = malloc(digits / 2);
    if (!r->bytes)
        return false;
    for (size_t i = 0; i < digits / 2; i++) {
        unsigned byte;
        if (sscanf(text + i * 2, "%2x", &byte) != 1) {
            request_free(r);
            return false;
        }
        r->bytes[i] = (uint8_t)byte;
    }
    r->size = digits / 2;
    return true;
}

/* ignore malformed lines and files with a different format. */
static void learned_load(void)
{
    char path[MIME_PATH_MAX];
    learned_path(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char *line = nullptr;
    size_t capacity = 0;
    bool valid = getline(&line, &capacity, f) > 0 && !strncmp(line, LEARNED_HEADER, strlen(LEARNED_HEADER));
    pthread_mutex_lock(&g_learned_lock);
    while (valid && g_learned_count < LEARNED_MAX && getline(&line, &capacity, f) > 0) {
        char *save = nullptr;
        char *uuids = strtok_r(line, " \n", &save), *instance = strtok_r(nullptr, " \n", &save),
             *device = strtok_r(nullptr, " \n", &save);
        Learned l = {};
        if (!uuids || !instance || !device || strlen(uuids) >= sizeof(l.uuids))
            continue;
        strcpy(l.uuids, uuids);
        if (!hex_get(instance, &l.instance))
            continue;
        if (!hex_get(device, &l.device)) {
            request_free(&l.instance);
            continue;
        }
        g_learned[g_learned_count++] = l;
    }
    pthread_mutex_unlock(&g_learned_lock);
    free(line);
    fclose(f);
}

static void hex_put(FILE *f, const Request *r)
{
    for (size_t i = 0; i < r->size; i++)
        fprintf(f, "%02x", r->bytes[i]);
}

/* write a replacement file and rename it atomically to preserve complete data on interruption. */
static void learned_save(void)
{
    pthread_mutex_lock(&g_learned_lock);
    if (g_learned_dirty) {
        g_learned_dirty = false;
        char path[MIME_PATH_MAX], aside[MIME_PATH_MAX + 8];
        learned_path(path, sizeof(path));
        snprintf(aside, sizeof(aside), "%s.new", path);
        FILE *f = fopen(aside, "w");
        if (f) {
            fprintf(f, "%s\n", LEARNED_HEADER);
            for (unsigned i = 0; i < g_learned_count; i++) {
                fprintf(f, "%s ", g_learned[i].uuids);
                hex_put(f, &g_learned[i].instance);
                fputc(' ', f);
                hex_put(f, &g_learned[i].device);
                fputc('\n', f);
            }
            if (fclose(f) == 0)
                rename(aside, path);
            else
                unlink(aside);
        }
    }
    pthread_mutex_unlock(&g_learned_lock);
}

/* moves the latest successful device request to the front. */
static void learned_note(const char *uuids, const Request *instance, const Request *device)
{
    pthread_mutex_lock(&g_learned_lock);
    unsigned at = 0;
    bool found = false;
    for (unsigned i = 0; i < g_learned_count && !found; i++) {
        found = !strcmp(g_learned[i].uuids, uuids) && request_same(&g_learned[i].instance, instance) &&
                request_same(&g_learned[i].device, device);
        at = i;
    }
    if (found && at == 0) {
        pthread_mutex_unlock(&g_learned_lock);
        return;
    }
    Learned l = {};
    if (found) {
        l = g_learned[at];
    } else {
        snprintf(l.uuids, sizeof(l.uuids), "%s", uuids);
        if (!request_copy(&l.instance, instance) || !request_copy(&l.device, device)) {
            request_free(&l.instance);
            request_free(&l.device);
            pthread_mutex_unlock(&g_learned_lock);
            return;
        }
        if (g_learned_count == LEARNED_MAX) {
            request_free(&g_learned[LEARNED_MAX - 1].instance);
            request_free(&g_learned[LEARNED_MAX - 1].device);
            at = LEARNED_MAX - 1;
        } else {
            at = g_learned_count++;
        }
    }
    memmove(&g_learned[1], &g_learned[0], at * sizeof(g_learned[0]));
    g_learned[0] = l;
    g_learned_dirty = true;
    pthread_mutex_unlock(&g_learned_lock);
}

static void shell_destroy(MvkConnection *s)
{
    s->fn.vkDeviceWaitIdle(s->device);
    mvk_video_close(s);
    mime_gpu_teardown_enter();
    mvk_budget_forget(s->device);
    import_device_forget(s->device);
    s->fn.vkDestroyDevice(s->device, nullptr);
    mime_gpu_teardown_leave();
    pthread_rwlock_destroy(&s->reverse_lock);
    free(s);
}

static void spare_destroy(HostInstance *hi)
{
    MvkConnection *doomed[SPARES_MAX];
    pthread_mutex_lock(&g_instance_lock);
    for (unsigned i = 0; i < SPARES_MAX; i++) {
        doomed[i] = hi->spares[i].shell;
        hi->spares[i].shell = nullptr;
        request_free(&hi->spares[i].key);
    }
    pthread_mutex_unlock(&g_instance_lock);
    for (unsigned i = 0; i < SPARES_MAX; i++)
        if (doomed[i])
            shell_destroy(doomed[i]);
}

/* shared instances live until shutdown; tracks the device currently being prepared. */
static HostInstance *g_pool[SPARES_MAX];
static bool g_building;
static const Request *g_building_key;
static pthread_cond_t g_spare_made = PTHREAD_COND_INITIALIZER;

static void pool_release(void)
{
    HostInstance *held[SPARES_MAX];
    pthread_mutex_lock(&g_instance_lock);
    for (unsigned i = 0; i < SPARES_MAX; i++) {
        held[i] = g_pool[i];
        g_pool[i] = nullptr;
    }
    pthread_mutex_unlock(&g_instance_lock);
    for (unsigned i = 0; i < SPARES_MAX; i++)
        if (held[i])
            instance_release(held[i]);
}

/* finds a spare matching the request and instance, with the lock held. */
static Spare *spare_find(HostInstance *hi, const Request *key)
{
    for (unsigned i = 0; i < SPARES_MAX; i++)
        if (hi->spares[i].shell && request_same(&hi->spares[i].key, key))
            return &hi->spares[i];
    return nullptr;
}

/* takes a matching spare, waiting if its creation is in progress. */
static MvkConnection *spare_take(HostInstance *hi, const Request *key, VkPhysicalDevice physical, uint32_t queues)
{
    struct timespec limit;
    clock_gettime(CLOCK_REALTIME, &limit);
    limit.tv_nsec += 400000000;
    if (limit.tv_nsec >= 1000000000) {
        limit.tv_sec++;
        limit.tv_nsec -= 1000000000;
    }
    pthread_mutex_lock(&g_instance_lock);
    while (g_building && request_same(g_building_key, key) &&
           pthread_cond_timedwait(&g_spare_made, &g_instance_lock, &limit) == 0)
        ;
    MvkConnection *s = nullptr;
    Spare *spare = spare_find(hi, key);
    if (spare && spare->shell->physical_device == physical && spare->shell->queue_count == queues) {
        s = spare->shell;
        spare->shell = nullptr;
        request_free(&spare->key);
    }
    pthread_mutex_unlock(&g_instance_lock);
    return s;
}

/* binds a spare device and the queue ids from the request. */
static void device_adopt(MvkConnection *c, MvkDecoder *d, uint64_t id, MvkConnection *s, uint32_t queues)
{
    c->device = s->device;
    c->physical_device = s->physical_device;
    c->timelines = s->timelines;
    c->host_import = s->host_import;
    c->dmabuf_aperture = s->dmabuf_aperture;
    c->get_memory_fd = s->get_memory_fd;
    c->pageable = s->pageable;
    c->hdr_metadata = s->hdr_metadata;
    c->import_alignment = s->import_alignment;
    c->video = s->video;
    c->fn = s->fn;
    bind(c, id, (uint64_t)(uintptr_t)c->device);
    for (uint32_t i = 0; i < queues; i++) {
        mvk_get_u32(d);
        mvk_get_u32(d);
        bind(c, mvk_get_u64(d), (uint64_t)(uintptr_t)s->queues[i].queue);
        MvkQueueEntry *qe = &c->queues[c->queue_count++];
        qe->queue = s->queues[i].queue;
        qe->family = s->queues[i].family;
        qe->presented = false;
    }
    pthread_rwlock_destroy(&s->reverse_lock);
    free(s);
}

/* normalizes a device request by clearing physical device, device and queue ids. */
static bool device_request(Request *key, const MvkDecoder *d, uint32_t queues)
{
    size_t ids[2 + sizeof(((MvkConnection *)0)->queues) / sizeof(((MvkConnection *)0)->queues[0])];
    size_t n = 0;
    ids[n++] = 0;
    ids[n++] = 8;
    if (queues > sizeof(ids) / sizeof(ids[0]) - 2)
        return false;
    MvkDecoder scan = *d;
    scan.overflow = nullptr;
    for (uint32_t i = 0; i < queues; i++) {
        mvk_get_u32(&scan);
        mvk_get_u32(&scan);
        mvk_get_u64(&scan);
        ids[n++] = (size_t)(scan.p - 8 - scan.start);
    }
    return !scan.error && request_make(key, d, ids, n);
}

static uint64_t realtime_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
}

static pthread_mutex_t g_maker_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_maker_wake = PTHREAD_COND_INITIALIZER;
static uint64_t g_maker_at; /* when the next device is due, in realtime nanoseconds, 0 for none. */
static bool g_maker_stop;
static bool g_maker_quiet; /* defer spare creation until connections are quiet. */
static uint64_t g_vk_busy; /* when a connection last ran a call of the guest, in the host's nanoseconds. */

/*
 * creating a spare can serialize driver work with active devices. a WebGPU page opened one second after the
 * browser waited 70 ms instead of 6 for its device.
 */
#define QUIET_NS 10000000000ull

static void maker_request(uint64_t delay, bool quiet)
{
    pthread_mutex_lock(&g_maker_lock);
    uint64_t at = realtime_ns() + delay;
    g_maker_quiet |= quiet;
    if (!g_maker_stop && (!g_maker_at || at < g_maker_at)) {
        g_maker_at = at;
        pthread_cond_signal(&g_maker_wake);
    }
    pthread_mutex_unlock(&g_maker_lock);
}

/* creates a spare for this request and instance unless one already exists. */
static void spare_make_on(const Learned *want, uint8_t *arena)
{
    MvkConnection owner = {};
    MvkDecoder d = {want->instance.bytes, want->instance.bytes, want->instance.bytes + want->instance.size, 0, &owner,
                    arena, 0, FILL_ARENA, nullptr};
    mvk_get_u64(&d);
    VkInstanceCreateInfo iinfo;
    mvk_get_VkInstanceCreateInfo(&d, &iinfo);
    Request key = {};
    VkResult r = VK_ERROR_INITIALIZATION_FAILED;
    HostInstance *hi = nullptr;
    if (!d.error && request_copy(&key, &want->instance))
        hi = instance_hold(&key, iinfo, &d, &r);
    mvk_decoder_destroy(&d);
    request_free(&key);
    if (!hi)
        return;
    /* the machine retains this instance reference for later connections and their spare devices. */
    bool pooled = false, placed = false;
    pthread_mutex_lock(&g_instance_lock);
    for (unsigned i = 0; i < SPARES_MAX; i++)
        pooled |= g_pool[i] == hi;
    for (unsigned i = 0; i < SPARES_MAX && !pooled && !placed; i++) {
        if (!g_pool[i]) {
            g_pool[i] = hi;
            placed = true;
        }
    }
    pthread_mutex_unlock(&g_instance_lock);
    if (!placed)
        instance_release(hi);
    if (!placed && !pooled)
        return;

    VkPhysicalDevice devices[MAX_PHYSICAL_DEVICES], physical = VK_NULL_HANDLE;
    uint32_t count = MAX_PHYSICAL_DEVICES;
    if (hi->base.fn.vkEnumeratePhysicalDevices(hi->base.instance, &count, devices) >= 0) {
        for (uint32_t i = 0; i < count && !physical; i++) {
            char uuids[UUID_TEXT];
            import_uuids(&hi->base, devices[i], uuids);
            if (!strcmp(uuids[0] ? uuids : "-", want->uuids))
                physical = devices[i];
        }
    }
    pthread_mutex_lock(&g_instance_lock);
    bool have = spare_find(hi, &want->device) != nullptr;
    bool room = false;
    for (unsigned i = 0; i < SPARES_MAX; i++)
        room |= !hi->spares[i].shell;
    pthread_mutex_unlock(&g_instance_lock);
    if (have || !room || !physical)
        return;

    MvkConnection *s = calloc(1, sizeof(*s));
    if (!s)
        return;
    pthread_rwlock_init(&s->reverse_lock, nullptr);
    s->library = hi->base.library;
    s->gipa = hi->base.gipa;
    s->instance = hi->base.instance;
    s->fn = hi->base.fn;
    d = (MvkDecoder){want->device.bytes, want->device.bytes, want->device.bytes + want->device.size, 0, s, arena, 0,
                     FILL_ARENA, nullptr};
    mvk_get_u64(&d);
    mvk_get_u64(&d);
    VkDeviceCreateInfo dinfo;
    mvk_get_VkDeviceCreateInfo(&d, &dinfo);
    uint32_t queues = mvk_get_u32(&d);
    r = d.error ? VK_ERROR_INITIALIZATION_FAILED : device_create(s, &d, physical, 0, dinfo, queues);
    mvk_decoder_destroy(&d);
    if (r == VK_SUCCESS && s->queue_count == queues) {
        pthread_mutex_lock(&g_instance_lock);
        for (unsigned i = 0; i < SPARES_MAX && s; i++) {
            if (!hi->spares[i].shell && request_copy(&hi->spares[i].key, &want->device)) {
                hi->spares[i].shell = s;
                hi->spares[i].made = mime_now_ns();
                s = nullptr;
            }
        }
        pthread_mutex_unlock(&g_instance_lock);
    }
    if (s) {
        if (s->device) {
            shell_destroy(s);
        } else {
            pthread_rwlock_destroy(&s->reverse_lock);
            free(s);
        }
    }
}

/* a process that asks for the same device while it is being made waits for it. */
static void spare_make(const Learned *want, uint8_t *arena)
{
    pthread_mutex_lock(&g_instance_lock);
    g_building = true;
    g_building_key = &want->device;
    pthread_mutex_unlock(&g_instance_lock);
    spare_make_on(want, arena);
    pthread_mutex_lock(&g_instance_lock);
    g_building = false;
    pthread_cond_broadcast(&g_spare_made);
    pthread_mutex_unlock(&g_instance_lock);
}

/* discard spares outside the recent request list. */
static void spare_prune(const Learned *want, unsigned n)
{
    MvkConnection *doomed[SPARES_MAX * SPARES_MAX];
    unsigned count = 0;
    pthread_mutex_lock(&g_instance_lock);
    for (unsigned h = 0; h < SPARES_MAX; h++) {
        for (unsigned i = 0; g_pool[h] && i < SPARES_MAX; i++) {
            Spare *spare = &g_pool[h]->spares[i];
            bool keep = false;
            for (unsigned j = 0; j < n && spare->shell; j++)
                keep |= request_same(&spare->key, &want[j].device);
            if (spare->shell && !keep) {
                doomed[count++] = spare->shell;
                spare->shell = nullptr;
                request_free(&spare->key);
            }
        }
    }
    pthread_mutex_unlock(&g_instance_lock);
    for (unsigned i = 0; i < count; i++)
        shell_destroy(doomed[i]);
}

/* release idle spares; recreate them when a process makes a matching device. */
static void spare_expire(void)
{
    MvkConnection *doomed[SPARES_MAX * SPARES_MAX];
    unsigned count = 0;
    uint64_t now = mime_now_ns();
    pthread_mutex_lock(&g_instance_lock);
    for (unsigned h = 0; h < SPARES_MAX; h++) {
        for (unsigned i = 0; g_pool[h] && i < SPARES_MAX; i++) {
            Spare *spare = &g_pool[h]->spares[i];
            if (spare->shell && now - spare->made > SPARE_IDLE_NS) {
                doomed[count++] = spare->shell;
                spare->shell = nullptr;
                request_free(&spare->key);
            }
        }
    }
    pthread_mutex_unlock(&g_instance_lock);
    for (unsigned i = 0; i < count; i++)
        shell_destroy(doomed[i]);
}

/* prepare the first request immediately; wait for quiet guest connections before the others. */
static void spare_fill(bool quiet)
{
    Learned want[SPARES_MAX] = {};
    unsigned n = 0;
    pthread_mutex_lock(&g_learned_lock);
    for (; n < g_learned_count && n < SPARES_MAX; n++) {
        if (!request_copy(&want[n].instance, &g_learned[n].instance) ||
            !request_copy(&want[n].device, &g_learned[n].device))
            break;
        memcpy(want[n].uuids, g_learned[n].uuids, sizeof(want[n].uuids));
    }
    pthread_mutex_unlock(&g_learned_lock);
    uint8_t *arena = malloc(FILL_ARENA);
    if (arena) {
        spare_prune(want, n);
        for (unsigned i = 0; i < n && (quiet || !i); i++)
            spare_make(&want[i], arena);
    }
    free(arena);
    for (unsigned i = 0; i < SPARES_MAX; i++) {
        request_free(&want[i].instance);
        request_free(&want[i].device);
    }
}

/* remember the successful request and schedule a replacement spare if none remains. */
static void device_learn(MvkConnection *c, VkPhysicalDevice physical, const Request *key)
{
    HostInstance *hi = c->host_instance;
    if (!hi || !hi->key.size || !key->size)
        return;
    char uuids[UUID_TEXT];
    import_uuids(c, physical, uuids);
    learned_note(uuids[0] ? uuids : "-", &hi->key, key);
    pthread_mutex_lock(&g_instance_lock);
    bool missing = !spare_find(hi, key);
    pthread_mutex_unlock(&g_instance_lock);
    if (missing)
        maker_request(REFILL_DELAY_NS, true);
}

static void create_device(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkPhysicalDevice physical = (VkPhysicalDevice)mvk_get_handle(d, 1);
    uint64_t id = mvk_get_u64(d);
    VkDeviceCreateInfo info;
    mvk_get_VkDeviceCreateInfo(d, &info);
    uint32_t queues = mvk_get_u32(d);
    MvkEncoder *e = mvk_reply_begin(call);
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    if (!d->error && physical && !c->device) {
        Request key = {};
        HostInstance *hi = c->host_instance;
        bool known = device_request(&key, d, queues);
        MvkConnection *spare = known && hi ? spare_take(hi, &key, physical, queues) : nullptr;
        if (spare) {
            device_adopt(c, d, id, spare, queues);
            result = VK_SUCCESS;
        } else {
            result = device_create(c, d, physical, id, info, queues);
        }
        if (result == VK_SUCCESS && known)
            device_learn(c, physical, &key);
        request_free(&key);
    }
    mvk_put_u32(e, (uint32_t)result);
    mvk_reply_end(call);
}

/* destroy presenter swapchains before their device and its function pointers become invalid. */
static void destroy_device(MvkCall *call)
{
    MvkConnection *c = call->conn;
    uint64_t id = mvk_get_u64(&call->in);
    if (call->in.error || !c->device || lookup(c, id) != (uint64_t)(uintptr_t)c->device)
        return;
    mvk_wsi_close(c);
    stop_watcher(c);
    c->fn.vkDeviceWaitIdle(c->device);
    mvk_video_close(c);
    destroy_leftovers(c);
    free(c->aperture_maps);
    c->aperture_maps = nullptr;
    c->aperture_count = c->aperture_cap = 0;
    mvk_budget_forget(c->device);
    import_device_forget(c->device);
    c->fn.vkDestroyDevice(c->device, nullptr);
    bind(c, id, 0);
    c->device = VK_NULL_HANDLE;
    c->physical_device = VK_NULL_HANDLE;
    for (uint32_t i = 0; i < c->queue_count; i++) {
        c->queues[i].queue = VK_NULL_HANDLE;
        c->queues[i].family = 0;
        c->queues[i].presented = false;
    }
    c->queue_count = 0;
    memset(c->mirrors, 0, sizeof(c->mirrors));
    c->mirror_count = 0;
    c->mirror_hi = 0;
    c->mirrors_pending = false;
}

/* ------------------------------------------------------------------ memory. */

#ifndef MADV_POPULATE_WRITE
#define MADV_POPULATE_WRITE 23
#endif
#define PREFAULT_MIN (8ull << 20)
#define PREFAULT_THREADS 4
#define PREFAULT_STEP (4ull << 20)

typedef struct Prefault {
    uint8_t *start;
    size_t length;
} Prefault;

/* populate a few MiB per call to avoid blocking guest page faults on the memory map lock. */
static void *prefault_main(void *arg)
{
    const Prefault *p = arg;
    for (size_t at = 0; at < p->length; at += PREFAULT_STEP)
        if (madvise(p->start + at, MIME_MIN((size_t)PREFAULT_STEP, p->length - at), MADV_POPULATE_WRITE) != 0)
            break;
    return nullptr;
}

/*
 * the driver pins imported pages, faulting untouched ones serially: 25 ms for 64 MiB, up to 100 ms in the
 * machine while other guest faults wait. parallel prefaulting takes 5 ms. these pages would be pinned anyway,
 * so it uses no extra memory.
 */
static void prefault(void *host, uint64_t span)
{
    if (span < PREFAULT_MIN)
        return;
    uint64_t share = MIME_ALIGN_UP(span / PREFAULT_THREADS, 2ull << 20);
    Prefault parts[PREFAULT_THREADS];
    pthread_t threads[PREFAULT_THREADS];
    bool started[PREFAULT_THREADS] = {};
    uint32_t count = 0;
    for (uint64_t at = 0; at < span; at += share)
        parts[count++] = (Prefault){(uint8_t *)host + at, (size_t)MIME_MIN(share, span - at)};
    for (uint32_t i = 1; i < count; i++)
        started[i] = pthread_create(&threads[i], nullptr, prefault_main, &parts[i]) == 0;
    prefault_main(&parts[0]);
    for (uint32_t i = 1; i < count; i++) {
        if (started[i])
            pthread_join(threads[i], nullptr);
        else
            prefault_main(&parts[i]);
    }
}

/* mapped guest memory is either a DMA-BUF GEM BO mapped into SLOT_VK or guest RAM imported by host pointer. */
static void allocate_memory(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    uint64_t id = mvk_get_u64(d);
    VkMemoryAllocateInfo info;
    mvk_get_VkMemoryAllocateInfo(d, &info);
    uint64_t pa = mvk_get_u64(d);
    uint64_t span = mvk_get_u64(d);
    MvkEncoder *e = mvk_reply_begin(call);
    VkResult result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint64_t vk_ipa = 0;
    VkImportMemoryHostPointerInfoEXT import = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
    VkExportMemoryAllocateInfo export_info = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
    if (!d->error && c->device) {
        if (pa == MVK_ALLOC_HOST_APERTURE) {
#if defined(__linux__) && defined(__x86_64__)
            uint64_t aligned = MIME_ALIGN_UP(span ? span : info.allocationSize, 0x10000ull);
            if (c->dmabuf_aperture && c->get_memory_fd && c->vm && c->vm->vk_host && aligned &&
                aligned <= c->vm->vk_size) {
                bool has_export = false;
                for (VkBaseOutStructure *s = (VkBaseOutStructure *)info.pNext; s; s = s->pNext)
                    if (s->sType == VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO) {
                        ((VkExportMemoryAllocateInfo *)s)->handleTypes |=
                            VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
                        has_export = true;
                    }
                if (!has_export) {
                    export_info.pNext = info.pNext;
                    export_info.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
                    info.pNext = &export_info;
                }
                info.allocationSize = aligned;
                result = c->fn.vkAllocateMemory(c->device, &info, nullptr, &memory);
                if (result == VK_SUCCESS) {
                    VkMemoryGetFdInfoKHR get_fd = {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, nullptr, memory,
                                                   VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
                    int fd = -1;
                    result = c->get_memory_fd(c->device, &get_fd, &fd);
                    if (result == VK_SUCCESS && fd >= 0) {
                        vk_ipa = vk_aperture_alloc(aligned);
                        void *mapped = MAP_FAILED;
                        if (vk_ipa) {
                            void *dst = c->vm->vk_host + (vk_ipa - MIME_VK_BASE);
                            mapped = mmap(dst, (size_t)aligned, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
                        }
                        close(fd);
                        if (mapped == MAP_FAILED || !aperture_track(c, memory, vk_ipa, aligned)) {
                            if (vk_ipa)
                                vk_aperture_free(c->vm, vk_ipa, aligned);
                            vk_ipa = 0;
                            c->fn.vkFreeMemory(c->device, memory, nullptr);
                            memory = VK_NULL_HANDLE;
                            result = VK_ERROR_MEMORY_MAP_FAILED;
                        }
                    } else {
                        if (fd >= 0)
                            close(fd);
                        c->fn.vkFreeMemory(c->device, memory, nullptr);
                        memory = VK_NULL_HANDLE;
                        if (result == VK_SUCCESS)
                            result = VK_ERROR_MEMORY_MAP_FAILED;
                    }
                }
                if (result != VK_SUCCESS)
                    mime_warn("vulkan: SLOT_VK DMA-BUF alloc failed for %llu bytes (type %u): %d",
                              (unsigned long long)aligned, info.memoryTypeIndex, (int)result);
            }
#endif
        } else if (pa) {
            void *host = span ? mime_vm_phys_rw(c->vm, pa, (size_t)span) : nullptr;
            if (host && c->host_import && span % c->import_alignment == 0 && span >= info.allocationSize) {
                prefault(host, span);
                import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
                import.pHostPointer = host;
                import.pNext = info.pNext;
                info.pNext = &import;
                info.allocationSize = span;
                result = c->fn.vkAllocateMemory(c->device, &info, nullptr, &memory);
                if (result != VK_SUCCESS)
                    mime_warn("vulkan: host pointer import failed for %llu bytes (type %u): %d",
                              (unsigned long long)span, info.memoryTypeIndex, (int)result);
            }
        } else {
            result = c->fn.vkAllocateMemory(c->device, &info, nullptr, &memory);
        }
        if (result == VK_SUCCESS) {
            bind(c, id, (uint64_t)memory);
            mvk_track(c, (uint64_t)memory, MVK_KIND_VkDeviceMemory);
        }
    }
    mvk_put_u32(e, (uint32_t)result);
    mvk_put_u64(e, vk_ipa);
    mvk_reply_end(call);
}

static void free_memory(MvkCall *call)
{
    MvkConnection *c = call->conn;
    uint64_t id = mvk_get_u64(&call->in);
    VkDeviceMemory memory = (VkDeviceMemory)lookup(c, id);
    if (memory && c->device) {
        aperture_unmap_memory(c, memory);
        c->fn.vkFreeMemory(c->device, memory, nullptr);
        mvk_forget(c, (uint64_t)memory);
    }
    bind(c, id, 0);
}

/* ------------------------------------------------------------------ command buffers. */

static void drain_buffer(MvkConnection *c, VkCommandBuffer buffer);
static void drain_pool(MvkConnection *c, VkCommandPool pool);

static void allocate_command_buffers(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkCommandBufferAllocateInfo info;
    mvk_get_VkCommandBufferAllocateInfo(d, &info);
    uint32_t n = info.commandBufferCount;
    uint64_t *ids = mvk_alloc(d, sizeof(uint64_t) * (n ? n : 1));
    for (uint32_t i = 0; ids && i < n; i++)
        ids[i] = mvk_get_u64(d);
    if (!d->error && info.commandPool)
        drain_pool(c, info.commandPool);
    MvkEncoder *e = mvk_reply_begin(call);
    VkCommandBuffer *buffers = mvk_alloc(d, sizeof(VkCommandBuffer) * (n ? n : 1));
    VkResult result = d->error || !ids || !buffers || !c->device
                          ? VK_ERROR_INITIALIZATION_FAILED
                          : c->fn.vkAllocateCommandBuffers(c->device, &info, buffers);
    if (result == VK_SUCCESS)
        for (uint32_t i = 0; i < n; i++) {
            bind(c, ids[i], (uint64_t)(uintptr_t)buffers[i]);
            pool_of_put(c, buffers[i], info.commandPool);
        }
    mvk_put_u32(e, (uint32_t)result);
    mvk_reply_end(call);
}

static void free_command_buffers(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkCommandPool pool = (VkCommandPool)mvk_get_handle(d, 0);
    if (pool)
        drain_pool(c, pool);
    uint32_t n = mvk_get_u32(d);
    VkCommandBuffer *buffers = mvk_alloc(d, sizeof(VkCommandBuffer) * (n ? n : 1));
    for (uint32_t i = 0; buffers && i < n; i++) {
        uint64_t id = mvk_get_u64(d);
        buffers[i] = (VkCommandBuffer)(uintptr_t)lookup(c, id);
        if (buffers[i])
            drain_buffer(c, buffers[i]);
        pool_of_del(c, buffers[i]);
        bind(c, id, 0);
    }
    if (!d->error && buffers && c->device)
        c->fn.vkFreeCommandBuffers(c->device, pool, n, buffers);
}

/*
 * walk guest MvkStreamChunk chains in-place directly from guest RAM with zero full-stream copy. only a single
 * giant command (> 64 KiB) that straddles chunk boundaries is assembled into a temporary buffer.
 * recordings from the same command pool stay serial as Vulkan requires; submissions wait only for the submitted
 * command buffers, and pool/buffer resets or frees wait only for their own pool/buffer.
 */
typedef struct MvkRecord {
    struct MvkRecord *queued;    /* worker pool list. */
    struct MvkRecord *next;      /* connection list, newest first. */
    struct MvkRecord *after;     /* wait for the previous recording from this command pool. */
    struct MvkRecord *dependent; /* newer recording whose after == this; keeps this alive until done. */
    MvkConnection *conn;
    VkCommandBuffer buffer;
    VkCommandPool pool;
    VkCommandBufferBeginInfo info;
    uint64_t first_pa;
    uint64_t total;
    volatile int done;
} MvkRecord;

#define RECORD_ASIDE_MIN 16384u

static pthread_mutex_t g_record_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_record_work = PTHREAD_COND_INITIALIZER;
static MvkRecord *g_record_first, *g_record_last;
static uint32_t g_recorders;

#define ARENA_KEEP_BYTES (16u << 20)

static void trim_arena_tail(uint8_t *arena, size_t used)
{
    if (!arena || used <= ARENA_KEEP_BYTES)
        return;
    uintptr_t start = MIME_ALIGN_UP((uintptr_t)(arena + ARENA_KEEP_BYTES), (uintptr_t)MIME_PAGE_SIZE);
    uintptr_t end = MIME_ALIGN_UP((uintptr_t)(arena + used), (uintptr_t)MIME_PAGE_SIZE);
    if (end > start)
        madvise((void *)start, end - start, MADV_DONTNEED);
}

typedef struct MvkStreamCursor {
    MimeVm *vm;
    uint64_t next_pa;
    uint64_t remaining;
    const uint8_t *data;
    size_t used;
    size_t off;
    int chunks;
} MvkStreamCursor;

static bool cursor_fill(MvkStreamCursor *cur)
{
    while (cur->off >= cur->used) {
        if (!cur->next_pa || !cur->remaining || cur->chunks >= (1 << 20))
            return false;
        const MvkStreamChunk *chunk = mime_vm_phys_ro(cur->vm, cur->next_pa, MVK_STREAM_CHUNK);
        if (!chunk)
            return false;
        MvkStreamChunk head;
        memcpy(&head, chunk, sizeof(head));
        cur->chunks++;
        cur->next_pa = head.next_pa;
        size_t n = MIME_MIN((size_t)head.used, (size_t)MVK_STREAM_CHUNK - sizeof(head));
        if ((uint64_t)n > cur->remaining)
            n = (size_t)cur->remaining;
        cur->data = (const uint8_t *)(chunk + 1);
        cur->used = n;
        cur->off = 0;
    }
    return true;
}

static bool cursor_read(MvkStreamCursor *cur, uint8_t *dst, size_t n)
{
    if ((uint64_t)n > cur->remaining)
        return false;
    while (n) {
        if (!cursor_fill(cur))
            return false;
        size_t avail = cur->used - cur->off;
        size_t take = n < avail ? n : avail;
        if (dst) {
            memcpy(dst, cur->data + cur->off, take);
            dst += take;
        }
        cur->off += take;
        cur->remaining -= take;
        n -= take;
    }
    return true;
}

/* detects secondary command buffer execution in-place across chunks without copying command payloads. */
static bool executes_others_chain(MvkConnection *c, uint64_t first_pa, uint64_t total)
{
    MvkStreamCursor cur = {.vm = c->vm, .next_pa = first_pa, .remaining = total};
    while (cur.remaining >= sizeof(MvkStreamCommand)) {
        if (!cursor_fill(&cur))
            return false;
        size_t avail = cur.used - cur.off;
        MvkStreamCommand h;
        if (avail >= sizeof(h)) {
            memcpy(&h, cur.data + cur.off, sizeof(h));
            if (h.size < sizeof(h) || (h.size & 7) || (uint64_t)h.size > cur.remaining)
                return false;
            if (h.op == MVK_OP_vkCmdExecuteCommands)
                return true;
            if (h.size <= avail) {
                cur.off += h.size;
                cur.remaining -= h.size;
            } else if (!cursor_read(&cur, nullptr, h.size)) {
                return false;
            }
        } else {
            if (!cursor_read(&cur, (uint8_t *)&h, sizeof(h)))
                return false;
            if (h.size < sizeof(h) || (h.size & 7) || (uint64_t)(h.size - sizeof(h)) > cur.remaining)
                return false;
            if (h.op == MVK_OP_vkCmdExecuteCommands)
                return true;
            if (!cursor_read(&cur, nullptr, h.size - sizeof(h)))
                return false;
        }
    }
    return false;
}

static void run_stream_chain(MvkCall *outer, VkCommandBuffer buffer, uint64_t first_pa, uint64_t total)
{
    MvkConnection *c = outer->conn;
    MvkStreamCursor cur = {.vm = c->vm, .next_pa = first_pa, .remaining = total};
    uint8_t *tmp = nullptr;
    size_t tmp_cap = 0;
    size_t base_used = outer->in.arena_used, max_used = base_used;
    while (cur.remaining >= sizeof(MvkStreamCommand)) {
        if (!cursor_fill(&cur))
            break;
        size_t avail = cur.used - cur.off;
        MvkStreamCommand h;
        const uint8_t *payload = nullptr;
        if (avail >= sizeof(h)) {
            memcpy(&h, cur.data + cur.off, sizeof(h));
            if (h.size < sizeof(h) || (h.size & 7) || (uint64_t)h.size > cur.remaining)
                break;
            if (h.size <= avail) {
                /* fast zero-copy in-place path: entire command resides contiguously in this chunk. */
                payload = cur.data + cur.off + sizeof(h);
                cur.off += h.size;
                cur.remaining -= h.size;
            } else {
                /* rare giant command (>64 KiB) straddling chunks: assemble only this single command. */
                size_t body = h.size - sizeof(h);
                if (body > tmp_cap) {
                    uint8_t *grown = realloc(tmp, body);
                    if (!grown)
                        break;
                    tmp = grown;
                    tmp_cap = body;
                }
                cur.off += sizeof(h);
                cur.remaining -= sizeof(h);
                if (!cursor_read(&cur, tmp, body))
                    break;
                payload = tmp;
            }
        } else {
            if (!cursor_read(&cur, (uint8_t *)&h, sizeof(h)))
                break;
            if (h.size < sizeof(h) || (h.size & 7) || (uint64_t)(h.size - sizeof(h)) > cur.remaining)
                break;
            size_t body = h.size - sizeof(h);
            if (body > tmp_cap) {
                uint8_t *grown = realloc(tmp, body);
                if (!grown)
                    break;
                tmp = grown;
                tmp_cap = body;
            }
            if (body && !cursor_read(&cur, tmp, body))
                break;
            payload = body ? tmp : (const uint8_t *)&h;
        }
        size_t body = h.size - sizeof(h);
        MvkCall call = {.conn = c, .fn = &c->fn, .command_buffer = buffer};
        call.header.op = h.op;
        call.header.size = h.size;
        call.header.reply = MVK_NO_REPLY;
        call.in = (MvkDecoder){payload, payload, payload + body, 0, c,
                               outer->in.arena + base_used, 0, outer->in.arena_size - base_used, nullptr};
        if (h.op > MVK_OP_NONE && h.op < MVK_OP_GENERATED_COUNT && mvk_generated_commands[h.op])
            mvk_generated_commands[h.op](&call);
        else
            mime_warn("vulkan: unknown recorded command %#x", h.op);
        if (base_used + call.in.arena_used > max_used)
            max_used = base_used + call.in.arena_used;
        /* stop recording after a decode failure: later commands may depend on it and crash the driver. */
        bool failed = call.in.error != 0;
        mvk_decoder_destroy(&call.in);
        if (failed) {
            mime_warn("vulkan: the rest of a command buffer is dropped");
            break;
        }
    }
    outer->in.arena_used = max_used;
    free(tmp);
}

static size_t record_stream(MvkConnection *c, VkCommandBuffer buffer, const VkCommandBufferBeginInfo *info,
                            uint64_t first_pa, uint64_t total, uint8_t *arena, size_t arena_size)
{
    MvkCall outer = {.conn = c, .fn = &c->fn};
    outer.header.reply = MVK_NO_REPLY;
    outer.in = (MvkDecoder){nullptr, nullptr, nullptr, 0, c, arena, 0, arena_size, nullptr};
    c->fn.vkBeginCommandBuffer(buffer, info);
    run_stream_chain(&outer, buffer, first_pa, total);
    VkResult result = c->fn.vkEndCommandBuffer(buffer);
    if (result != VK_SUCCESS)
        mime_warn("vulkan: vkEndCommandBuffer failed: %d", result);
    size_t used = outer.in.arena_used;
    mvk_decoder_destroy(&outer.in);
    return used;
}

static void wait_record(MvkConnection *c, MvkRecord *r)
{
    pthread_mutex_lock(&c->record_lock);
    while (!__atomic_load_n(&r->done, __ATOMIC_ACQUIRE))
        pthread_cond_wait(&c->record_done, &c->record_lock);
    pthread_mutex_unlock(&c->record_lock);
}

static void *recorder_main(void *arg)
{
    (void)arg;
    mime_set_thread_name("mime-vk-record");
#ifdef __linux__
    (void)setpriority(PRIO_PROCESS, 0, -10);
#endif
    t_recorder = true;
    uint8_t *arena = malloc(ARENA_SIZE);
    for (;;) {
        pthread_mutex_lock(&g_record_lock);
        while (!g_record_first)
            pthread_cond_wait(&g_record_work, &g_record_lock);
        MvkRecord *r = g_record_first;
        g_record_first = r->queued;
        if (!g_record_first)
            g_record_last = nullptr;
        pthread_mutex_unlock(&g_record_lock);
        MvkConnection *c = r->conn;
        if (r->after)
            wait_record(c, r->after);
        if (arena) {
            size_t used = record_stream(c, r->buffer, &r->info, r->first_pa, r->total, arena, ARENA_SIZE);
            trim_arena_tail(arena, used);
        }
        pthread_mutex_lock(&c->record_lock);
        __atomic_store_n(&r->done, 1, __ATOMIC_RELEASE);
        c->records_pending--;
        __atomic_add_fetch(&c->records_finished, 1, __ATOMIC_RELEASE);
        pthread_cond_broadcast(&c->record_done);
        pthread_mutex_unlock(&c->record_lock);
    }
    return nullptr;
}

static void record_push(MvkRecord *r)
{
    pthread_mutex_lock(&g_record_lock);
    if (!g_recorders) {
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);
        g_recorders = cpus > 4 ? (uint32_t)(cpus / 2 < 8 ? cpus / 2 : 8) : 2;
        for (uint32_t i = 0; i < g_recorders; i++) {
            pthread_t thread;
            pthread_create(&thread, nullptr, recorder_main, nullptr);
            pthread_detach(thread);
        }
    }
    r->queued = nullptr;
    if (g_record_last)
        g_record_last->queued = r;
    else
        g_record_first = r;
    g_record_last = r;
    pthread_cond_signal(&g_record_work);
    pthread_mutex_unlock(&g_record_lock);
}

/* frees completed recordings whose successors have already finished and will no longer dereference r->after. */
static void reap_records(MvkConnection *c)
{
    for (MvkRecord **link = &c->records; *link;) {
        MvkRecord *r = *link;
        if (__atomic_load_n(&r->done, __ATOMIC_ACQUIRE)) {
            if (r->after) {
                r->after->dependent = nullptr;
                r->after = nullptr;
            }
            if (!r->dependent) {
                *link = r->next;
                free(r);
                continue;
            }
        }
        link = &r->next;
    }
}

/* waits only for pending recordings matching buffer. */
static void drain_buffer(MvkConnection *c, VkCommandBuffer buffer)
{
    if (!c->records || !buffer)
        return;
    for (MvkRecord *r = c->records; r; r = r->next)
        if (r->buffer == buffer && !__atomic_load_n(&r->done, __ATOMIC_ACQUIRE))
            wait_record(c, r);
    reap_records(c);
}

/* waits only for pending recordings matching pool. */
static void drain_pool(MvkConnection *c, VkCommandPool pool)
{
    if (!c->records || !pool)
        return;
    for (MvkRecord *r = c->records; r; r = r->next)
        if (r->pool == pool && !__atomic_load_n(&r->done, __ATOMIC_ACQUIRE))
            wait_record(c, r);
    reap_records(c);
}

/* waits for and releases all queued recordings. */
static void drain_records(MvkConnection *c)
{
    if (!c->records)
        return;
    pthread_mutex_lock(&c->record_lock);
    while (c->records_pending)
        pthread_cond_wait(&c->record_done, &c->record_lock);
    pthread_mutex_unlock(&c->record_lock);
    while (c->records) {
        MvkRecord *r = c->records;
        c->records = r->next;
        free(r);
    }
}

static void record(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkCommandBuffer buffer = (VkCommandBuffer)(uintptr_t)mvk_get_handle(d, 1);
    VkCommandBufferBeginInfo info;
    mvk_get_VkCommandBufferBeginInfo(d, &info);
    uint64_t pa = mvk_get_u64(d);
    uint64_t total = mvk_get_u64(d);
    if (d->error || !buffer || !c->device || total > (1ull << 31))
        return;
    reap_records(c);
    VkCommandPool pool = pool_of(c, buffer);
    MvkRecord *last = nullptr;
    for (MvkRecord *r = c->records; r && !last; r = r->next)
        if (r->pool == pool)
            last = r;
    if (last && __atomic_load_n(&last->done, __ATOMIC_ACQUIRE))
        last = nullptr;
    bool want_aside = pool && pa && total >= RECORD_ASIDE_MIN && !info.pInheritanceInfo;
    bool exec_others = (want_aside || c->records) && pa && total ? executes_others_chain(c, pa, total) : false;
    bool aside = want_aside && !exec_others;
    if (!aside) {
        if (exec_others)
            drain_records(c);
        else if (pool)
            drain_pool(c, pool);
        else
            drain_buffer(c, buffer);
        d->arena_used += record_stream(c, buffer, &info, pa, total, d->arena + d->arena_used, d->arena_size - d->arena_used);
        return;
    }
    MvkRecord *r = calloc(1, sizeof(*r));
    if (!r) {
        drain_pool(c, pool);
        d->arena_used += record_stream(c, buffer, &info, pa, total, d->arena + d->arena_used, d->arena_size - d->arena_used);
        return;
    }
    *r = (MvkRecord){.after = last, .conn = c, .buffer = buffer, .pool = pool, .info = info, .first_pa = pa,
                     .total = total};
    r->info.pNext = nullptr;
    if (last)
        last->dependent = r;
    r->next = c->records;
    c->records = r;
    pthread_mutex_lock(&c->record_lock);
    c->records_pending++;
    pthread_mutex_unlock(&c->record_lock);
    record_push(r);
}

static void reset_command_buffer(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkCommandBuffer buffer = (VkCommandBuffer)(uintptr_t)mvk_get_handle(d, 1);
    uint32_t flags = mvk_get_u32(d);
    if (buffer) {
        VkCommandPool pool = pool_of(c, buffer);
        if (pool)
            drain_pool(c, pool);
        else
            drain_buffer(c, buffer);
        call->fn->vkResetCommandBuffer(buffer, flags);
    }
}

static void reset_command_pool(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkCommandPool pool = (VkCommandPool)mvk_get_handle(d, 0);
    uint32_t flags = mvk_get_u32(d);
    if (pool)
        drain_pool(c, pool);
    if (c->device)
        call->fn->vkResetCommandPool(c->device, pool, flags);
}

static void destroy_command_pool(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    uint64_t id = mvk_get_u64(d);
    VkCommandPool pool = (VkCommandPool)lookup(c, id);
    if (c->device && pool) {
        drain_pool(c, pool);
        pool_of_del_pool(c, pool);
        call->fn->vkDestroyCommandPool(c->device, pool, nullptr);
        mvk_forget(c, (uint64_t)pool);
    }
    bind(c, id, 0);
}

/* ------------------------------------------------------------------ queues and synchronization. */

static void mirror_publish(MvkConnection *c, uint32_t slot, uint64_t value)
{
    uint64_t cur = __atomic_load_n(&c->header->mirror[slot], __ATOMIC_RELAXED);
    while (value > cur && !__atomic_compare_exchange_n(&c->header->mirror[slot], &cur, value, true,
                                                       __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        ;
}

static void note_mirror_signal(MvkConnection *c, VkSemaphore sem, uint64_t value)
{
    if (!c->mirror_count || !sem || !value)
        return;
    for (uint32_t i = 0; i < c->mirror_hi; i++) {
        if (c->mirrors[i].semaphore == sem) {
            if (value > c->mirrors[i].target) {
                c->mirrors[i].target = value;
                c->mirrors_pending = true;
            }
            return;
        }
    }
}

static void forget_mirror(MvkConnection *c, VkSemaphore sem)
{
    if (!c->mirror_count || !sem)
        return;
    for (uint32_t i = 0; i < c->mirror_hi; i++) {
        if (c->mirrors[i].semaphore == sem) {
            c->mirrors[i].semaphore = VK_NULL_HANDLE;
            c->mirrors[i].target = 0;
            c->mirrors[i].lazy = false;
            c->mirror_count--;
            while (c->mirror_hi && !c->mirrors[c->mirror_hi - 1].semaphore)
                c->mirror_hi--;
            return;
        }
    }
}

typedef struct MvkQueueLock {
    MvkQueueEntry *entry;
    bool global;
} MvkQueueLock;

static MvkQueueEntry *queue_entry(MvkConnection *c, VkQueue queue)
{
    for (uint32_t i = 0; i < c->queue_count; i++)
        if (c->queues[i].queue == queue)
            return &c->queues[i];
    return nullptr;
}

static MvkQueueLock queue_lock(MvkConnection *c, VkQueue queue)
{
    MvkQueueEntry *e = queue_entry(c, queue);
    if (!e) {
        pthread_mutex_lock(&c->queue_lock);
        return (MvkQueueLock){nullptr, true};
    }
    bool global = __atomic_load_n(&e->presented, __ATOMIC_ACQUIRE);
    if (global)
        pthread_mutex_lock(&c->queue_lock);
    pthread_mutex_lock(&e->lock);
    return (MvkQueueLock){e, global};
}

static void queue_unlock(MvkConnection *c, MvkQueueLock lk)
{
    if (lk.entry)
        pthread_mutex_unlock(&lk.entry->lock);
    if (lk.global)
        pthread_mutex_unlock(&c->queue_lock);
}

static void queue_submit(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkQueue queue = (VkQueue)(uintptr_t)mvk_get_handle(d, 1);
    uint32_t count = mvk_get_u32(d);
    VkSubmitInfo *submits = mvk_alloc(d, sizeof(VkSubmitInfo) * (count ? count : 1));
    for (uint32_t i = 0; submits && i < count; i++)
        mvk_get_VkSubmitInfo(d, &submits[i]);
    VkFence fence = (VkFence)mvk_get_handle(d, 0);
    if (!d->error && submits && queue) {
        if (c->records) {
            for (uint32_t i = 0; i < count; i++)
                for (uint32_t k = 0; submits[i].pCommandBuffers && k < submits[i].commandBufferCount; k++)
                    drain_buffer(c, submits[i].pCommandBuffers[k]);
        }
        MvkQueueLock lk = queue_lock(c, queue);
        VkResult result = call->fn->vkQueueSubmit(queue, count, submits, fence);
        queue_unlock(c, lk);
        mvk_check(call, result, "vkQueueSubmit");
        if (result == VK_SUCCESS && c->mirror_count) {
            for (uint32_t i = 0; i < count; i++) {
                for (const VkBaseInStructure *p = submits[i].pNext; p; p = p->pNext) {
                    if (p->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) {
                        const VkTimelineSemaphoreSubmitInfo *t = (const VkTimelineSemaphoreSubmitInfo *)p;
                        uint32_t n = MIME_MIN(submits[i].signalSemaphoreCount, t->signalSemaphoreValueCount);
                        for (uint32_t k = 0; k < n; k++)
                            note_mirror_signal(c, submits[i].pSignalSemaphores[k],
                                               t->pSignalSemaphoreValues[k]);
                    }
                }
            }
        }
    }
}

static void queue_submit2(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkQueue queue = (VkQueue)(uintptr_t)mvk_get_handle(d, 1);
    uint32_t count = mvk_get_u32(d);
    VkSubmitInfo2 *submits = mvk_alloc(d, sizeof(VkSubmitInfo2) * (count ? count : 1));
    for (uint32_t i = 0; submits && i < count; i++)
        mvk_get_VkSubmitInfo2(d, &submits[i]);
    VkFence fence = (VkFence)mvk_get_handle(d, 0);
    if (!d->error && submits && queue) {
        if (c->records) {
            for (uint32_t i = 0; i < count; i++)
                for (uint32_t k = 0; submits[i].pCommandBufferInfos && k < submits[i].commandBufferInfoCount; k++)
                    drain_buffer(c, submits[i].pCommandBufferInfos[k].commandBuffer);
        }
        MvkQueueLock lk = queue_lock(c, queue);
        VkResult result = call->fn->vkQueueSubmit2(queue, count, submits, fence);
        queue_unlock(c, lk);
        mvk_check(call, result, "vkQueueSubmit2");
        if (result == VK_SUCCESS && c->mirror_count) {
            for (uint32_t i = 0; i < count; i++)
                for (uint32_t k = 0; k < submits[i].signalSemaphoreInfoCount; k++)
                    note_mirror_signal(c, submits[i].pSignalSemaphoreInfos[k].semaphore,
                                       submits[i].pSignalSemaphoreInfos[k].value);
        }
    }
}

static void reply_result(MvkCall *call, VkResult result)
{
    MvkEncoder *e = mvk_reply_begin(call);
    mvk_put_u32(e, (uint32_t)result);
    mvk_reply_end(call);
}

static void queue_bind_sparse(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkQueue queue = (VkQueue)(uintptr_t)mvk_get_handle(d, 1);
    uint32_t count = mvk_get_u32(d);
    VkBindSparseInfo *infos = mvk_alloc(d, sizeof(VkBindSparseInfo) * (count ? count : 1));
    for (uint32_t i = 0; infos && i < count; i++)
        mvk_get_VkBindSparseInfo(d, &infos[i]);
    VkFence fence = (VkFence)mvk_get_handle(d, 0);
    if (!d->error && infos && queue) {
        MvkQueueLock lk = queue_lock(c, queue);
        VkResult result = call->fn->vkQueueBindSparse(queue, count, infos, fence);
        queue_unlock(c, lk);
        mvk_check(call, result, "vkQueueBindSparse");
    }
}

/* idle waits take the presents sent before them in too. */
static void queue_wait_idle(MvkCall *call)
{
    MvkConnection *c = call->conn;
    VkQueue queue = (VkQueue)(uintptr_t)mvk_get_handle(&call->in, 1);
    mvk_wsi_drain(c);
    MvkQueueLock lk = queue_lock(c, queue);
    VkResult result = queue ? call->fn->vkQueueWaitIdle(queue) : VK_ERROR_DEVICE_LOST;
    queue_unlock(c, lk);
    reply_result(call, result);
}

static void device_wait_idle(MvkCall *call)
{
    MvkConnection *c = call->conn;
    mvk_wsi_drain(c);
    pthread_mutex_lock(&c->queue_lock);
    uint32_t n = c->queue_count;
    for (uint32_t i = 0; i < n; i++)
        pthread_mutex_lock(&c->queues[i].lock);
    VkResult result = c->device ? call->fn->vkDeviceWaitIdle(c->device) : VK_ERROR_DEVICE_LOST;
    for (uint32_t i = n; i > 0; i--)
        pthread_mutex_unlock(&c->queues[i - 1].lock);
    pthread_mutex_unlock(&c->queue_lock);
    reply_result(call, result);
}

static void create_object(MvkCall *call, int op)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    uint64_t id = mvk_get_u64(d);
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    uint64_t handle = 0;
    if (op == MVK_OP_CREATE_FENCE) {
        VkFenceCreateInfo info;
        mvk_get_VkFenceCreateInfo(d, &info);
        if (!d->error && c->device)
            result = c->fn.vkCreateFence(c->device, &info, nullptr, (VkFence *)&handle);
    } else if (op == MVK_OP_CREATE_SEMAPHORE) {
        VkSemaphoreCreateInfo info;
        mvk_get_VkSemaphoreCreateInfo(d, &info);
        if (!d->error && c->device)
            result = c->fn.vkCreateSemaphore(c->device, &info, nullptr, (VkSemaphore *)&handle);
    } else if (op == MVK_OP_CREATE_EVENT) {
        VkEventCreateInfo info;
        mvk_get_VkEventCreateInfo(d, &info);
        if (!d->error && c->device)
            result = c->fn.vkCreateEvent(c->device, &info, nullptr, (VkEvent *)&handle);
    } else if (op == MVK_OP_CREATE_DESCRIPTOR_POOL) {
        VkDescriptorPoolCreateInfo info;
        mvk_get_VkDescriptorPoolCreateInfo(d, &info);
        if (!d->error && c->device)
            result = c->fn.vkCreateDescriptorPool(c->device, &info, nullptr, (VkDescriptorPool *)&handle);
    }
    if (result == VK_SUCCESS) {
        bind(c, id, handle);
        mvk_track(c, handle, op == MVK_OP_CREATE_FENCE       ? MVK_KIND_VkFence
                             : op == MVK_OP_CREATE_SEMAPHORE ? MVK_KIND_VkSemaphore
                             : op == MVK_OP_CREATE_EVENT     ? MVK_KIND_VkEvent
                                                             : MVK_KIND_VkDescriptorPool);
    }
    mvk_check(call, result, "creating a synchronization object");
}

static void destroy_object(MvkCall *call, int op)
{
    MvkConnection *c = call->conn;
    uint64_t id = mvk_get_u64(&call->in);
    uint64_t handle = lookup(c, id);
    if (handle && c->device) {
        if (op == MVK_OP_DESTROY_FENCE)
            c->fn.vkDestroyFence(c->device, (VkFence)handle, nullptr);
        else if (op == MVK_OP_DESTROY_SEMAPHORE) {
            forget_mirror(c, (VkSemaphore)handle);
            mvk_unwatch(c, (VkSemaphore)handle);
            c->fn.vkDestroySemaphore(c->device, (VkSemaphore)handle, nullptr);
        }
        else if (op == MVK_OP_DESTROY_EVENT)
            c->fn.vkDestroyEvent(c->device, (VkEvent)handle, nullptr);
        else if (op == MVK_OP_DESTROY_DESCRIPTOR_POOL)
            c->fn.vkDestroyDescriptorPool(c->device, (VkDescriptorPool)handle, nullptr);
        mvk_forget(c, handle);
    }
    bind(c, id, 0);
}

static void wait_fences(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    uint32_t n = mvk_get_u32(d);
    VkFence *fences = mvk_alloc(d, sizeof(VkFence) * (n ? n : 1));
    for (uint32_t i = 0; fences && i < n; i++)
        fences[i] = (VkFence)mvk_get_handle(d, 0);
    uint32_t all = mvk_get_u32(d);
    uint64_t timeout = mvk_get_u64(d);
    reply_result(call, d->error || !fences || !call->conn->device
                           ? VK_ERROR_DEVICE_LOST
                           : call->fn->vkWaitForFences(call->conn->device, n, fences, all, timeout));
}

static void fence_status(MvkCall *call)
{
    VkFence fence = (VkFence)mvk_get_handle(&call->in, 0);
    reply_result(call, call->conn->device ? call->fn->vkGetFenceStatus(call->conn->device, fence) : VK_ERROR_DEVICE_LOST);
}

static void reset_fences(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    uint32_t n = mvk_get_u32(d);
    VkFence *fences = mvk_alloc(d, sizeof(VkFence) * (n ? n : 1));
    for (uint32_t i = 0; fences && i < n; i++)
        fences[i] = (VkFence)mvk_get_handle(d, 0);
    if (!d->error && fences && call->conn->device)
        call->fn->vkResetFences(call->conn->device, n, fences);
}

static void wait_semaphores(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    VkSemaphoreWaitInfo info;
    mvk_get_VkSemaphoreWaitInfo(d, &info);
    uint64_t timeout = mvk_get_u64(d);
    reply_result(call, d->error || !call->conn->device ? VK_ERROR_DEVICE_LOST
                                                       : call->fn->vkWaitSemaphores(call->conn->device, &info, timeout));
}

static void semaphore_value(MvkCall *call)
{
    VkSemaphore semaphore = (VkSemaphore)mvk_get_handle(&call->in, 0);
    uint64_t value = 0;
    VkResult result = call->conn->device ? call->fn->vkGetSemaphoreCounterValue(call->conn->device, semaphore, &value)
                                         : VK_ERROR_DEVICE_LOST;
    MvkEncoder *e = mvk_reply_begin(call);
    mvk_put_u32(e, (uint32_t)result);
    mvk_put_u64(e, value);
    mvk_reply_end(call);
}

/* descriptor bytes pointed to by the guest union. */
static void get_descriptor(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    VkDescriptorGetInfoEXT info = {VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT};
    info.type = (VkDescriptorType)mvk_get_u32(d);
    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorImageInfo image = {};
    VkDescriptorAddressInfoEXT address = {VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT};
    if (info.type == VK_DESCRIPTOR_TYPE_SAMPLER) {
        sampler = (VkSampler)mvk_get_handle(d, 0);
        info.data.pSampler = &sampler;
    } else if (info.type == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR ||
               info.type == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_NV) {
        info.data.accelerationStructure = mvk_get_u64(d);
    } else if (info.type <= VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT && mvk_get_u32(d)) {
        switch (info.type) {
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
        case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
            image.sampler = (VkSampler)mvk_get_handle(d, 0);
            image.imageView = (VkImageView)mvk_get_handle(d, 0);
            image.imageLayout = (VkImageLayout)mvk_get_u32(d);
            info.data.pSampledImage = &image;
            break;
        default:
            address.address = mvk_get_u64(d);
            address.range = mvk_get_u64(d);
            address.format = (VkFormat)mvk_get_u32(d);
            info.data.pUniformBuffer = &address;
            break;
        }
    }
    uint64_t size = mvk_get_u64(d);
    uint8_t bytes[256] = {};
    if (size > sizeof(bytes))
        size = sizeof(bytes);
    if (!d->error && call->conn->device && call->fn->vkGetDescriptorEXT)
        call->fn->vkGetDescriptorEXT(call->conn->device, &info, (size_t)size, bytes);
    MvkEncoder *e = mvk_reply_begin(call);
    mvk_put_bytes(e, bytes, (size_t)size);
    mvk_reply_end(call);
}

static void signal_semaphore(MvkCall *call)
{
    VkSemaphoreSignalInfo info;
    mvk_get_VkSemaphoreSignalInfo(&call->in, &info);
    if (!call->in.error && call->conn->device && call->fn->vkSignalSemaphore(call->conn->device, &info) == VK_SUCCESS &&
        call->conn->mirror_count) {
        for (uint32_t i = 0; i < MVK_MIRRORS; i++) {
            if (call->conn->mirrors[i].semaphore == info.semaphore) {
                mirror_publish(call->conn, i, info.value);
                if (info.value > call->conn->mirrors[i].target)
                    call->conn->mirrors[i].target = info.value;
                break;
            }
        }
    }
}

static void event_op(MvkCall *call, int op)
{
    VkEvent event = (VkEvent)mvk_get_handle(&call->in, 0);
    VkDevice device = call->conn->device;
    if (!device)
        return;
    if (op == MVK_OP_EVENT_STATUS)
        reply_result(call, call->fn->vkGetEventStatus(device, event));
    else if (op == MVK_OP_SET_EVENT)
        call->fn->vkSetEvent(device, event);
    else
        call->fn->vkResetEvent(device, event);
}

/* ------------------------------------------------------------------ descriptors and queries. */

static void allocate_descriptor_sets(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkDescriptorSetAllocateInfo info;
    mvk_get_VkDescriptorSetAllocateInfo(d, &info);
    uint32_t n = info.descriptorSetCount;
    uint64_t *ids = mvk_alloc(d, sizeof(uint64_t) * (n ? n : 1));
    for (uint32_t i = 0; ids && i < n; i++)
        ids[i] = mvk_get_u64(d);
    VkDescriptorSet *sets = mvk_alloc(d, sizeof(VkDescriptorSet) * (n ? n : 1));
    VkResult result = d->error || !ids || !sets || !c->device
                          ? VK_ERROR_INITIALIZATION_FAILED
                          : c->fn.vkAllocateDescriptorSets(c->device, &info, sets);
    if (result == VK_SUCCESS)
        for (uint32_t i = 0; i < n; i++)
            bind(c, ids[i], (uint64_t)sets[i]);
    /* the guest does not wait for an allocation its count of the pool has room for. */
    if (call->header.reply == MVK_NO_REPLY)
        mvk_check(call, result, "vkAllocateDescriptorSets");
    else
        reply_result(call, result);
}

static void free_descriptor_sets(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkDescriptorPool pool = (VkDescriptorPool)mvk_get_handle(d, 0);
    uint32_t n = mvk_get_u32(d);
    VkDescriptorSet *sets = mvk_alloc(d, sizeof(VkDescriptorSet) * (n ? n : 1));
    for (uint32_t i = 0; sets && i < n; i++) {
        uint64_t id = mvk_get_u64(d);
        sets[i] = (VkDescriptorSet)lookup(c, id);
        bind(c, id, 0);
    }
    if (!d->error && sets && c->device)
        c->fn.vkFreeDescriptorSets(c->device, pool, n, sets);
}

static void reset_descriptor_pool(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    VkDescriptorPool pool = (VkDescriptorPool)mvk_get_handle(d, 0);
    if (call->conn->device)
        call->fn->vkResetDescriptorPool(call->conn->device, pool, 0);
}

static void query_pool_results(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    VkQueryPool pool = (VkQueryPool)mvk_get_handle(d, 0);
    uint32_t first = mvk_get_u32(d), count = mvk_get_u32(d);
    uint64_t size = mvk_get_u64(d), stride = mvk_get_u64(d);
    uint32_t flags = mvk_get_u32(d);
    MvkEncoder *e = mvk_reply_begin(call);
    void *data = size <= call->header.reply_size ? mvk_alloc(d, size) : nullptr;
    VkResult result = data && call->conn->device
                          ? call->fn->vkGetQueryPoolResults(call->conn->device, pool, first, count, size, data, stride, flags)
                          : VK_ERROR_OUT_OF_HOST_MEMORY;
    mvk_put_u32(e, (uint32_t)result);
    mvk_put_blob(e, data, data ? size : 0);
    mvk_reply_end(call);
}

/* ------------------------------------------------------------------ pipelines and shaders created aside. */

/*
 * pipeline compilation takes milliseconds; shader creation takes 1 to 2 ms each. executing them in ring order
 * delayed a browser first frame by 70 ms across dozens of shaders. decode on the connection thread so handle
 * lookups stay ordered, then run driver calls in a worker pool. bind ids on completion; lookups wait only for
 * the needed creation. destruction waits for all earlier creations that may use the object.
 */
typedef struct MvkJob {
    struct MvkJob *next, *prev; /* connection list in call order. */
    struct MvkJob *queued; /* worker pool list. */
    MvkConnection *conn;
    uint32_t op;
    VkDevice device;
    VkPipelineCache cache;
    uint32_t count;
    void *infos;
    uint64_t *ids;
    VkPipeline *pipelines; /* shader handles from one creation, all the same size. */
    bool libraries; /* linked pipeline libraries must survive until creation finishes. */
    bool keyed; /* one shader whose binary is kept on disk under key. */
    uint8_t key[32];
    VkResult result;
    volatile int done;
    int users;    /* recording waiters, updated under job_lock; the last waiter frees it. */
    bool retired; /* finished and unlinked; the last user frees it. */
    uint8_t *memory; /* copied call followed by its decoding arena. */
    MvkOverflowBlock *overflow; /* heap blocks chained by mvk_alloc if the arena overflowed. */
} MvkJob;

static void job_free(MvkJob *job)
{
    MvkDecoder tmp = {.overflow = job->overflow};
    mvk_decoder_destroy(&tmp);
    free(job->memory);
    free(job);
}

static pthread_mutex_t g_pool_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_pool_work = PTHREAD_COND_INITIALIZER;
static MvkJob *g_pool_first, *g_pool_last;
static uint32_t g_pool_threads;
static uint32_t g_shader_parts;

/*
 * radv compiles shader objects without its pipeline cache, so a game compiled every shader again on each start and
 * its draws waited for them. the binary of each shader is kept on disk under a digest of everything its compilation
 * reads; the driver rejects a binary from another driver build, which is then compiled again.
 */
static void shader_path(MvkJob *job, char *out, size_t size)
{
    char hex[65];
    for (int i = 0; i < 32; i++)
        snprintf(hex + i * 2, 3, "%02x", job->key[i]);
    snprintf(out, size, "%s/shaders/%s", job->conn->vm->paths->cache, hex);
}

static VkResult create_shader_kept(MvkJob *job)
{
    const MvkDispatch *fn = &job->conn->fn;
    const VkShaderCreateInfoEXT *info = job->infos;
    VkShaderEXT *out = (VkShaderEXT *)job->pipelines;
    char path[MIME_PATH_MAX];
    shader_path(job, path, sizeof(path));
    size_t size = 0;
    void *data = mime_read_file(path, &size);
    if (data) {
        VkShaderCreateInfoEXT binary = *info;
        binary.codeType = VK_SHADER_CODE_TYPE_BINARY_EXT;
        binary.codeSize = size;
        binary.pCode = data;
        VkResult result = fn->vkCreateShadersEXT(job->device, 1, &binary, nullptr, out);
        free(data);
        if (result == VK_SUCCESS)
            return result;
    }
    VkResult result = fn->vkCreateShadersEXT(job->device, 1, info, nullptr, out);
    if (result != VK_SUCCESS || !fn->vkGetShaderBinaryDataEXT ||
        fn->vkGetShaderBinaryDataEXT(job->device, *out, &size, nullptr) != VK_SUCCESS || !size)
        return result;
    if (!(data = malloc(size)))
        return result;
    if (fn->vkGetShaderBinaryDataEXT(job->device, *out, &size, data) == VK_SUCCESS) {
        char dir[MIME_PATH_MAX], part[MIME_PATH_MAX + 32];
        snprintf(dir, sizeof(dir), "%s/shaders", job->conn->vm->paths->cache);
        snprintf(part, sizeof(part), "%s.%u", path, __atomic_add_fetch(&g_shader_parts, 1, __ATOMIC_RELAXED));
        if (mime_mkdir_p(dir, 0700) && mime_write_file(part, data, size) && rename(part, path) != 0)
            unlink(part);
    }
    free(data);
    return result;
}

/* runs creation on a worker, or on a caller that needs the result before a worker starts. */
static void run_job(MvkJob *job)
{
    {
        const MvkDispatch *fn = &job->conn->fn;
        if (job->keyed)
            job->result = create_shader_kept(job);
        else if (job->op == MVK_OP_vkCreateShadersEXT)
            job->result = fn->vkCreateShadersEXT(job->device, job->count, job->infos, nullptr, (VkShaderEXT *)job->pipelines);
        else if (job->op == MVK_OP_vkCreateGraphicsPipelines)
            job->result = fn->vkCreateGraphicsPipelines(job->device, job->cache, job->count, job->infos, nullptr,
                                                        job->pipelines);
        else
            job->result = fn->vkCreateComputePipelines(job->device, job->cache, job->count, job->infos, nullptr,
                                                       job->pipelines);
        MvkConnection *c = job->conn;
        pthread_mutex_lock(&c->job_lock);
        __atomic_store_n(&job->done, 1, __ATOMIC_RELEASE);
        __atomic_add_fetch(&c->jobs_finished, 1, __ATOMIC_RELEASE);
        pthread_cond_broadcast(&c->job_done);
        pthread_mutex_unlock(&c->job_lock);
    }
}

/* claims an unstarted creation for the waiting caller. */
static bool take_job(MvkJob *job)
{
    bool found = false;
    pthread_mutex_lock(&g_pool_lock);
    MvkJob *previous = nullptr;
    for (MvkJob *j = g_pool_first; j; previous = j, j = j->queued) {
        if (j != job)
            continue;
        if (previous)
            previous->queued = j->queued;
        else
            g_pool_first = j->queued;
        if (g_pool_last == j)
            g_pool_last = previous;
        found = true;
        break;
    }
    pthread_mutex_unlock(&g_pool_lock);
    return found;
}

static void *pool_main(void *arg)
{
    (void)arg;
    mime_set_thread_name("mime-pipelines");
#ifdef __linux__
    (void)setpriority(PRIO_PROCESS, 0, 0);
#endif
    for (;;) {
        pthread_mutex_lock(&g_pool_lock);
        while (!g_pool_first)
            pthread_cond_wait(&g_pool_work, &g_pool_lock);
        MvkJob *job = g_pool_first;
        g_pool_first = job->queued;
        if (!g_pool_first)
            g_pool_last = nullptr;
        pthread_mutex_unlock(&g_pool_lock);
        run_job(job);
    }
    return nullptr;
}

static void pool_push(MvkJob *job)
{
    pthread_mutex_lock(&g_pool_lock);
    if (!g_pool_threads) {
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);
        /* a scene load creates hundreds of shaders that its first draws wait for; leave four cpus to the guest. */
        g_pool_threads = cpus > 6 ? (uint32_t)(cpus - 4) : 2;
        for (uint32_t i = 0; i < g_pool_threads; i++) {
            pthread_t thread;
            pthread_create(&thread, nullptr, pool_main, nullptr);
            pthread_detach(thread);
        }
    }
    job->queued = nullptr;
    if (g_pool_last)
        g_pool_last->queued = job;
    else
        g_pool_first = job;
    g_pool_last = job;
    pthread_cond_signal(&g_pool_work);
    pthread_mutex_unlock(&g_pool_lock);
}

/* binds completed ids and releases the creation. */
static void finish_job(MvkConnection *c, MvkJob *job)
{
    /* bind before unlinking so recording workers always find the handle or its pending creation. */
    for (uint32_t i = 0; i < job->count; i++) {
        bind(c, job->ids[i], (uint64_t)job->pipelines[i]);
        mvk_track(c, (uint64_t)job->pipelines[i], job->op == MVK_OP_vkCreateShadersEXT ? MVK_KIND_VkShaderEXT : MVK_KIND_VkPipeline);
    }
    pthread_mutex_lock(&c->job_lock);
    if (job->prev)
        job->prev->next = job->next;
    else
        c->jobs = job->next;
    if (job->next)
        job->next->prev = job->prev;
    else
        c->last_job = job->prev;
    bool in_use = job->users > 0;
    job->retired = in_use;
    pthread_mutex_unlock(&c->job_lock);
    if (job->result != VK_SUCCESS)
        mime_warn("vulkan: %s failed: %d", mvk_generated_names[job->op], job->result);
    if (!in_use)
        job_free(job);
}

static void wait_job(MvkConnection *c, MvkJob *job)
{
    if (!__atomic_load_n(&job->done, __ATOMIC_ACQUIRE) && take_job(job))
        run_job(job);
    pthread_mutex_lock(&c->job_lock);
    while (!__atomic_load_n(&job->done, __ATOMIC_ACQUIRE))
        pthread_cond_wait(&c->job_done, &c->job_lock);
    pthread_mutex_unlock(&c->job_lock);
    finish_job(c, job);
}

/* binds all completed creations. */
static void reap_jobs(MvkConnection *c)
{
    for (MvkJob *job = c->jobs, *next; job; job = next) {
        next = job->next;
        if (__atomic_load_n(&job->done, __ATOMIC_ACQUIRE))
            finish_job(c, job);
    }
}

static void drain_jobs(MvkConnection *c)
{
    while (c->jobs)
        wait_job(c, c->jobs);
}

static uint64_t await_id(MvkConnection *c, uint64_t id)
{
    for (MvkJob *job = c->jobs; job; job = job->next)
        for (uint32_t i = 0; i < job->count; i++)
            if (job->ids[i] == id) {
                wait_job(c, job);
                return table_get(c, id);
            }
    return 0;
}

/* recording workers wait for the requested creation or its completed handle binding. */
static uint64_t await_id_aside(MvkConnection *c, uint64_t id)
{
    uint64_t handle = 0;
    pthread_mutex_lock(&c->job_lock);
    for (MvkJob *job = c->jobs; job && !handle; job = job->next)
        for (uint32_t i = 0; i < job->count; i++)
            if (job->ids[i] == id) {
                job->users++;
                if (!__atomic_load_n(&job->done, __ATOMIC_ACQUIRE)) {
                    /* run an unstarted job here, releasing the lock workers need to report completion. */
                    pthread_mutex_unlock(&c->job_lock);
                    if (take_job(job))
                        run_job(job);
                    pthread_mutex_lock(&c->job_lock);
                }
                while (!__atomic_load_n(&job->done, __ATOMIC_ACQUIRE))
                    pthread_cond_wait(&c->job_done, &c->job_lock);
                handle = (uint64_t)job->pipelines[i];
                if (--job->users == 0 && job->retired) {
                    /* the connection finished this job during use; the last user frees it. */
                    pthread_mutex_unlock(&c->job_lock);
                    job_free(job);
                    return handle ? handle : table_get(c, id);
                }
                break;
            }
    pthread_mutex_unlock(&c->job_lock);
    return handle ? handle : table_get(c, id);
}

static bool links_libraries(const void *next)
{
    for (const VkBaseInStructure *s = next; s; s = s->pNext)
        if (s->sType == VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR)
            return true;
    return false;
}

/* digests a descriptor set layout's encoded creation, which follows the device id and precedes the new id. */
static void create_set_layout(MvkCall *call)
{
    MvkConnection *c = call->conn;
    const uint8_t *start = call->in.p;
    mvk_generated_commands[MVK_OP_vkCreateDescriptorSetLayout](call);
    const uint8_t *end = call->in.p;
    if (call->in.error || end - start < 16)
        return;
    uint64_t id;
    memcpy(&id, end - 8, sizeof(id));
    uint64_t handle = table_get(c, id);
    if (!handle)
        return;
    size_t at = 0;
    while (at < c->set_layout_count && c->set_layouts[at].handle != handle)
        at++;
    if (at == c->set_layout_count) {
        if (c->set_layout_count == c->set_layout_cap) {
            size_t cap = c->set_layout_cap ? c->set_layout_cap * 2 : 16;
            void *grown = realloc(c->set_layouts, cap * sizeof(*c->set_layouts));
            if (!grown)
                return;
            c->set_layouts = grown;
            c->set_layout_cap = cap;
        }
        c->set_layout_count++;
    }
    c->set_layouts[at].handle = handle;
    MimeSha256 sha;
    mime_sha256_init(&sha);
    mime_sha256_update(&sha, start + 8, (size_t)(end - 8 - (start + 8)));
    mime_sha256_final(&sha, c->set_layouts[at].digest);
}

static bool set_layout_digest(MvkConnection *c, VkDescriptorSetLayout layout, uint8_t digest[32])
{
    memset(digest, 0, 32);
    if (!layout)
        return true;
    for (size_t i = 0; i < c->set_layout_count; i++)
        if (c->set_layouts[i].handle == (uint64_t)layout) {
            memcpy(digest, c->set_layouts[i].digest, 32);
            return true;
        }
    return false;
}

/* keys one unlinked spir-v shader by the device and everything its creation reads. */
static bool key_shader(MvkConnection *c, const VkShaderCreateInfoEXT *info, uint8_t key[32])
{
    if (info->pNext || info->codeType != VK_SHADER_CODE_TYPE_SPIRV_EXT || (info->flags & VK_SHADER_CREATE_LINK_STAGE_BIT_EXT) ||
        !info->pCode || !info->pName || !c->fn.vkGetShaderBinaryDataEXT || !c->physical_device || !c->vm ||
        !c->vm->paths || !c->vm->paths->cache[0])
        return false;
    VkPhysicalDeviceProperties props;
    c->fn.vkGetPhysicalDeviceProperties(c->physical_device, &props);
    MimeSha256 sha;
    mime_sha256_init(&sha);
    static const char tag[] = "mime shader 1";
    mime_sha256_update(&sha, tag, sizeof(tag));
    mime_sha256_update(&sha, props.pipelineCacheUUID, VK_UUID_SIZE);
    uint32_t fixed[] = {props.vendorID, props.deviceID, props.driverVersion, info->flags, info->stage, info->nextStage,
                        (uint32_t)info->codeSize, info->setLayoutCount, info->pushConstantRangeCount};
    mime_sha256_update(&sha, fixed, sizeof(fixed));
    mime_sha256_update(&sha, info->pCode, info->codeSize);
    mime_sha256_update(&sha, info->pName, strlen(info->pName) + 1);
    for (uint32_t i = 0; i < info->setLayoutCount; i++) {
        uint8_t digest[32];
        if (!set_layout_digest(c, info->pSetLayouts[i], digest))
            return false;
        mime_sha256_update(&sha, digest, sizeof(digest));
    }
    if (info->pushConstantRangeCount)
        mime_sha256_update(&sha, info->pPushConstantRanges, info->pushConstantRangeCount * sizeof(VkPushConstantRange));
    const VkSpecializationInfo *spec = info->pSpecializationInfo;
    if (spec) {
        uint32_t counts[] = {spec->mapEntryCount, (uint32_t)spec->dataSize};
        mime_sha256_update(&sha, counts, sizeof(counts));
        if (spec->mapEntryCount)
            mime_sha256_update(&sha, spec->pMapEntries, spec->mapEntryCount * sizeof(VkSpecializationMapEntry));
        if (spec->dataSize)
            mime_sha256_update(&sha, spec->pData, spec->dataSize);
    }
    mime_sha256_final(&sha, key);
    return true;
}

/* vkCreateGraphicsPipelines, vkCreateComputePipelines and vkCreateShadersEXT, decoded here and run by the pool. */
static void create_pipelines_aside(MvkCall *call)
{
    MvkConnection *c = call->conn;
    uint32_t op = call->header.op;
    bool graphics = op == MVK_OP_vkCreateGraphicsPipelines, shaders = op == MVK_OP_vkCreateShadersEXT;
    size_t size = (size_t)(call->in.end - call->in.start), arena = size * 8 + 65536;
    MvkJob *job = calloc(1, sizeof(*job));
    uint8_t *memory = job ? malloc(size + arena) : nullptr;
    if (!memory) {
        free(job);
        mvk_check(call, VK_ERROR_OUT_OF_HOST_MEMORY, mvk_generated_names[op]);
        return;
    }
    memcpy(memory, call->in.start, size);
    MvkDecoder d = {memory, memory, memory + size, 0, c, memory + size, 0, arena, nullptr};
    job->conn = c;
    job->op = op;
    job->memory = memory;
    job->device = (VkDevice)mvk_get_handle(&d, 1);
    if (!shaders)
        job->cache = (VkPipelineCache)mvk_get_handle(&d, 0);
    job->count = mvk_get_u32(&d);
    size_t info_size = shaders ? sizeof(VkShaderCreateInfoEXT)
                       : graphics ? sizeof(VkGraphicsPipelineCreateInfo) : sizeof(VkComputePipelineCreateInfo);
    if (mvk_get_u32(&d)) {
        job->infos = mvk_alloc(&d, (size_t)job->count * info_size);
        for (uint32_t i = 0; job->infos && i < job->count; i++) {
            if (shaders) {
                mvk_get_VkShaderCreateInfoEXT(&d, &((VkShaderCreateInfoEXT *)job->infos)[i]);
            } else if (graphics) {
                VkGraphicsPipelineCreateInfo *info = &((VkGraphicsPipelineCreateInfo *)job->infos)[i];
                mvk_get_VkGraphicsPipelineCreateInfo(&d, info);
                job->libraries |= links_libraries(info->pNext);
            } else {
                mvk_get_VkComputePipelineCreateInfo(&d, &((VkComputePipelineCreateInfo *)job->infos)[i]);
            }
        }
    }
    job->ids = mvk_alloc(&d, sizeof(uint64_t) * job->count);
    job->pipelines = mvk_alloc(&d, sizeof(VkPipeline) * job->count);
    for (uint32_t i = 0; job->ids && i < job->count; i++)
        job->ids[i] = mvk_get_u64(&d);
    job->overflow = d.overflow;
    d.overflow = nullptr;
    if (d.error || !job->infos || !job->ids || !job->pipelines) {
        mvk_malformed(call, mvk_generated_names[op]);
        job_free(job);
        return;
    }
    if (shaders ? !c->fn.vkCreateShadersEXT : graphics ? !c->fn.vkCreateGraphicsPipelines : !c->fn.vkCreateComputePipelines) {
        mvk_unsupported(call, mvk_generated_names[op]);
        job_free(job);
        return;
    }
    if (shaders && job->count == 1)
        job->keyed = key_shader(c, job->infos, job->key);
    /* the ids may be those of pipelines destroyed before: their lookups now wait for this creation. */
    for (uint32_t i = 0; i < job->count; i++)
        table_set(c, job->ids[i], 0);
    pthread_mutex_lock(&c->job_lock);
    job->prev = c->last_job;
    if (c->last_job)
        c->last_job->next = job;
    else
        c->jobs = job;
    c->last_job = job;
    pthread_mutex_unlock(&c->job_lock);
    pool_push(job);
}

/* wait for pending creations before destroying resources they may use. */
static bool waits_for_jobs(MvkConnection *c, uint32_t op)
{
    switch (op) {
    case MVK_OP_vkDestroyShaderModule:
    case MVK_OP_vkDestroyPipelineCache:
    case MVK_OP_vkDestroyPipelineLayout:
    case MVK_OP_vkDestroySampler:
    case MVK_OP_vkDestroyDescriptorSetLayout:
    case MVK_OP_vkDestroyRenderPass:
    case MVK_OP_vkDestroySamplerYcbcrConversion:
    case MVK_OP_DESTROY_DEVICE:
        return true;
    case MVK_OP_vkDestroyPipeline:
        for (MvkJob *job = c->jobs; job; job = job->next)
            if (job->libraries)
                return true;
        return false;
    default:
        return false;
    }
}

/* ------------------------------------------------------------------ watched semaphores. */

/*
 * waiting on the connection thread would block all process calls. the guest first polls timeline values, then
 * registers waits after a timeout. a watcher waits on those values and a wake semaphore for new
 * registrations. it increments header events and raises the interrupt for completed waits; the guest wakes
 * and polls again.
 */
typedef struct MvkWatch {
    VkSemaphore semaphore;
    uint64_t value;
    /* a mirror's header slot, which stays watched for the value after the one it holds; -1 for a wait. */
    int32_t slot;
    /* for a wait (slot < 0) on a mirrored semaphore, the header slot to update before counting an event. */
    int32_t notify_slot;
    /* for a lazily armed mirror (slot >= 0), stop watching once value reaches target; 0 stays persistent. */
    uint64_t target;
} MvkWatch;

/* c->watch_lock held. */
static void wake_watcher(MvkConnection *c)
{
    VkSemaphoreSignalInfo signal = {VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, nullptr, c->wake, ++c->wake_value};
    c->fn.vkSignalSemaphore(c->device, &signal);
    pthread_cond_broadcast(&c->watch_round);
}

static void *watcher_main(void *arg)
{
    MvkConnection *c = arg;
    mime_set_thread_name("mime-vk-watch");
#ifdef __linux__
    (void)setpriority(PRIO_PROCESS, 0, -15);
#endif
    VkSemaphore *semaphores = nullptr;
    uint64_t *values = nullptr;
    uint32_t capacity = 0;
    uint64_t seen_wake = 0;
    for (;;) {
        pthread_mutex_lock(&c->watch_lock);
        while (!c->watch_stop && c->watch_count == 0) {
            seen_wake = c->wake_value;
            pthread_cond_wait(&c->watch_round, &c->watch_lock);
        }
        if (c->watch_stop) {
            pthread_mutex_unlock(&c->watch_lock);
            break;
        }
        bool need_wait = c->wake_value == seen_wake;
        uint64_t n = 0;
        if (need_wait) {
            if (c->watch_count + 1 > capacity) {
                capacity = (c->watch_count + 1) * 2;
                semaphores = realloc(semaphores, capacity * sizeof(*semaphores));
                values = realloc(values, capacity * sizeof(*values));
            }
            for (uint32_t i = 0; i < c->watch_count; i++, n++) {
                semaphores[n] = c->watches[i].semaphore;
                values[n] = c->watches[i].value;
            }
            semaphores[n] = c->wake;
            values[n++] = seen_wake + 1;
            c->watch_waiting = true;
        } else {
            seen_wake = c->wake_value;
        }
        pthread_mutex_unlock(&c->watch_lock);

        if (need_wait) {
            VkSemaphoreWaitInfo wait = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, VK_SEMAPHORE_WAIT_ANY_BIT,
                                        (uint32_t)n, semaphores, values};
            c->fn.vkWaitSemaphores(c->device, &wait, UINT64_MAX);
        }

        pthread_mutex_lock(&c->watch_lock);
        c->watch_waiting = false;
        seen_wake = c->wake_value;
        bool reached = false;
        for (uint32_t i = 0; i < c->watch_count;) {
            uint64_t value = 0;
            VkResult got = c->fn.vkGetSemaphoreCounterValue(c->device, c->watches[i].semaphore, &value);
            if (c->watches[i].slot >= 0 && got == VK_SUCCESS) {
                if (value >= c->watches[i].value) {
                    mirror_publish(c, (uint32_t)c->watches[i].slot, value);
                    if (c->watches[i].target && value >= c->watches[i].target) {
                        c->watches[i] = c->watches[--c->watch_count];
                        continue;
                    }
                    c->watches[i].value = value + 1;
                }
                i++;
                continue;
            }
            if (got != VK_SUCCESS || value >= c->watches[i].value) {
                if (got == VK_SUCCESS && c->watches[i].notify_slot >= 0)
                    mirror_publish(c, (uint32_t)c->watches[i].notify_slot, value);
                c->watches[i] = c->watches[--c->watch_count];
                reached = true;
            } else {
                i++;
            }
        }
        c->rounds++;
        pthread_cond_broadcast(&c->watch_round);
        pthread_mutex_unlock(&c->watch_lock);
        if (reached) {
            __atomic_add_fetch(&c->header->events, 1, __ATOMIC_RELEASE);
            mime_vm_raise_irq(c->vm, MIME_IRQ_GPU);
        }
    }
    free(semaphores);
    free(values);
    return nullptr;
}

static bool start_watcher(MvkConnection *c)
{
    if (c->watching)
        return true;
    VkSemaphoreTypeCreateInfo type = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
    if (c->fn.vkCreateSemaphore(c->device, &info, nullptr, &c->wake) != VK_SUCCESS)
        return false;
    c->wake_value = 0;
    c->watch_waiting = false;
    c->watch_stop = false;
    c->watching = true;
    pthread_create(&c->watcher, nullptr, watcher_main, c);
    return true;
}

static void add_watch(MvkConnection *c, VkSemaphore semaphore, uint64_t value, int32_t slot, int32_t notify_slot,
                      uint64_t target)
{
    if (c->watch_count == c->watch_capacity) {
        c->watch_capacity = c->watch_capacity ? c->watch_capacity * 2 : 16;
        c->watches = realloc(c->watches, c->watch_capacity * sizeof(*c->watches));
    }
    c->watches[c->watch_count++] = (MvkWatch){semaphore, value, slot, notify_slot, target};
}

static int32_t mirror_slot_of(const MvkConnection *c, VkSemaphore sem)
{
    if (!c->mirror_count || !sem)
        return -1;
    for (uint32_t i = 0; i < c->mirror_hi; i++)
        if (c->mirrors[i].semaphore == sem)
            return (int32_t)i;
    return -1;
}

/* polls mirrored semaphores directly on the connection thread during its short idle spin. */
static void poll_mirrors(MvkConnection *c)
{
    if (!c->mirrors_pending || !c->device || !c->fn.vkGetSemaphoreCounterValue)
        return;
    bool pending = false;
    for (uint32_t i = 0; i < c->mirror_hi; i++) {
        VkSemaphore sem = c->mirrors[i].semaphore;
        if (!sem)
            continue;
        uint64_t target = c->mirrors[i].target;
        if (__atomic_load_n(&c->header->mirror[i], __ATOMIC_RELAXED) >= target)
            continue;
        uint64_t value = 0;
        if (c->fn.vkGetSemaphoreCounterValue(c->device, sem, &value) == VK_SUCCESS) {
            mirror_publish(c, i, value);
            if (value < target)
                pending = true;
        }
    }
    c->mirrors_pending = pending;
}

/* arms the background watcher for lazy fence mirrors whose GPU work outlived the short idle spin. */
static void arm_lazy_mirrors(MvkConnection *c)
{
    if (!c->mirrors_pending || !c->device || !c->fn.vkWaitSemaphores)
        return;
    bool locked = false;
    for (uint32_t i = 0; i < c->mirror_hi; i++) {
        VkSemaphore sem = c->mirrors[i].semaphore;
        if (!sem || !c->mirrors[i].lazy)
            continue;
        uint64_t target = c->mirrors[i].target;
        uint64_t cur = __atomic_load_n(&c->header->mirror[i], __ATOMIC_ACQUIRE);
        if (cur >= target)
            continue;
        if (!start_watcher(c))
            return;
        if (!locked) {
            pthread_mutex_lock(&c->watch_lock);
            locked = true;
        }
        bool found = false;
        for (uint32_t k = 0; k < c->watch_count && !found; k++) {
            if (c->watches[k].slot == (int32_t)i && c->watches[k].semaphore == sem) {
                if (cur + 1 < c->watches[k].value)
                    c->watches[k].value = cur + 1;
                if (target > c->watches[k].target)
                    c->watches[k].target = target;
                found = true;
            }
        }
        if (!found)
            add_watch(c, sem, cur + 1, (int32_t)i, -1, target);
    }
    if (locked) {
        wake_watcher(c);
        pthread_mutex_unlock(&c->watch_lock);
    }
}

/*
 * mirror timeline values in a header slot so the guest can read them without calls. update on advancement;
 * the guest reuses a slot only after the connection processes semaphore destruction.
 */
static void mirror_semaphore(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkSemaphore semaphore = (VkSemaphore)mvk_get_handle(d, 0);
    uint32_t raw_slot = mvk_get_u32(d);
    bool lazy = (raw_slot & MVK_MIRROR_LAZY) != 0;
    uint32_t slot = raw_slot & ~MVK_MIRROR_LAZY;
    if (d->error || !c->device || !semaphore || slot >= MVK_MIRRORS || !c->fn.vkWaitSemaphores)
        return;
    uint64_t value = 0;
    if (c->fn.vkGetSemaphoreCounterValue(c->device, semaphore, &value) != VK_SUCCESS)
        return;
    __atomic_store_n(&c->header->mirror[slot], value, __ATOMIC_RELEASE);
    if (!c->mirrors[slot].semaphore)
        c->mirror_count++;
    if (slot + 1 > c->mirror_hi)
        c->mirror_hi = slot + 1;
    c->mirrors[slot].semaphore = semaphore;
    c->mirrors[slot].target = value;
    c->mirrors[slot].lazy = lazy;
    if (lazy)
        return;
    if (!start_watcher(c))
        return;
    pthread_mutex_lock(&c->watch_lock);
    add_watch(c, semaphore, value + 1, (int32_t)slot, -1, 0);
    wake_watcher(c);
    pthread_mutex_unlock(&c->watch_lock);
}

/* importing another device semaphore payload invalidates the cached value; refresh both mirror and watch. */
void mvk_mirror_refresh(MvkConnection *c, VkSemaphore semaphore)
{
    if (!c->watching)
        return;
    pthread_mutex_lock(&c->watch_lock);
    uint64_t value = 0;
    if (c->fn.vkGetSemaphoreCounterValue(c->device, semaphore, &value) == VK_SUCCESS) {
        for (uint32_t i = 0; i < c->watch_count; i++) {
            if (c->watches[i].semaphore == semaphore && c->watches[i].slot >= 0) {
                __atomic_store_n(&c->header->mirror[c->watches[i].slot], value, __ATOMIC_RELEASE);
                c->watches[i].value = value + 1;
            }
        }
    }
    wake_watcher(c);
    pthread_mutex_unlock(&c->watch_lock);
}

static void watch_semaphores(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    uint32_t n = mvk_get_u32(d);
    if (d->error || !c->device || !c->fn.vkWaitSemaphores || !start_watcher(c))
        return;
    pthread_mutex_lock(&c->watch_lock);
    bool added = false;
    for (uint32_t i = 0; i < n && !d->error; i++) {
        VkSemaphore semaphore = (VkSemaphore)mvk_get_handle(d, 0);
        uint64_t value = mvk_get_u64(d);
        bool known = !semaphore;
        for (uint32_t k = 0; k < c->watch_count && !known; k++)
            known = c->watches[k].slot < 0 && c->watches[k].semaphore == semaphore && c->watches[k].value == value;
        if (known)
            continue;
        add_watch(c, semaphore, value, -1, mirror_slot_of(c, semaphore), 0);
        added = true;
    }
    /* a known watch is already in the watcher's wait set, or in the list it rebuilds that set from. */
    if (added)
        wake_watcher(c);
    pthread_mutex_unlock(&c->watch_lock);
}

/* a semaphore going away leaves the watches, and the watcher's wait, before it is destroyed. */
void mvk_unwatch(MvkConnection *c, VkSemaphore semaphore)
{
    if (!c->watching)
        return;
    pthread_mutex_lock(&c->watch_lock);
    bool watched = false;
    for (uint32_t i = 0; i < c->watch_count;) {
        if (c->watches[i].semaphore == semaphore) {
            c->watches[i] = c->watches[--c->watch_count];
            watched = true;
        } else {
            i++;
        }
    }
    if (watched && c->watch_waiting) {
        uint64_t round = c->rounds;
        wake_watcher(c);
        while (c->watch_waiting && c->rounds <= round)
            pthread_cond_wait(&c->watch_round, &c->watch_lock);
    }
    pthread_mutex_unlock(&c->watch_lock);
}

static void stop_watcher(MvkConnection *c)
{
    if (!c->watching)
        return;
    pthread_mutex_lock(&c->watch_lock);
    c->watch_stop = true;
    wake_watcher(c);
    pthread_mutex_unlock(&c->watch_lock);
    pthread_join(c->watcher, nullptr);
    c->fn.vkDestroySemaphore(c->device, c->wake, nullptr);
    c->wake = VK_NULL_HANDLE;
    c->watch_count = 0;
    c->watch_waiting = false;
    c->watching = false;
}

/* ------------------------------------------------------------------ running calls. */

static void get_pipeline_cache_data(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkDevice device = (VkDevice)mvk_get_handle(d, 1);
    VkPipelineCache cache = (VkPipelineCache)mvk_get_handle(d, 0);
    uint64_t cap = mvk_get_u64(d);
    uint64_t gpa = mvk_get_u64(d);
    if (d->error) {
        mvk_malformed(call, "vkGetPipelineCacheData");
        return;
    }
    if (!c->fn.vkGetPipelineCacheData) {
        mvk_unsupported(call, "vkGetPipelineCacheData");
        return;
    }
    void *dst = nullptr;
    if (gpa && cap > 0) {
        dst = mime_vm_phys_rw(c->vm, gpa, (size_t)cap);
        if (!dst) {
            MvkEncoder *e = mvk_reply_begin(call);
            mvk_put_u32(e, (uint32_t)VK_ERROR_OUT_OF_HOST_MEMORY);
            mvk_put_u64(e, 0);
            mvk_reply_end(call);
            return;
        }
    }
    size_t actual = (size_t)cap;
    VkResult r = c->fn.vkGetPipelineCacheData(device, cache, &actual, dst);
    MvkEncoder *e = mvk_reply_begin(call);
    mvk_put_u32(e, (uint32_t)r);
    mvk_put_u64(e, (uint64_t)actual);
    mvk_reply_end(call);
}

static void run_hand(MvkCall *call)
{
    switch (call->header.op) {
    case MVK_OP_INSTANCE_EXTENSIONS: instance_extensions(call); break;
    case MVK_OP_CREATE_INSTANCE: create_instance(call); break;
    case MVK_OP_DESTROY_INSTANCE: break; /* the connection outlives it, and goes with the process. */
    case MVK_OP_PHYSICAL_DEVICES: physical_devices(call); break;
    case MVK_OP_DEVICE_EXTENSIONS: device_extensions(call); break;
    case MVK_OP_CREATE_DEVICE: create_device(call); break;
    case MVK_OP_DESTROY_DEVICE: destroy_device(call); break;
    case MVK_OP_ALLOCATE_MEMORY: allocate_memory(call); break;
    case MVK_OP_FREE_MEMORY: free_memory(call); break;
    case MVK_OP_ALLOCATE_COMMAND_BUFFERS: allocate_command_buffers(call); break;
    case MVK_OP_FREE_COMMAND_BUFFERS: free_command_buffers(call); break;
    case MVK_OP_RECORD: record(call); break;
    case MVK_OP_RESET_COMMAND_BUFFER: reset_command_buffer(call); break;
    case MVK_OP_RESET_COMMAND_POOL: reset_command_pool(call); break;
    case MVK_OP_DESTROY_COMMAND_POOL: destroy_command_pool(call); break;
    case MVK_OP_QUEUE_SUBMIT: queue_submit(call); break;
    case MVK_OP_QUEUE_SUBMIT2: queue_submit2(call); break;
    case MVK_OP_QUEUE_WAIT_IDLE: queue_wait_idle(call); break;
    case MVK_OP_QUEUE_BIND_SPARSE: queue_bind_sparse(call); break;
    case MVK_OP_DEVICE_WAIT_IDLE: device_wait_idle(call); break;
    case MVK_OP_CREATE_FENCE:
    case MVK_OP_CREATE_SEMAPHORE:
    case MVK_OP_CREATE_EVENT:
    case MVK_OP_CREATE_DESCRIPTOR_POOL: create_object(call, (int)call->header.op); break;
    case MVK_OP_DESTROY_FENCE:
    case MVK_OP_DESTROY_SEMAPHORE:
    case MVK_OP_DESTROY_EVENT:
    case MVK_OP_DESTROY_DESCRIPTOR_POOL: destroy_object(call, (int)call->header.op); break;
    case MVK_OP_WAIT_FENCES: wait_fences(call); break;
    case MVK_OP_FENCE_STATUS: fence_status(call); break;
    case MVK_OP_RESET_FENCES: reset_fences(call); break;
    case MVK_OP_WAIT_SEMAPHORES: wait_semaphores(call); break;
    case MVK_OP_SEMAPHORE_VALUE: semaphore_value(call); break;
    case MVK_OP_SIGNAL_SEMAPHORE: signal_semaphore(call); break;
    case MVK_OP_EVENT_STATUS:
    case MVK_OP_SET_EVENT:
    case MVK_OP_RESET_EVENT: event_op(call, (int)call->header.op); break;
    case MVK_OP_ALLOCATE_DESCRIPTOR_SETS: allocate_descriptor_sets(call); break;
    case MVK_OP_FREE_DESCRIPTOR_SETS: free_descriptor_sets(call); break;
    case MVK_OP_RESET_DESCRIPTOR_POOL: reset_descriptor_pool(call); break;
    case MVK_OP_QUERY_POOL_RESULTS: query_pool_results(call); break;
    case MVK_OP_CREATE_SWAPCHAIN: mvk_wsi_create_swapchain(call); break;
    case MVK_OP_DESTROY_SWAPCHAIN: mvk_wsi_destroy_swapchain(call); break;
    case MVK_OP_ACQUIRE_IMAGE: mvk_wsi_acquire(call); break;
    case MVK_OP_PRESENT: {
        MvkDecoder peek = call->in;
        peek.overflow = nullptr;
        VkQueue q = (VkQueue)(uintptr_t)mvk_get_handle(&peek, 1);
        if (!peek.error && q) {
            MvkQueueEntry *qe = queue_entry(call->conn, q);
            if (qe)
                __atomic_store_n(&qe->presented, true, __ATOMIC_RELEASE);
        }
        mvk_wsi_present(call);
        break;
    }
    case MVK_OP_HDR_METADATA: mvk_wsi_hdr_metadata(call); break;
    case MVK_OP_GET_DESCRIPTOR: get_descriptor(call); break;
    case MVK_OP_WATCH_SEMAPHORES: watch_semaphores(call); break;
    case MVK_OP_MIRROR_SEMAPHORE: mirror_semaphore(call); break;
    case MVK_OP_VIDEO_CAPS: mvk_video_caps(call); break;
    case MVK_OP_VIDEO_CREATE: mvk_video_create(call); break;
    case MVK_OP_VIDEO_DESTROY: mvk_video_destroy(call); break;
    case MVK_OP_VIDEO_DECODE: mvk_video_decode(call); break;
    case MVK_OP_SHARE_EXPORT_MEMORY: mvk_share_export_memory(call); break;
    case MVK_OP_SHARE_IMPORT_MEMORY: mvk_share_import_memory(call); break;
    case MVK_OP_SHARE_EXPORT_SEMAPHORE: mvk_share_export_semaphore(call); break;
    case MVK_OP_SHARE_IMPORT_SEMAPHORE: mvk_share_import_semaphore(call); break;
    case MVK_OP_GET_PIPELINE_CACHE_DATA: get_pipeline_cache_data(call); break;
    default:
        mime_warn("vulkan: unknown call %#x", call->header.op);
        break;
    }
}

static void run_call(MvkCall *call)
{
    uint32_t op = call->header.op;
    MvkConnection *c = call->conn;
    mvk_video_enter(c);
    if (c->jobs) {
        uint32_t finished = __atomic_load_n(&c->jobs_finished, __ATOMIC_ACQUIRE);
        if (finished != c->jobs_seen) {
            c->jobs_seen = finished;
            reap_jobs(c);
        }
        if (c->jobs && waits_for_jobs(c, op))
            drain_jobs(c);
    }
    if (c->records) {
        uint32_t finished = __atomic_load_n(&c->records_finished, __ATOMIC_ACQUIRE);
        if (finished != c->records_seen) {
            c->records_seen = finished;
            reap_records(c);
        }
        if (c->records) {
            if (op == MVK_OP_DESTROY_DEVICE) {
                drain_records(c);
            } else if (op == MVK_OP_vkTrimCommandPool) {
                MvkDecoder peek = call->in;
                peek.overflow = nullptr;
                mvk_get_handle(&peek, 1);
                VkCommandPool pool = (VkCommandPool)mvk_get_handle(&peek, 0);
                if (!peek.error && pool)
                    drain_pool(c, pool);
                else
                    drain_records(c);
            }
        }
    }
    if (op == MVK_OP_vkCreateGraphicsPipelines || op == MVK_OP_vkCreateComputePipelines ||
        op == MVK_OP_vkCreateShadersEXT)
        create_pipelines_aside(call);
    else if (op == MVK_OP_vkCreateDescriptorSetLayout && mvk_generated_commands[op])
        create_set_layout(call);
    else if (op > MVK_OP_NONE && op < MVK_OP_GENERATED_COUNT && mvk_generated_commands[op])
        mvk_generated_commands[op](call);
    else if (op >= MVK_OP_HAND && op < MVK_OP_HAND_END)
        run_hand(call);
    else
        mime_warn("vulkan: unknown call %#x", op);
    if (call->in.error)
        mime_warn("vulkan: malformed call %#x", op);
}

static void *connection_main(void *arg)
{
    MvkConnection *c = arg;
    mime_set_thread_name("mime-vulkan");
#ifdef __linux__
    (void)setpriority(PRIO_PROCESS, 0, -15);
#endif
    MvkHeader *h = c->header;
    uint64_t get = h->get;
    for (;;) {
        uint64_t put = __atomic_load_n(&h->put, __ATOMIC_ACQUIRE);
        if (put == get) {
            /* drain queued calls, including final destructions, before closing. */
            if (atomic_load_explicit(&c->closing, memory_order_acquire))
                break;
            /* a short spin catches the next call of a busy guest without a kick, and updates pending fence mirrors. */
            uint64_t until = mime_now_ns() + 50000;
            while (put == get && mime_now_ns() < until) {
                poll_mirrors(c);
#if defined(__x86_64__)
                __builtin_ia32_pause();
#else
                __asm__ volatile("yield");
#endif
                put = __atomic_load_n(&h->put, __ATOMIC_ACQUIRE);
            }
            if (put == get) {
                poll_mirrors(c);
                if (c->mirrors_pending)
                    arm_lazy_mirrors(c);
                __atomic_store_n(&h->host_idle, 1, __ATOMIC_SEQ_CST);
                put = __atomic_load_n(&h->put, __ATOMIC_SEQ_CST);
                if (put == get) {
                    while (!atomic_load_explicit(&c->closing, memory_order_acquire) &&
                           !mime_wake_wait(c->kick, 100) &&
                           __atomic_load_n(&h->put, __ATOMIC_SEQ_CST) == get)
                        ;
                }
                __atomic_store_n(&h->host_idle, 0, __ATOMIC_SEQ_CST);
                continue;
            }
        }
        uint32_t at = (uint32_t)(get % MVK_RING_SIZE);
        if (MVK_RING_SIZE - at < sizeof(MvkCallHeader)) {
            /* too little room for a call at the end of the ring: the guest went on at its start. */
            get += MVK_RING_SIZE - at;
            continue;
        }
        MvkCallHeader header;
        memcpy(&header, c->ring + at, sizeof(header));
        if (header.size < sizeof(header) || (header.size & 7) ||
            (header.op != MVK_OP_NOP && header.size > MVK_MAX_CALL) ||
            header.size > MVK_RING_SIZE - at || get + header.size > put) {
            mime_warn("vulkan: connection %u lost: a call of %u bytes at %u", c->index, header.size, at);
            __atomic_store_n(&h->lost, 1, __ATOMIC_RELEASE);
            mime_vm_raise_irq(c->vm, MIME_IRQ_GPU);
            break;
        }
        bool has_reply = false;
        uint32_t reply_offset = MVK_NO_REPLY;
        if (header.op != MVK_OP_NOP) {
            /* decode directly in-place from the ring (or zero-copy shared block for MVK_OP_INDIRECT). */
            const uint8_t *ring_ptr = c->ring + at;
            const uint8_t *payload_start = ring_ptr + sizeof(header);
            const uint8_t *payload_end = ring_ptr + header.size;
            MvkCall call = {.conn = c, .fn = &c->fn, .header = header};
            if (header.op == MVK_OP_INDIRECT) {
                uint32_t real_op = 0, real_size = 0;
                uint64_t gpa = 0;
                if (header.size != sizeof(header) + 16) {
                    mime_warn("vulkan: connection %u lost: bad indirect size %u", c->index, header.size);
                    __atomic_store_n(&h->lost, 1, __ATOMIC_RELEASE);
                    mime_vm_raise_irq(c->vm, MIME_IRQ_GPU);
                    break;
                }
                memcpy(&real_op, ring_ptr + sizeof(header), 4);
                memcpy(&real_size, ring_ptr + sizeof(header) + 4, 4);
                memcpy(&gpa, ring_ptr + sizeof(header) + 8, 8);
                const uint8_t *jumbo =
                    (real_size >= sizeof(header) && !(real_size & 7) && real_size <= (256u << 20))
                        ? mime_vm_phys_ro(c->vm, gpa, real_size)
                        : nullptr;
                if (!jumbo) {
                    mime_warn("vulkan: connection %u lost: invalid indirect block 0x%llx (%u bytes)", c->index,
                              (unsigned long long)gpa, real_size);
                    __atomic_store_n(&h->lost, 1, __ATOMIC_RELEASE);
                    mime_vm_raise_irq(c->vm, MIME_IRQ_GPU);
                    break;
                }
                call.header.op = real_op;
                call.header.size = real_size;
                payload_start = jumbo + sizeof(header);
                payload_end = jumbo + real_size;
            }
            if (header.reply != MVK_NO_REPLY &&
                (header.reply > MVK_REPLY_SIZE || header.reply_size > MVK_REPLY_SIZE - header.reply ||
                 header.reply_size < 16))
                call.header.reply = MVK_NO_REPLY;
            if (call.header.reply != MVK_NO_REPLY) {
                has_reply = true;
                reply_offset = call.header.reply;
            }
            call.in = (MvkDecoder){payload_start, payload_start, payload_end, 0, c, c->arena, 0, ARENA_SIZE, nullptr};
            run_call(&call);
            trim_arena_tail(c->arena, call.in.arena_used);
            mvk_decoder_reset(&call.in);
            __atomic_store_n(&g_vk_busy, mime_now_ns(), __ATOMIC_RELAXED);
        }
        get += header.size;
        __atomic_store_n(&h->get, get, __ATOMIC_RELEASE);
        __atomic_store_n(&h->done, header.serial, __ATOMIC_RELEASE);
        bool raise_irq = false;
        if (has_reply) {
            uint32_t slot = reply_offset / MVK_REPLY_SLOT_SIZE;
            if (slot < MVK_REPLY_SLOTS) {
                __atomic_store_n(&h->slot_done[slot], header.serial, __ATOMIC_RELEASE);
                __atomic_thread_fence(__ATOMIC_SEQ_CST);
                if (__atomic_load_n(&h->slot_wait_mask, __ATOMIC_SEQ_CST) & (1ull << slot))
                    raise_irq = true;
            }
        }
        uint64_t wait = __atomic_load_n(&h->wait_serial, __ATOMIC_ACQUIRE);
        if (wait && wait <= header.serial)
            raise_irq = true;
        if (raise_irq)
            mime_vm_raise_irq(c->vm, MIME_IRQ_GPU);
    }
    return nullptr;
}

/* ------------------------------------------------------------------ hypercalls. */

/* ------------------------------------------------------------------ the host's own device. */

/*
 * OpenGL channels use a host-owned connection without a guest ring. its instance supports presenter surfaces;
 * the caller creates the required device.
 */
bool mvk_internal_instance(MvkConnection *c, uint32_t api)
{
    if (!load_library(c))
        return false;
    PFN_vkEnumerateInstanceExtensionProperties enumerate =
        (PFN_vkEnumerateInstanceExtensionProperties)c->gipa(nullptr, "vkEnumerateInstanceExtensionProperties");
    uint32_t count = 0;
    enumerate(nullptr, &count, nullptr);
    VkExtensionProperties *list = calloc(count ? count : 1, sizeof(*list));
    enumerate(nullptr, &count, list);
    const char *names[16];
    uint32_t n = 0;
    for (const char *const *x = mvk_wsi_instance_extensions; *x && n < 12; x++)
        if (host_has(list, count, *x))
            names[n++] = *x;
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "mime", 1, "mime", 1, api};
    VkInstanceCreateInfo info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app, 0, nullptr, 0, names};
    info.enabledLayerCount = 0;
    info.ppEnabledLayerNames = nullptr;
    info.enabledExtensionCount = n;
    free(list);
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)c->gipa(nullptr, "vkCreateInstance");
    if (create(&info, nullptr, &c->instance) != VK_SUCCESS)
        return false;
    mvk_load_dispatch(&c->fn, c->gipa, c->instance, nullptr, nullptr);
    mvk_budget_hook(c);
    pthread_rwlock_init(&c->reverse_lock, nullptr);
    pthread_mutex_init(&c->queue_lock, nullptr);
    for (size_t q = 0; q < sizeof(c->queues) / sizeof(c->queues[0]); q++)
        pthread_mutex_init(&c->queues[q].lock, nullptr);
    pthread_mutex_init(&c->live_lock, nullptr);
    return true;
}

/* the device the caller made on the instance, with one queue of family. */
void mvk_internal_device(MvkConnection *c, VkPhysicalDevice physical, VkDevice device, uint32_t family)
{
    c->physical_device = physical;
    c->device = device;
    c->timelines = true;
    c->host_import = true;
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)c->gipa(c->instance, "vkGetDeviceProcAddr");
    mvk_load_dispatch(&c->fn, c->gipa, c->instance, gdpa, device);
    mvk_budget_hook(c);
    VkPhysicalDeviceExternalMemoryHostPropertiesEXT host = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &host};
    c->fn.vkGetPhysicalDeviceProperties2(physical, &props);
    c->import_alignment = host.minImportedHostPointerAlignment ? host.minImportedHostPointerAlignment : 4096;
    VkQueue q = VK_NULL_HANDLE;
    c->fn.vkGetDeviceQueue(device, family, 0, &q);
    c->queues[0].queue = q;
    c->queues[0].family = family;
    c->queues[0].presented = false;
    c->queue_count = 1;
}

uint64_t mime_vk_open(MimeVm *vm, uint64_t pa, uint64_t size, uint64_t *index)
{
    if (size != MVK_CONNECTION_SIZE)
        return MIME_HC_STATUS_INVALID;
    uint8_t *base = mime_vm_phys_rw(vm, pa, (size_t)size);
    if (!base)
        return MIME_HC_STATUS_INVALID;
    MvkConnection *c = calloc(1, sizeof(*c));
    if (!c)
        return MIME_HC_STATUS_NO_MEMORY;
    c->vm = vm;
    c->header = (MvkHeader *)base;
    c->ring = base + MVK_RING_OFFSET;
    c->reply = base + MVK_REPLY_OFFSET;
    c->arena = malloc(ARENA_SIZE);
    c->handle_chunks = calloc(CHUNKS, sizeof(uint64_t *));
    pthread_rwlock_init(&c->reverse_lock, nullptr);
    pthread_mutex_init(&c->job_lock, nullptr);
    pthread_cond_init(&c->job_done, nullptr);
    pthread_mutex_init(&c->watch_lock, nullptr);
    pthread_cond_init(&c->watch_round, nullptr);
    pthread_mutex_init(&c->queue_lock, nullptr);
    for (size_t q = 0; q < sizeof(c->queues) / sizeof(c->queues[0]); q++)
        pthread_mutex_init(&c->queues[q].lock, nullptr);
    pthread_mutex_init(&c->record_lock, nullptr);
    pthread_cond_init(&c->record_done, nullptr);
    pthread_mutex_init(&c->live_lock, nullptr);
    if (!c->arena || !c->handle_chunks) {
        pthread_rwlock_destroy(&c->reverse_lock);
        pthread_mutex_destroy(&c->job_lock);
        pthread_cond_destroy(&c->job_done);
        pthread_mutex_destroy(&c->watch_lock);
        pthread_cond_destroy(&c->watch_round);
        pthread_mutex_destroy(&c->queue_lock);
        for (size_t q = 0; q < sizeof(c->queues) / sizeof(c->queues[0]); q++)
            pthread_mutex_destroy(&c->queues[q].lock);
        pthread_mutex_destroy(&c->record_lock);
        pthread_cond_destroy(&c->record_done);
        pthread_mutex_destroy(&c->live_lock);
        free(c->arena);
        free(c->handle_chunks);
        free(c);
        return MIME_HC_STATUS_NO_MEMORY;
    }
    pthread_mutex_lock(&g_lock);
    uint32_t i = 1;
    while (i < MAX_CONNECTIONS && g_connections[i])
        i++;
    c->kick = i < MAX_CONNECTIONS ? mime_wake_create(vm, i) : nullptr;
    if (!c->kick) {
        pthread_mutex_unlock(&g_lock);
        pthread_rwlock_destroy(&c->reverse_lock);
        pthread_mutex_destroy(&c->job_lock);
        pthread_cond_destroy(&c->job_done);
        pthread_mutex_destroy(&c->watch_lock);
        pthread_cond_destroy(&c->watch_round);
        pthread_mutex_destroy(&c->queue_lock);
        for (size_t q = 0; q < sizeof(c->queues) / sizeof(c->queues[0]); q++)
            pthread_mutex_destroy(&c->queues[q].lock);
        pthread_mutex_destroy(&c->record_lock);
        pthread_cond_destroy(&c->record_done);
        pthread_mutex_destroy(&c->live_lock);
        free(c->arena);
        free(c->handle_chunks);
        free(c);
        return MIME_HC_STATUS_NO_MEMORY;
    }
    c->index = i;
    g_connections[i] = c;
    pthread_mutex_unlock(&g_lock);
    pthread_create(&c->thread, nullptr, connection_main, c);
    *index = i;
    return MIME_HC_STATUS_OK;
}

void mime_vk_kick(uint64_t index)
{
    pthread_mutex_lock(&g_lock);
    MvkConnection *c = index < MAX_CONNECTIONS ? g_connections[index] : nullptr;
    if (c)
        mime_wake_signal(c->kick);
    pthread_mutex_unlock(&g_lock);
}

static pthread_mutex_t g_teardown_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * returns once the calls every guest process posted before it have run and the presents among them are shown or kept.
 * the host runs a connection's calls and its presents after the guest went on, so a read of what a window presented
 * would give the frame before the last one. the window manager of Windows syncs the same way for a capture of the pixels
 * of a window, with DwmSyncCaptureSurfaceBits. a connection that does not catch up in a short while is left alone.
 */
void mime_vk_sync(void)
{
    MvkConnection *list[MAX_CONNECTIONS];
    uint64_t put[MAX_CONNECTIONS];
    uint32_t count = 0;
    pthread_mutex_lock(&g_lock);
    for (uint32_t i = 1; i < MAX_CONNECTIONS; i++) {
        MvkConnection *c = g_connections[i];
        if (!c || !c->header || atomic_load_explicit(&c->closing, memory_order_acquire))
            continue;
        __atomic_add_fetch(&c->syncing, 1, __ATOMIC_ACQ_REL);
        list[count] = c;
        put[count++] = __atomic_load_n(&c->header->put, __ATOMIC_ACQUIRE);
    }
    pthread_mutex_unlock(&g_lock);
    uint64_t until = mime_now_ns() + 500000000;
    for (uint32_t i = 0; i < count; i++) {
        MvkConnection *c = list[i];
        MvkHeader *h = c->header;
        if (__atomic_load_n(&h->get, __ATOMIC_ACQUIRE) < put[i])
            mime_wake_signal(c->kick);
        while (__atomic_load_n(&h->get, __ATOMIC_ACQUIRE) < put[i] &&
               !atomic_load_explicit(&c->closing, memory_order_acquire) &&
               !__atomic_load_n(&h->lost, __ATOMIC_ACQUIRE) && mime_now_ns() < until) {
            struct timespec pause = {0, 100000};
            nanosleep(&pause, nullptr);
        }
        mvk_wsi_drain(c);
        __atomic_sub_fetch(&c->syncing, 1, __ATOMIC_ACQ_REL);
    }
}

void mime_gpu_teardown_enter(void)
{
    pthread_mutex_lock(&g_teardown_lock);
}

void mime_gpu_teardown_leave(void)
{
    pthread_mutex_unlock(&g_teardown_lock);
}

/* returns once the host and the GPU no longer use the connection's memory, as the guest frees it next. */
void mime_vk_close(uint64_t index)
{
    pthread_mutex_lock(&g_lock);
    MvkConnection *c = index < MAX_CONNECTIONS ? g_connections[index] : nullptr;
    if (!c || atomic_exchange_explicit(&c->closing, true, memory_order_acq_rel)) {
        pthread_mutex_unlock(&g_lock);
        return;
    }
    /* keep g_connections[index] reserved until mime_wake_destroy deassigns the KVM ioeventfd datamatch. */
    pthread_mutex_unlock(&g_lock);
    mime_wake_signal(c->kick);
    /* a read of a window that sync waits for the connection is done with it first. */
    while (__atomic_load_n(&c->syncing, __ATOMIC_ACQUIRE)) {
        struct timespec pause = {0, 100000};
        nanosleep(&pause, nullptr);
    }
    pthread_join(c->thread, nullptr);
    drain_records(c);
    drain_jobs(c);
    mvk_wsi_close(c);
    if (c->device)
        stop_watcher(c);
    if (c->device) {
        c->fn.vkDeviceWaitIdle(c->device);
        mvk_video_close(c);
        destroy_leftovers(c);
        mime_gpu_teardown_enter();
        mvk_budget_forget(c->device);
        import_device_forget(c->device);
        c->fn.vkDestroyDevice(c->device, nullptr);
        mime_gpu_teardown_leave();
    }
    aperture_unmap_all(c);
    free(c->aperture_maps);
    free(c->live);
    if (c->host_instance)
        instance_release(c->host_instance);
    if (c->library)
        dlclose(c->library);
    free(c->watches);
    free(c->buffer_pools);
    free(c->set_layouts);
    for (uint32_t i = 0; i < CHUNKS && c->handle_chunks; i++)
        free(c->handle_chunks[i]);
    free(c->handle_chunks);
    free(c->reverse);
    pthread_rwlock_destroy(&c->reverse_lock);
    pthread_mutex_destroy(&c->job_lock);
    pthread_cond_destroy(&c->job_done);
    pthread_mutex_destroy(&c->watch_lock);
    pthread_cond_destroy(&c->watch_round);
    pthread_mutex_destroy(&c->queue_lock);
    for (size_t q = 0; q < sizeof(c->queues) / sizeof(c->queues[0]); q++)
        pthread_mutex_destroy(&c->queues[q].lock);
    pthread_mutex_destroy(&c->record_lock);
    pthread_cond_destroy(&c->record_done);
    pthread_mutex_destroy(&c->live_lock);
    free(c->arena);
    pthread_mutex_lock(&g_lock);
    mime_wake_destroy(c->vm, c->kick);
    if (g_connections[index] == c)
        g_connections[index] = nullptr;
    pthread_mutex_unlock(&g_lock);
    free(c);
}

static void warm_wait(void);

/* ------------------------------------------------------------------ the gpus the machine reports */

#define GPU_LIST_NAME "gpus"
#define GPU_LIST_HEADER "mime gpus 1"

static int gpu_rank(VkPhysicalDeviceType type)
{
    return type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 0 : type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1 : 2;
}

/* dxgi's adapters: no cpu drivers nor ones below vulkan 1.3, discrete ones first, vulkan's order within a kind. */
static uint32_t gpu_list(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, MimeBootGpu *gpus, uint32_t max)
{
    PFN_vkEnumeratePhysicalDevices enumerate =
        (PFN_vkEnumeratePhysicalDevices)gipa(instance, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties properties =
        (PFN_vkGetPhysicalDeviceProperties)gipa(instance, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceMemoryProperties memory =
        (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(instance, "vkGetPhysicalDeviceMemoryProperties");
    VkPhysicalDevice devices[MAX_PHYSICAL_DEVICES];
    uint32_t count = MAX_PHYSICAL_DEVICES, n = 0;
    int ranks[MIME_BOOT_GPUS];
    if (!enumerate || !properties || !memory || enumerate(instance, &count, devices) < 0)
        return 0;
    for (uint32_t i = 0; i < count && n < max; i++) {
        VkPhysicalDeviceProperties p;
        properties(devices[i], &p);
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU || p.apiVersion < VK_API_VERSION_1_3)
            continue;
        MimeBootGpu gpu = {};
        mime_strlcpy(gpu.name, p.deviceName, sizeof(gpu.name));
        gpu.vendor = p.vendorID;
        gpu.device = p.deviceID;
        gpu.driver_version = p.driverVersion;
        gpu.integrated = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
        /* like dxgi's adapters, where an integrated gpu's memory is shared system memory. */
        VkPhysicalDeviceMemoryProperties m;
        memory(devices[i], &m);
        for (uint32_t h = 0; h < m.memoryHeapCount; h++)
            if (m.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                gpu.memory += m.memoryHeaps[h].size;
        if (gpu.integrated)
            gpu.memory = 128ull << 20;
        int rank = gpu_rank(p.deviceType);
        uint32_t at = n++;
        while (at && ranks[at - 1] > rank) {
            gpus[at] = gpus[at - 1];
            ranks[at] = ranks[at - 1];
            at--;
        }
        gpus[at] = gpu;
        ranks[at] = rank;
    }
    return n;
}

static void gpu_list_path(const MimePaths *paths, char *out, size_t size)
{
    snprintf(out, size, "%s/%s", paths ? paths->cache : "", GPU_LIST_NAME);
}

static void gpu_list_save(const MimePaths *paths, const MimeBootGpu *gpus, uint32_t count)
{
    char path[MIME_PATH_MAX], part[MIME_PATH_MAX + 16];
    gpu_list_path(paths, path, sizeof(path));
    snprintf(part, sizeof(part), "%s.%d", path, (int)getpid());
    FILE *f = fopen(part, "w");
    if (!f)
        return;
    fprintf(f, "%s\n", GPU_LIST_HEADER);
    for (uint32_t i = 0; i < count; i++)
        fprintf(f, "%x %x %x %u %llu %s\n", gpus[i].vendor, gpus[i].device, gpus[i].driver_version,
                gpus[i].integrated, (unsigned long long)gpus[i].memory, gpus[i].name);
    if (fclose(f) != 0 || rename(part, path) != 0)
        unlink(part);
}

static bool gpu_list_load(const MimePaths *paths, MimeBootGpu *gpus, uint32_t max, uint32_t *count)
{
    char path[MIME_PATH_MAX], line[512];
    gpu_list_path(paths, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    bool valid = fgets(line, sizeof(line), f) && !strncmp(line, GPU_LIST_HEADER, strlen(GPU_LIST_HEADER));
    *count = 0;
    while (valid && *count < max && fgets(line, sizeof(line), f)) {
        MimeBootGpu gpu = {};
        unsigned long long memory;
        int name_at = 0;
        if (sscanf(line, "%x %x %x %u %llu %n", &gpu.vendor, &gpu.device, &gpu.driver_version, &gpu.integrated,
                   &memory, &name_at) < 5 || !name_at)
            continue;
        line[strcspn(line, "\n")] = 0;
        mime_strlcpy(gpu.name, line + name_at, sizeof(gpu.name));
        gpu.memory = memory;
        gpus[(*count)++] = gpu;
    }
    fclose(f);
    return valid;
}

/*
 * the gpus as the last start found them, kept so a boot does not wait for the driver; the warm up refreshes the list
 * for the next one. only the first start asks vulkan before the guest boots, and a start after one that found no gpu:
 * a driver that failed once, as between an update of its libraries and the reboot, would cost one more boot without it.
 */
uint32_t mime_vk_gpus(const MimePaths *paths, MimeBootGpu *gpus, uint32_t max)
{
    uint32_t count = 0;
    if (gpu_list_load(paths, gpus, max, &count) && count)
        return count;
    count = 0;
    MvkConnection probe = {};
    if (!load_library(&probe))
        return 0;
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)probe.gipa(nullptr, "vkCreateInstance");
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "mime", 1, "mime", 1, VK_API_VERSION_1_1};
    VkInstanceCreateInfo info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app};
    VkInstance instance;
    if (!create || create(&info, nullptr, &instance) != VK_SUCCESS)
        return 0;
    count = gpu_list(probe.gipa, instance, gpus, max);
    PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)probe.gipa(instance, "vkDestroyInstance");
    if (destroy)
        destroy(instance, nullptr);
    gpu_list_save(paths, gpus, count);
    return count;
}

void mime_vk_close_all(void)
{
    warm_wait();
    /* save requests even if shutdown precedes the background write. */
    learned_save();
    for (uint64_t i = 0; i < MAX_CONNECTIONS; i++)
        mime_vk_close(i);
    mvk_share_free_all();
    pool_release();
}

/*
 * load the Vulkan loader and driver during boot, taking 120 ms, then query importable memory through a
 * temporary device, taking 70 ms. retain an instance so closing the last guest connection does not unload the
 * driver.
 */
static void *warm_run(void)
{
    MvkConnection warm = {};
    if (!mvk_internal_instance(&warm, VK_API_VERSION_1_1))
        return nullptr;
    VkPhysicalDevice devices[MAX_PHYSICAL_DEVICES];
    uint32_t count = MAX_PHYSICAL_DEVICES;
    if (warm.fn.vkEnumeratePhysicalDevices(warm.instance, &count, devices) >= 0)
        for (uint32_t i = 0; i < count; i++)
            importable_types(&warm, devices[i]);
    MimeBootGpu gpus[MIME_BOOT_GPUS];
    gpu_list_save(mime_daemon_paths(), gpus, gpu_list(warm.gipa, warm.instance, gpus, MIME_BOOT_GPUS));
    /* retain the instance to keep the driver loaded. */
    /* prepare the last run's device after driver loading and replenish it after use. */
    learned_load();
    maker_request(0, false);
    for (;;) {
        pthread_mutex_lock(&g_maker_lock);
        /* a minute at most without a request, to give back the devices nobody took. */
        uint64_t idle_until = realtime_ns() + 60000000000ull;
        while (!g_maker_stop && !g_maker_at && realtime_ns() < idle_until) {
            struct timespec until = {(time_t)(idle_until / 1000000000ull), (long)(idle_until % 1000000000ull)};
            pthread_cond_timedwait(&g_maker_wake, &g_maker_lock, &until);
        }
        while (!g_maker_stop && g_maker_at > realtime_ns()) {
            struct timespec until = {(time_t)(g_maker_at / 1000000000ull), (long)(g_maker_at % 1000000000ull)};
            pthread_cond_timedwait(&g_maker_wake, &g_maker_lock, &until);
        }
        bool stop = g_maker_stop, fill = g_maker_at != 0, quiet = g_maker_quiet;
        g_maker_at = 0;
        pthread_mutex_unlock(&g_maker_lock);
        if (stop)
            break;
        if (fill) {
            learned_save();
            if (quiet && mime_now_ns() - __atomic_load_n(&g_vk_busy, __ATOMIC_RELAXED) < QUIET_NS) {
                /* the guest is calling the driver: asked again in a second. */
                maker_request(1000000000ull, true);
            } else {
                pthread_mutex_lock(&g_maker_lock);
                g_maker_quiet = false;
                pthread_mutex_unlock(&g_maker_lock);
                spare_fill(quiet);
                /* a second device is for the next program, and made when no program is starting. */
                if (!quiet)
                    maker_request(REFILL_DELAY_NS, true);
            }
        }
        spare_expire();
    }
    return nullptr;
}

static pthread_t g_warm_thread;
static bool g_warm_started;
/* the warm up thread ended, for a join with a time limit. */
static pthread_mutex_t g_warm_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_warm_ended_cond = PTHREAD_COND_INITIALIZER;
static bool g_warm_ended;

static void *warm_main(void *arg)
{
    mime_set_thread_name("mime-vk-warm");
#ifdef __linux__
    (void)setpriority(PRIO_PROCESS, 0, 0);
#endif
    warm_run();
    pthread_mutex_lock(&g_warm_lock);
    g_warm_ended = true;
    pthread_cond_broadcast(&g_warm_ended_cond);
    pthread_mutex_unlock(&g_warm_lock);
    return nullptr;
}

void mime_vk_warm_up(void)
{
    g_warm_started = pthread_create(&g_warm_thread, nullptr, warm_main, nullptr) == 0;
}

/*
 * shutdown may begin while the warmup thread is inside the driver. join it before closing anything, since
 * exiting during driver work can crash its destructors.
 */
static void warm_wait(void)
{
    if (!g_warm_started)
        return;
    g_warm_started = false;
    pthread_mutex_lock(&g_maker_lock);
    g_maker_stop = true;
    pthread_cond_signal(&g_maker_wake);
    pthread_mutex_unlock(&g_maker_lock);
    /* a driver that hangs must not hang the machine's end. */
    struct timespec limit;
    clock_gettime(CLOCK_REALTIME, &limit);
    limit.tv_sec += 3;
    pthread_mutex_lock(&g_warm_lock);
    while (!g_warm_ended && pthread_cond_timedwait(&g_warm_ended_cond, &g_warm_lock, &limit) == 0) {
    }
    bool ended = g_warm_ended;
    pthread_mutex_unlock(&g_warm_lock);
    if (ended) {
        pthread_join(g_warm_thread, nullptr);
    } else {
        pthread_detach(g_warm_thread);
        mime_warn("vulkan: the warm up of the driver did not end in time");
    }
}
