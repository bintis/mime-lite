/*
 * maps host files into the guest through MIME_HC_FS_MAP. mappings are read-only unless both the handle and
 * request allow shared writes, which remain coherent with the host page cache. reserve the window range once
 * and add large memory slots. map files over the reservation, then replace removed mappings with empty
 * memory. only touched pages are read; files are cached once. this avoids per-window memory slot changes,
 * which wait for all vCPUs and cost 1 to 2 ms.
 *
 * when a host file shrinks, touching removed pages causes SIGBUS or stalls a guest processor inside KVM_RUN.
 * inotify reports lost pages to the guest, which removes its mappings so programs get a Windows in-page
 * error. replace pages with zeros after acknowledgment or timeout to release stalled processors. a host
 * thread receiving SIGBUS replaces the page in its signal handler.
 */
#include "../vmm/vmm.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

bool mime_kvm_prefault(MimeVm *vm, uint64_t gpa, uint64_t size);
bool mime_kvm_prefault_vcpu(MimeVcpu *vcpu, uint64_t gpa, uint64_t size);
bool mime_kvm_set_slot(MimeVm *vm, uint32_t slot, uint64_t ipa, uint64_t size, void *host, bool readonly);

/* ------------------------------------------------------------------ files the host shortens. */

#define LOST_QUEUE 64
#define LOST_WAIT_MS 100 /* how long the guest has to take its mappings away before the pages are replaced. */
#define BUS_RING 256
#define WINDOW_PAGE ((uint64_t)MIME_PAGE_SIZE)

static struct {
    pthread_mutex_t lock;
    pthread_cond_t acked;
    struct {
        uint64_t serial, ipa, size, id;
    } queue[LOST_QUEUE];
    uint32_t head, tail;
    uint64_t next_serial, acked_serial;
    MimeVm *vm;
    int inotify, wake;
    bool started;
    uint8_t *base; /* the window range in this process, for the signal handler. */
    uint32_t bus_lock;
    uint32_t bus_tail;
    uint64_t bus_page[BUS_RING]; /* offsets of faulted pages in the range, plus one. */
    uint32_t bus_head;
} g_lost = {.lock = PTHREAD_MUTEX_INITIALIZER, .acked = PTHREAD_COND_INITIALIZER, .inotify = -1, .wake = -1};

#define WINDOW_LOCK_OF(vm) (&(vm)->window_lock)

/* finds the window covering ipa in sorted vm->windows; window_lock held. */
static MimeFileWindow *find_window_containing(MimeVm *vm, uint64_t ipa, uint32_t *index_out)
{
    uint32_t lo = 0, hi = vm->window_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (vm->windows[mid].ipa <= ipa)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == 0)
        return nullptr;
    uint32_t idx = lo - 1;
    MimeFileWindow *w = &vm->windows[idx];
    if (ipa >= w->ipa && ipa < w->ipa + w->size) {
        if (index_out)
            *index_out = idx;
        return w;
    }
    return nullptr;
}

/* replaces lost pages with writable zeros if the window still matches the notification. */
static void give_up(MimeVm *vm, uint64_t id, uint64_t ipa, uint64_t size)
{
    pthread_mutex_lock(WINDOW_LOCK_OF(vm));
    MimeFileWindow *w = find_window_containing(vm, ipa, nullptr);
    if (w && w->id == id && ipa + size <= w->ipa + w->size) {
        mmap(vm->window_host + (ipa - MIME_WINDOW_BASE), size, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
    }
    pthread_mutex_unlock(WINDOW_LOCK_OF(vm));
}

/* reports lost pages, waits for acknowledgment or timeout, then replaces them. */
static void publish_lost(MimeVm *vm, uint64_t id, uint64_t ipa, uint64_t size)
{
    pthread_mutex_lock(&g_lost.lock);
    if (g_lost.tail - g_lost.head == LOST_QUEUE)
        g_lost.head++; /* the oldest notification timed out; its turn below will replace the pages. */
    uint64_t serial = ++g_lost.next_serial;
    uint32_t at = g_lost.tail++ % LOST_QUEUE;
    g_lost.queue[at].serial = serial;
    g_lost.queue[at].ipa = ipa;
    g_lost.queue[at].size = size;
    g_lost.queue[at].id = id;
    pthread_mutex_unlock(&g_lost.lock);
    mime_warn("a host program shortened a file the guest maps: 0x%llx bytes at window address 0x%llx are gone",
              (unsigned long long)size, (unsigned long long)ipa);
    mime_vm_raise_irq(vm, MIME_IRQ_WINDOW);
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += LOST_WAIT_MS * 1000000l;
    until.tv_sec += until.tv_nsec / 1000000000l;
    until.tv_nsec %= 1000000000l;
    pthread_mutex_lock(&g_lost.lock);
    while (g_lost.acked_serial < serial && pthread_cond_timedwait(&g_lost.acked, &g_lost.lock, &until) == 0)
        ;
    pthread_mutex_unlock(&g_lost.lock);
    give_up(vm, id, ipa, size);
}

/* discard pending notifications for a removed window before its addresses are reused. */
static void cancel_lost(uint64_t id)
{
    pthread_mutex_lock(&g_lost.lock);
    for (uint32_t i = g_lost.head; i != g_lost.tail; i++)
        if (g_lost.queue[i % LOST_QUEUE].id == id)
            g_lost.queue[i % LOST_QUEUE].size = 0;
    pthread_mutex_unlock(&g_lost.lock);
}

/* the guest asks for the next range and says which one it dealt with. */
uint64_t mime_window_lost(MimeVm *vm, uint64_t pa)
{
    MimeWindowLost *io = mime_vm_phys_rw(vm, pa, sizeof(*io));
    if (!io)
        return MIME_HC_STATUS_INVALID;
    pthread_mutex_lock(&g_lost.lock);
    if (io->acked > g_lost.acked_serial) {
        g_lost.acked_serial = io->acked;
        pthread_cond_broadcast(&g_lost.acked);
    }
    while (g_lost.head != g_lost.tail && (g_lost.queue[g_lost.head % LOST_QUEUE].serial <= g_lost.acked_serial ||
                                          !g_lost.queue[g_lost.head % LOST_QUEUE].size))
        g_lost.head++;
    io->serial = io->ipa = io->size = 0;
    if (g_lost.head != g_lost.tail) {
        io->serial = g_lost.queue[g_lost.head % LOST_QUEUE].serial;
        io->ipa = g_lost.queue[g_lost.head % LOST_QUEUE].ipa;
        io->size = g_lost.queue[g_lost.head % LOST_QUEUE].size;
    }
    pthread_mutex_unlock(&g_lost.lock);
    return MIME_HC_STATUS_OK;
}

/* checks sizes of files named by the event, or all files if none are named. */
static void check_windows(MimeVm *vm, const int *watches, int count)
{
    for (;;) {
        uint64_t ipa = 0, size = 0, id = 0;
        pthread_mutex_lock(WINDOW_LOCK_OF(vm));
        for (uint32_t i = 0; i < vm->window_count && !size; i++) {
            MimeFileWindow *w = &vm->windows[i];
            bool wanted = count == 0;
            for (int j = 0; j < count && !wanted; j++)
                wanted = watches[j] == w->watch;
            struct stat st;
            if (!wanted || w->fd < 0 || fstat(w->fd, &st) != 0)
                continue;
            uint64_t end = MIME_ALIGN_UP((uint64_t)st.st_size, WINDOW_PAGE);
            if (end < w->lost_from) {
                ipa = w->ipa + end;
                size = w->lost_from - end;
                id = w->id;
                w->lost_from = end;
            }
        }
        pthread_mutex_unlock(WINDOW_LOCK_OF(vm));
        if (!size)
            return;
        publish_lost(vm, id, ipa, size);
    }
}

static void *lost_main(void *arg)
{
    MimeVm *vm = arg;
    mime_set_thread_name("mime-fs-lost");
    struct pollfd fds[2] = {{.fd = g_lost.inotify, .events = POLLIN}, {.fd = g_lost.wake, .events = POLLIN}};
    for (;;) {
        if (poll(fds, 2, -1) < 0 && errno != EINTR)
            continue;
        if (fds[1].revents & POLLIN) {
            uint64_t count;
            if (read(g_lost.wake, &count, sizeof(count)) < 0 && errno != EAGAIN)
                continue;
            struct {
                uint64_t id, ipa;
            } notify[BUS_RING];
            uint32_t notify_count = 0;
            for (;;) {
                uint32_t head = __atomic_load_n(&g_lost.bus_head, __ATOMIC_RELAXED);
                uint32_t tail = __atomic_load_n(&g_lost.bus_tail, __ATOMIC_ACQUIRE);
                if (head == tail)
                    break;
                uint32_t slot = head % BUS_RING;
                uint64_t page = __atomic_load_n(&g_lost.bus_page[slot], __ATOMIC_RELAXED);
                __atomic_store_n(&g_lost.bus_page[slot], 0, __ATOMIC_RELAXED);
                uint64_t ipa = page ? MIME_WINDOW_BASE + (page - 1) : 0;
                uint64_t id = 0;
                if (page) {
                    pthread_mutex_lock(WINDOW_LOCK_OF(vm));
                    MimeFileWindow *w = find_window_containing(vm, ipa, nullptr);
                    if (w)
                        id = w->id;
                    pthread_mutex_unlock(WINDOW_LOCK_OF(vm));
                }
                __atomic_store_n(&g_lost.bus_head, head + 1, __ATOMIC_RELEASE);
                if (id && notify_count < BUS_RING)
                    notify[notify_count++] = (typeof(notify[0])){id, ipa};
            }
            for (uint32_t i = 0; i < notify_count; i++)
                publish_lost(vm, notify[i].id, notify[i].ipa, WINDOW_PAGE);
        }
        if (fds[0].revents & POLLIN) {
            char buffer[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
            ssize_t n = read(g_lost.inotify, buffer, sizeof(buffer));
            int watches[32], count = 0;
            bool everything = false;
            for (ssize_t at = 0; at < n;) {
                const struct inotify_event *e = (const struct inotify_event *)(buffer + at);
                at += (ssize_t)(sizeof(*e) + e->len);
                if (e->wd < 0) {
                    everything = true;
                    continue;
                }
                bool known = false;
                for (int j = 0; j < count; j++)
                    known |= watches[j] == e->wd;
                if (known)
                    continue;
                if (count == 32)
                    everything = true;
                else
                    watches[count++] = e->wd;
            }
            if (n > 0)
                check_windows(vm, watches, everything ? 0 : count);
        }
    }
    return nullptr;
}

static void start_watching(MimeVm *vm)
{
    if (__atomic_load_n(&g_lost.started, __ATOMIC_ACQUIRE))
        return;
    g_lost.vm = vm;
    int inotify_fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    int wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (inotify_fd < 0 || wake_fd < 0) {
        if (inotify_fd >= 0)
            close(inotify_fd);
        if (wake_fd >= 0)
            close(wake_fd);
        mime_warn("cannot watch the files of windows: %s", strerror(errno));
        return;
    }
    g_lost.inotify = inotify_fd;
    g_lost.wake = wake_fd;
    pthread_t thread;
    if (pthread_create(&thread, nullptr, lost_main, vm) != 0) {
        close(inotify_fd);
        close(wake_fd);
        g_lost.inotify = -1;
        g_lost.wake = -1;
        return;
    }
    pthread_detach(thread);
    __atomic_store_n(&g_lost.started, true, __ATOMIC_RELEASE);
}

/*
 * lock-free async-signal-safe SIGBUS recovery: directly swaps the faulted window page with an anonymous zero
 * page via raw mmap(MAP_FIXED) in ~1 us (never blocking on window_lock, eliminating self-deadlock when the
 * faulting thread holds window_lock), then notifies lost_main asynchronously via eventfd.
 */
bool mime_window_bus_fault(void *address)
{
    int saved_errno = errno;
    uint8_t *base = __atomic_load_n(&g_lost.base, __ATOMIC_ACQUIRE);
    if (!base || (uint8_t *)address < base || (uint8_t *)address >= base + MIME_WINDOW_SIZE) {
        errno = saved_errno;
        return false;
    }
    uint64_t offset = (uint64_t)((uint8_t *)address - base) & ~(uint64_t)(WINDOW_PAGE - 1);
    if (mmap(base + offset, WINDOW_PAGE, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == MAP_FAILED) {
        errno = saved_errno;
        return false;
    }
    if (__atomic_load_n(&g_lost.started, __ATOMIC_ACQUIRE) && g_lost.wake >= 0 &&
        !__atomic_exchange_n(&g_lost.bus_lock, 1u, __ATOMIC_ACQUIRE)) {
        uint32_t tail = __atomic_load_n(&g_lost.bus_tail, __ATOMIC_RELAXED);
        uint32_t head = __atomic_load_n(&g_lost.bus_head, __ATOMIC_ACQUIRE);
        if (tail - head < BUS_RING) {
            __atomic_store_n(&g_lost.bus_page[tail % BUS_RING], offset + 1, __ATOMIC_RELAXED);
            __atomic_store_n(&g_lost.bus_tail, tail + 1, __ATOMIC_RELEASE);
            uint64_t one = 1;
            ssize_t w = write(g_lost.wake, &one, sizeof(one));
            (void)w;
        }
        __atomic_store_n(&g_lost.bus_lock, 0u, __ATOMIC_RELEASE);
    }
    errno = saved_errno;
    return true;
}

/* pre-registers the entire 256 GiB window VA reservation as a single KVM memslot once at VM init. */
bool mime_window_init(MimeVm *vm)
{
    if (vm->window_host)
        return true;
    void *host = mmap(nullptr, MIME_WINDOW_SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (host == MAP_FAILED)
        return false;
    madvise(host, MIME_WINDOW_SIZE, MADV_DONTDUMP);
    if (!mime_kvm_set_slot(vm, MIME_KVM_SLOT_WINDOW, MIME_WINDOW_BASE, MIME_WINDOW_SIZE, host, false)) {
        munmap(host, MIME_WINDOW_SIZE);
        return false;
    }
    vm->window_host = host;
    __atomic_store_n(&g_lost.base, host, __ATOMIC_RELEASE);
    return true;
}

static void clear(MimeVm *vm, uint64_t ipa, uint64_t size)
{
    mmap(vm->window_host + (ipa - MIME_WINDOW_BASE), size, PROT_NONE,
         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0);
}

/* places a file at the first free window address, first fit. */
uint64_t mime_window_map(MimeVm *vm, int file, bool writable, uint64_t *ipa_out)
{
    struct stat st;
    if (fstat(file, &st) != 0 || st.st_size <= 0)
        return MIME_HC_STATUS_INVALID;
    if (vm->window_count == MIME_VMM_MAX_WINDOWS || !mime_window_init(vm))
        return MIME_HC_STATUS_NO_MEMORY;
    /* whole pages: the bytes of the last one past the end of the file read as zeros. */
    uint64_t size = MIME_ALIGN_UP((uint64_t)st.st_size, (uint64_t)MIME_PAGE_SIZE);
    if (size == 0 || size > MIME_WINDOW_SIZE)
        return MIME_HC_STATUS_NO_MEMORY;
    uint64_t ipa = MIME_WINDOW_BASE;
    uint32_t at = 0;
    for (; at < vm->window_count; at++) {
        if (ipa <= vm->windows[at].ipa && vm->windows[at].ipa - ipa >= size)
            break;
        ipa = vm->windows[at].ipa + MIME_ALIGN_UP(vm->windows[at].size, (uint64_t)MIME_WINDOW_ALIGN);
    }
    if (ipa < MIME_WINDOW_BASE || ipa > MIME_WINDOW_BASE + MIME_WINDOW_SIZE ||
        size > MIME_WINDOW_BASE + MIME_WINDOW_SIZE - ipa)
        return MIME_HC_STATUS_NO_MEMORY;
    void *host = mmap(vm->window_host + (ipa - MIME_WINDOW_BASE), size, writable ? PROT_READ | PROT_WRITE : PROT_READ,
                      MAP_SHARED | MAP_FIXED, file, 0);
    if (host == MAP_FAILED)
        return errno == ENOMEM ? MIME_HC_STATUS_NO_MEMORY : errno == EACCES ? MIME_HC_STATUS_ACCESS_DENIED : MIME_HC_STATUS_IO_ERROR;
    memmove(&vm->windows[at + 1], &vm->windows[at], (vm->window_count - at) * sizeof(MimeFileWindow));
    static uint64_t next_id;
    vm->windows[at] = (MimeFileWindow){.ipa = ipa, .size = size, .id = ++next_id, .fd = -1, .watch = -1, .lost_from = size, .writable = writable};
    start_watching(vm);
    bool skip_watch = false;
    if (!writable && vm->paths && vm->paths->cache[0]) {
        char fd_link[64], target[MIME_PATH_MAX];
        snprintf(fd_link, sizeof(fd_link), "/proc/self/fd/%d", file);
        ssize_t n = readlink(fd_link, target, sizeof(target) - 1);
        if (n > 0) {
            target[n] = '\0';
            size_t clen = strlen(vm->paths->cache);
            if (strncmp(target, vm->paths->cache, clen) == 0 && (target[clen] == '/' || target[clen] == '\0'))
                skip_watch = true;
        }
    }
    if (!skip_watch && __atomic_load_n(&g_lost.started, __ATOMIC_ACQUIRE)) {
        /* the pages of a file that is shortened must not be touched unannounced, so it is watched from now on. */
        int fd = dup(file);
        if (fd >= 0) {
            char name[64];
            snprintf(name, sizeof(name), "/proc/self/fd/%d", fd);
            int watch = inotify_add_watch(g_lost.inotify, name, IN_MODIFY);
            vm->windows[at].fd = fd;
            vm->windows[at].watch = watch;
        }
    }
    vm->window_count++;
    *ipa_out = ipa;
    return MIME_HC_STATUS_OK;
}

static void unmap_at(MimeVm *vm, uint32_t at)
{
    MimeFileWindow *w = &vm->windows[at];
    cancel_lost(w->id);
    clear(vm, w->ipa, w->size);
    if (w->fd >= 0) {
        bool shared = false;
        for (uint32_t i = 0; i < vm->window_count; i++)
            shared |= i != at && vm->windows[i].watch == w->watch;
        if (!shared && w->watch >= 0)
            inotify_rm_watch(g_lost.inotify, w->watch);
        close(w->fd);
    }
    memmove(w, w + 1, (vm->window_count - at - 1) * sizeof(MimeFileWindow));
    vm->window_count--;
}

uint64_t mime_window_unmap(MimeVm *vm, uint64_t ipa)
{
    uint32_t idx;
    MimeFileWindow *w = find_window_containing(vm, ipa, &idx);
    if (w && w->ipa == ipa) {
        unmap_at(vm, idx);
        return MIME_HC_STATUS_OK;
    }
    return MIME_HC_STATUS_INVALID;
}

void mime_window_unmap_all(MimeVm *vm)
{
    while (vm->window_count)
        unmap_at(vm, vm->window_count - 1);
}

/*
 * KVM normally maps file pages into guest tables on first read, one exit per page. a worker prefetches
 * requested windows in arrival order.
 */
#define WARM_QUEUE 64
static struct {
    MimeVm *vm;
    uint64_t ipa, size;
} g_warm[WARM_QUEUE];
static uint32_t g_warm_head, g_warm_tail;
static pthread_mutex_t g_warm_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_warm_cond = PTHREAD_COND_INITIALIZER;
static bool g_warm_thread;

static void *warm_main(void *arg)
{
    mime_set_thread_name("mime-fs-warm");
    pthread_mutex_lock(&g_warm_lock);
    for (;;) {
        while (g_warm_head == g_warm_tail)
            pthread_cond_wait(&g_warm_cond, &g_warm_lock);
        uint32_t at = g_warm_head++ % WARM_QUEUE;
        MimeVm *vm = g_warm[at].vm;
        uint64_t ipa = g_warm[at].ipa, size = g_warm[at].size;
        pthread_mutex_unlock(&g_warm_lock);
        mime_kvm_prefault(vm, ipa, size);
        pthread_mutex_lock(&g_warm_lock);
    }
    return nullptr;
}

/* queues window prefetch; a full queue leaves the window to fault normally. */
void mime_window_warm(MimeVm *vm, uint64_t ipa)
{
    MimeFileWindow *w = find_window_containing(vm, ipa, nullptr);
    uint64_t size = (w && w->ipa == ipa) ? w->size : 0;
    if (!size)
        return;
    pthread_mutex_lock(&g_warm_lock);
    if (g_warm_tail - g_warm_head < WARM_QUEUE) {
        g_warm[g_warm_tail++ % WARM_QUEUE] = (typeof(g_warm[0])){vm, ipa, size};
        if (!g_warm_thread) {
            pthread_t thread;
            g_warm_thread = pthread_create(&thread, nullptr, warm_main, nullptr) == 0;
            if (g_warm_thread)
                pthread_detach(thread);
        }
        pthread_cond_signal(&g_warm_cond);
    }
    pthread_mutex_unlock(&g_warm_lock);
}

/*
 * a read copies from the window one first-touched page per exit, 3 to 4 microseconds each, and a page the host
 * has not cached costs a synchronous file read per readahead window. starting the reads of the whole range at
 * once and mapping it in one ioctl on the reading processor takes the exits away from the copy.
 */
uint64_t mime_window_fill(MimeVcpu *vcpu, uint64_t ipa, uint64_t size)
{
    MimeVm *vm = vcpu->vm;
    pthread_mutex_lock(WINDOW_LOCK_OF(vm));
    MimeFileWindow *w = find_window_containing(vm, ipa, nullptr);
    uint64_t end = 0;
    if (w)
        end = size > w->ipa + w->size - ipa ? w->ipa + w->size : ipa + size;
    pthread_mutex_unlock(WINDOW_LOCK_OF(vm));
    if (!w)
        return MIME_HC_STATUS_INVALID;
    uint64_t begin = MIME_ALIGN_DOWN(ipa, WINDOW_PAGE);
    end = MIME_ALIGN_UP(end, WINDOW_PAGE);
    /* the guest's open reference keeps the window; a racing unmap leaves empty memory that the ioctl refuses. */
    (void)madvise(vm->window_host + (begin - MIME_WINDOW_BASE), end - begin, MADV_WILLNEED);
    mime_kvm_prefault_vcpu(vcpu, begin, end - begin);
    return MIME_HC_STATUS_OK;
}

/* KVM maps windows at creation, so window faults need no lazy fill. */
bool mime_fs_lazy_fault(MimeVm *vm, uint64_t ipa)
{
    return false;
}
