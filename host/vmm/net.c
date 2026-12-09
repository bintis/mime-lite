/*
 * nonblocking host sockets for the guest. MIME_HC_NET_POLL checks readiness and arms watches; a kqueue or
 * epoll thread queues ready sockets and raises MIME_IRQ_NET. DNS lookups run on separate threads so slow
 * resolvers never stall vCPUs.
 */
#ifdef __APPLE__
/* the IPv6 receive options of RFC 3542. */
#define __APPLE_USE_RFC_3542
#endif
#include "vmm.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#ifdef __APPLE__
#include <net/if_dl.h>
#include <sys/event.h>
#else
#include <linux/errqueue.h>
#include <linux/if_packet.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#endif
#include <netdb.h>
#include <netinet/icmp6.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define NET_SLOTS 4096
#define NET_SLOT_MASK (NET_SLOTS - 1)
#define NET_RING 8192
#define NET_MAX_POLL 1024
#define NET_MAX_ANSWERS 64
#define NET_NEG_CACHE 32
#define NET_NEG_TTL_NS (60LL * 1000000000LL)

/* Windows socket constants used by the guest. */
#define WIN_AF_INET 2
#define WIN_AF_INET6 23
#define WIN_SOCK_STREAM 1
#define WIN_SOCK_DGRAM 2
#define WIN_MSG_OOB 1
#define WIN_MSG_PEEK 2
#define WIN_MSG_DONTROUTE 4

typedef struct NetSocket {
    _Atomic uint32_t refs;
    pthread_mutex_t lock; /* serializes epoll_ctl and recv_info option updates on this socket. */
    int fd;               /* valid for the lifetime of refs > 0; closed when refs reaches 0. */
    uint32_t id;          /* (gen << 12) | slot */
    bool stream;
    _Atomic bool listening;
    bool queued; /* in g_ring; guarded by g_table_lock. */
    _Atomic bool remote;  /* connected, or connecting, to another host than this one. */
    _Atomic bool severed; /* a remote connection aborted when the machine went offline. */
    _Atomic bool closed;  /* detached from g_slots by close/close_all. */
    bool epoll_added;     /* Linux: registered in g_kq; guarded by lock. */
    _Atomic uint16_t armed; /* Linux: EPOLLONESHOT event mask currently armed until watch fires. */
    bool echo;            /* an icmp echo of MIME_HC_NET_ECHO. */
    uint16_t echo_id, echo_sequence;
    _Atomic uint8_t recv_info; /* the MIME_NET_OPT_RECV_* asked, a bit each from the first. */
} NetSocket;

typedef struct NetSlot {
    NetSocket *sock;
    uint32_t gen;
} NetSlot;

typedef struct NetResolve {
    struct NetResolve *next;
    uint32_t id;
    int family;
    uint64_t neg_gen;
    bool done;
    int32_t error;
    uint32_t count;
    MimeNetAddr addrs[NET_MAX_ANSWERS];
    char name[256];
} NetResolve;

typedef struct NetNegEntry {
    char name[256];
    int family;
    int64_t expires_ns;
} NetNegEntry;

/* lightweight metadata lock: ONLY guards g_slots, g_ring, g_resolves, and watch startup/teardown; never held across syscalls. */
static pthread_mutex_t g_table_lock = PTHREAD_MUTEX_INITIALIZER;

#ifdef __linux__
typedef struct NetBind {
    struct NetBind *next;
    uint32_t id;
    uint64_t sock_id;
    int fd;
    bool stream;
    bool done;
    int32_t error;
    uint32_t pid;
    struct sockaddr_storage ss;
    socklen_t sl;
    char process[256];
} NetBind;
#endif

/* guards g_binds and the completion state of each NetBind; never held across syscalls. */
static pthread_mutex_t g_bind_lock = PTHREAD_MUTEX_INITIALIZER;
static MimeVm *g_vm;
static _Atomic bool g_started;
static int g_kq = -1; /* the kqueue, or the epoll instance on Linux. */
#ifndef __APPLE__
static int g_stop_fd = -1;
#define STOP_WATCH UINT64_MAX
#endif
static pthread_t g_thread;
static NetSlot g_slots[NET_SLOTS];
static uint32_t g_next_slot;
static uint32_t g_ring[NET_RING];
static uint32_t g_ring_head, g_ring_tail;
static NetResolve *g_resolves;
static uint32_t g_next_resolve;
#ifdef __linux__
static NetBind *g_binds;
static uint32_t g_next_bind;
#endif
static _Atomic bool g_offline;
static NetNegEntry g_neg_cache[NET_NEG_CACHE];
static uint32_t g_neg_next;
static uint64_t g_neg_gen;

static int32_t wsa_error(int e)
{
    switch (e) {
    case EWOULDBLOCK:
    case EINPROGRESS:
        return 10035; /* WSAEWOULDBLOCK */
    case EALREADY:
        return 10037;
    case ENOTSOCK:
    case EBADF:
        return 10038;
    case EDESTADDRREQ:
        return 10039;
    case EMSGSIZE:
        return 10040;
    case EPROTOTYPE:
        return 10041;
    case ENOPROTOOPT:
        return 10042;
    case EPROTONOSUPPORT:
        return 10043;
    case ESOCKTNOSUPPORT:
        return 10044;
    case EOPNOTSUPP:
        return 10045;
    case EPFNOSUPPORT:
        return 10046;
    case EAFNOSUPPORT:
        return 10047;
    case EADDRINUSE:
        return 10048;
    case EADDRNOTAVAIL:
        return 10049;
    case ENETDOWN:
        return 10050;
    case ENETUNREACH:
        return 10051;
    case ENETRESET:
        return 10052;
    case ECONNABORTED:
        return 10053;
    case ECONNRESET:
    case EPIPE:
        return 10054;
    case ENOBUFS:
    case ENOMEM:
        return 10055;
    case EISCONN:
        return 10056;
    case ENOTCONN:
        return 10057;
    case ESHUTDOWN:
        return 10058;
    case ETIMEDOUT:
        return 10060;
    case ECONNREFUSED:
        return 10061;
    case EHOSTDOWN:
        return 10064;
    case EHOSTUNREACH:
        return 10065;
    case EACCES:
    case EPERM:
        return 10013;
    case EFAULT:
        return 10014;
    case EMFILE:
    case ENFILE:
        return 10024;
    default:
        return 10022; /* WSAEINVAL */
    }
}

static uint64_t fail(uint64_t *value, int32_t error)
{
    *value = (uint64_t)(uint32_t)error;
    return MIME_HC_STATUS_NET_ERROR;
}

static uint64_t fail_errno(uint64_t *value)
{
    return fail(value, wsa_error(errno));
}

/* ------------------------------------------------------------ addresses. */

static bool to_host(const MimeNetAddr *a, struct sockaddr_storage *ss, socklen_t *len)
{
    memset(ss, 0, sizeof(*ss));
    if (a->family == WIN_AF_INET) {
        struct sockaddr_in *in = (struct sockaddr_in *)ss;
#ifdef __APPLE__
        in->sin_len = sizeof(*in);
#endif
        in->sin_family = AF_INET;
        memcpy(&in->sin_port, a->data, 2);
        memcpy(&in->sin_addr, a->data + 2, 4);
        *len = sizeof(*in);
        return true;
    }
    if (a->family == WIN_AF_INET6) {
        struct sockaddr_in6 *in6 = (struct sockaddr_in6 *)ss;
#ifdef __APPLE__
        in6->sin6_len = sizeof(*in6);
#endif
        in6->sin6_family = AF_INET6;
        memcpy(&in6->sin6_port, a->data, 2);
        memcpy(&in6->sin6_flowinfo, a->data + 2, 4);
        memcpy(&in6->sin6_addr, a->data + 6, 16);
        memcpy(&in6->sin6_scope_id, a->data + 22, 4);
        *len = sizeof(*in6);
        return true;
    }
    return false;
}

static void from_host(const struct sockaddr *sa, MimeNetAddr *a)
{
    memset(a, 0, sizeof(*a));
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)sa;
        a->family = WIN_AF_INET;
        memcpy(a->data, &in->sin_port, 2);
        memcpy(a->data + 2, &in->sin_addr, 4);
    } else if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)sa;
        a->family = WIN_AF_INET6;
        memcpy(a->data, &in6->sin6_port, 2);
        memcpy(a->data + 2, &in6->sin6_flowinfo, 4);
        memcpy(a->data + 6, &in6->sin6_addr, 16);
        memcpy(a->data + 22, &in6->sin6_scope_id, 4);
    }
}

static const MimeNetAddr *guest_addr_ro(MimeVm *vm, uint64_t pa)
{
    return pa ? mime_vm_phys_ro(vm, pa, sizeof(MimeNetAddr)) : nullptr;
}

static MimeNetAddr *guest_addr_rw(MimeVm *vm, uint64_t pa)
{
    return pa ? mime_vm_phys_rw(vm, pa, sizeof(MimeNetAddr)) : nullptr;
}

static bool loopback(const struct sockaddr_storage *ss)
{
    if (ss->ss_family == AF_INET)
        return ((const uint8_t *)&((const struct sockaddr_in *)ss)->sin_addr)[0] == 127;
    if (ss->ss_family == AF_INET6) {
        const struct in6_addr *a = &((const struct sockaddr_in6 *)ss)->sin6_addr;
        return IN6_IS_ADDR_LOOPBACK(a) || (IN6_IS_ADDR_V4MAPPED(a) && a->s6_addr[12] == 127);
    }
    return false;
}

static bool unspecified(const struct sockaddr_storage *ss)
{
    if (ss->ss_family == AF_INET)
        return ((const struct sockaddr_in *)ss)->sin_addr.s_addr == INADDR_ANY;
    return ss->ss_family == AF_INET6 && IN6_IS_ADDR_UNSPECIFIED(&((const struct sockaddr_in6 *)ss)->sin6_addr);
}

/* offline, only this machine answers. */
static bool reachable(const struct sockaddr_storage *ss)
{
    return !atomic_load_explicit(&g_offline, memory_order_acquire) || loopback(ss);
}

/* ------------------------------------------------------------ the socket table and the ring. */

/* g_table_lock held. */
static NetSocket *lookup_locked(uint64_t id)
{
    if (g_kq < 0 || !id || id > UINT32_MAX)
        return nullptr;
    NetSocket *s = g_slots[id & NET_SLOT_MASK].sock;
    if (!s || s->id != (uint32_t)id || atomic_load_explicit(&s->closed, memory_order_acquire))
        return nullptr;
    return s;
}

static NetSocket *sock_get(uint64_t id)
{
    if (!id || id > UINT32_MAX || !atomic_load_explicit(&g_started, memory_order_acquire))
        return nullptr;
    pthread_mutex_lock(&g_table_lock);
    NetSocket *s = lookup_locked(id);
    if (s)
        atomic_fetch_add_explicit(&s->refs, 1, memory_order_relaxed);
    pthread_mutex_unlock(&g_table_lock);
    return s;
}

static void sock_put(NetSocket *s)
{
    if (!s)
        return;
    if (atomic_fetch_sub_explicit(&s->refs, 1, memory_order_acq_rel) == 1) {
        if (s->fd >= 0)
            close(s->fd);
        pthread_mutex_destroy(&s->lock);
        free(s);
    }
}

/* g_table_lock held. */
static bool push_ring_locked(uint32_t id)
{
    uint32_t next = (g_ring_head + 1) % NET_RING;
    if (next == g_ring_tail)
        return false;
    g_ring[g_ring_head] = id;
    g_ring_head = next;
    return true;
}

static void *watch_thread(void *arg)
{
    (void)arg;
    mime_set_thread_name("mime-net");
#ifdef __APPLE__
    struct kevent events[64];
#else
    struct epoll_event events[256];
#endif
    for (;;) {
#ifdef __APPLE__
        int n = kevent(g_kq, nullptr, 0, events, 64, nullptr);
#else
        int n = epoll_wait(g_kq, events, 256, -1);
#endif
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        bool raise = false;
        pthread_mutex_lock(&g_table_lock);
        for (int i = 0; i < n; i++) {
#ifdef __APPLE__
            if (events[i].filter == EVFILT_USER) {
                pthread_mutex_unlock(&g_table_lock);
                return nullptr;
            }
            NetSocket *s = lookup_locked((uint64_t)(uintptr_t)events[i].udata);
#else
            if (events[i].data.u64 == STOP_WATCH) {
                pthread_mutex_unlock(&g_table_lock);
                return nullptr;
            }
            NetSocket *s = lookup_locked(events[i].data.u64);
#endif
            if (s) {
                atomic_store_explicit(&s->armed, 0, memory_order_release);
                if (!s->queued && push_ring_locked(s->id)) {
                    s->queued = true;
                    raise = true;
                }
            }
        }
        MimeVm *vm = g_vm;
        pthread_mutex_unlock(&g_table_lock);
        if (raise && vm)
            mime_vm_raise_irq(vm, MIME_IRQ_NET);
    }
    return nullptr;
}

/* g_table_lock held. */
static bool start_locked(MimeVm *vm)
{
    if (g_kq >= 0)
        return true;
    g_vm = vm;
#ifdef __APPLE__
    g_kq = kqueue();
    if (g_kq < 0)
        return false;
    struct kevent ev;
    EV_SET(&ev, 0, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, nullptr);
    kevent(g_kq, &ev, 1, nullptr, 0, nullptr);
#else
    g_kq = epoll_create1(EPOLL_CLOEXEC);
    g_stop_fd = eventfd(0, EFD_CLOEXEC);
    if (g_kq < 0 || g_stop_fd < 0) {
        if (g_kq >= 0) {
            close(g_kq);
            g_kq = -1;
        }
        if (g_stop_fd >= 0) {
            close(g_stop_fd);
            g_stop_fd = -1;
        }
        return false;
    }
    struct epoll_event ev = {.events = EPOLLIN, .data.u64 = STOP_WATCH};
    epoll_ctl(g_kq, EPOLL_CTL_ADD, g_stop_fd, &ev);
#endif
    if (pthread_create(&g_thread, nullptr, watch_thread, nullptr)) {
        close(g_kq);
        g_kq = -1;
#ifndef __APPLE__
        close(g_stop_fd);
        g_stop_fd = -1;
#endif
        return false;
    }
    atomic_store_explicit(&g_started, true, memory_order_release);
    return true;
}

static bool ensure_started(MimeVm *vm)
{
    if (atomic_load_explicit(&g_started, memory_order_acquire))
        return true;
    pthread_mutex_lock(&g_table_lock);
    bool ok = start_locked(vm);
    pthread_mutex_unlock(&g_table_lock);
    return ok;
}

static void prepare_fd(int fd, bool stream)
{
    int on = 1;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
    /* windows rebinds a port whose old connections linger in time wait. */
    if (stream)
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
}

static uint32_t add_socket(int fd, bool stream, bool remote, bool echo, uint16_t echo_id, uint16_t echo_seq)
{
    NetSocket *s = calloc(1, sizeof(*s));
    if (!s)
        return 0;
    atomic_init(&s->refs, 1); /* table reference */
    pthread_mutex_init(&s->lock, nullptr);
    s->fd = fd;
    s->stream = stream;
    atomic_init(&s->listening, false);
    atomic_init(&s->remote, remote);
    atomic_init(&s->severed, false);
    atomic_init(&s->closed, false);
    atomic_init(&s->armed, 0);
    s->echo = echo;
    s->echo_id = echo_id;
    s->echo_sequence = echo_seq;
    atomic_init(&s->recv_info, 0);

    pthread_mutex_lock(&g_table_lock);
    for (uint32_t i = 0; i < NET_SLOTS; i++) {
        uint32_t slot = (g_next_slot + i) & NET_SLOT_MASK;
        if (g_slots[slot].sock)
            continue;
        g_next_slot = slot + 1;
        uint32_t gen = (g_slots[slot].gen + 1) & 0xFFFFF;
        if (!gen)
            gen = 1;
        g_slots[slot].gen = gen;
        s->id = (gen << 12) | slot;
        g_slots[slot].sock = s;
        pthread_mutex_unlock(&g_table_lock);
        return s->id;
    }
    pthread_mutex_unlock(&g_table_lock);
    pthread_mutex_destroy(&s->lock);
    free(s);
    return 0;
}

static uint64_t net_socket(MimeVm *vm, uint64_t family, uint64_t type, uint64_t protocol, uint64_t *value)
{
    int af = family == WIN_AF_INET ? AF_INET : family == WIN_AF_INET6 ? AF_INET6 : -1;
    int st = type == WIN_SOCK_STREAM ? SOCK_STREAM : type == WIN_SOCK_DGRAM ? SOCK_DGRAM : -1;
    if (af < 0)
        return fail(value, 10047);
    if (st < 0)
        return fail(value, 10044);
    if (!ensure_started(vm))
        return fail(value, 10050);
    int fd = socket(af, st, (int)protocol);
    if (fd < 0)
        return fail_errno(value);
    prepare_fd(fd, st == SOCK_STREAM);
    if (af == AF_INET6) {
        int on = 1;
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &on, sizeof(on));
    }
    uint32_t id = add_socket(fd, st == SOCK_STREAM, false, false, 0, 0);
    if (!id) {
        close(fd);
        return fail(value, 10024);
    }
    *value = id;
    return MIME_HC_STATUS_OK;
}

static bool close_socket_id(uint64_t id)
{
    if (!id || id > UINT32_MAX || !atomic_load_explicit(&g_started, memory_order_acquire))
        return false;
    pthread_mutex_lock(&g_table_lock);
    NetSocket *s = lookup_locked(id);
    if (s) {
        g_slots[id & NET_SLOT_MASK].sock = nullptr;
        atomic_store_explicit(&s->closed, true, memory_order_release);
        s->queued = false;
    }
    int kq = g_kq;
    pthread_mutex_unlock(&g_table_lock);
    if (!s)
        return false;
#ifndef __APPLE__
    pthread_mutex_lock(&s->lock);
    atomic_store_explicit(&s->armed, 0, memory_order_release);
    if (s->epoll_added && kq >= 0) {
        epoll_ctl(kq, EPOLL_CTL_DEL, s->fd, nullptr);
        s->epoll_added = false;
    }
    pthread_mutex_unlock(&s->lock);
#else
    (void)kq;
#endif
    sock_put(s);
    return true;
}

/* ------------------------------------------------------------ operations. */

static int host_flags(uint64_t flags)
{
    int f = 0;
    if (flags & WIN_MSG_OOB)
        f |= MSG_OOB;
    if (flags & WIN_MSG_PEEK)
        f |= MSG_PEEK;
    if (flags & WIN_MSG_DONTROUTE)
        f |= MSG_DONTROUTE;
    return f;
}

static int host_send_flags(uint64_t flags)
{
    int f = host_flags(flags);
#ifdef MSG_NOSIGNAL
    f |= MSG_NOSIGNAL;
#endif
    return f;
}

static uint64_t net_send(MimeVm *vm, NetSocket *s, uint64_t pa, uint64_t len, uint64_t flags, uint64_t addr_pa,
                         uint64_t *value)
{
    const void *data = len ? mime_vm_phys_ro(vm, pa, (size_t)len) : "";
    if (!data)
        return MIME_HC_STATUS_INVALID;
    if (atomic_load_explicit(&s->severed, memory_order_acquire))
        return fail(value, 10053); /* WSAECONNABORTED */
    ssize_t n;
    if (addr_pa) {
        const MimeNetAddr *a = guest_addr_ro(vm, addr_pa);
        struct sockaddr_storage ss;
        socklen_t sl;
        if (!a || !to_host(a, &ss, &sl))
            return fail(value, 10047);
        if (!reachable(&ss))
            return fail(value, 10051); /* WSAENETUNREACH */
        n = sendto(s->fd, data, len, host_send_flags(flags), (struct sockaddr *)&ss, sl);
    } else {
        if (atomic_load_explicit(&s->remote, memory_order_acquire) &&
            atomic_load_explicit(&g_offline, memory_order_acquire))
            return fail(value, 10051);
        n = send(s->fd, data, len, host_send_flags(flags));
    }
    if (n < 0)
        return fail_errno(value);
    *value = (uint64_t)n;
    return MIME_HC_STATUS_OK;
}

static uint64_t net_send_iov(MimeVm *vm, NetSocket *s, uint64_t iov_pa, uint64_t count, uint64_t flags,
                             uint64_t addr_pa, uint64_t *value)
{
    if (!count || count > MIME_NET_MAX_IOV)
        return MIME_HC_STATUS_INVALID;
    const MimeNetIov *guest_iov = mime_vm_phys_array_ro(vm, iov_pa, (size_t)count, sizeof(MimeNetIov));
    if (!guest_iov)
        return MIME_HC_STATUS_INVALID;
    MimeNetIov local_iov[MIME_NET_MAX_IOV];
    memcpy(local_iov, guest_iov, (size_t)count * sizeof(MimeNetIov));

    static const char zero_buf = 0;
    struct iovec host_iov[MIME_NET_MAX_IOV];
    for (uint64_t i = 0; i < count; i++) {
        if (local_iov[i].len == 0) {
            host_iov[i].iov_base = (void *)&zero_buf;
            host_iov[i].iov_len = 0;
            continue;
        }
        const void *ptr = mime_vm_phys_ro(vm, local_iov[i].gpa, local_iov[i].len);
        if (!ptr)
            return MIME_HC_STATUS_INVALID;
        host_iov[i].iov_base = (void *)ptr;
        host_iov[i].iov_len = local_iov[i].len;
    }
    if (atomic_load_explicit(&s->severed, memory_order_acquire))
        return fail(value, 10053); /* WSAECONNABORTED */

    struct sockaddr_storage ss;
    socklen_t sl = 0;
    struct msghdr msg = {};
    msg.msg_iov = host_iov;
    msg.msg_iovlen = (size_t)count;
    if (addr_pa) {
        const MimeNetAddr *a = guest_addr_ro(vm, addr_pa);
        if (!a || !to_host(a, &ss, &sl))
            return fail(value, 10047);
        if (!reachable(&ss))
            return fail(value, 10051); /* WSAENETUNREACH */
        msg.msg_name = &ss;
        msg.msg_namelen = sl;
    } else if (atomic_load_explicit(&s->remote, memory_order_acquire) &&
               atomic_load_explicit(&g_offline, memory_order_acquire)) {
        return fail(value, 10051);
    }

    ssize_t n = sendmsg(s->fd, &msg, host_send_flags(flags));
    if (n < 0)
        return fail_errno(value);
    *value = (uint64_t)n;
    return MIME_HC_STATUS_OK;
}

/* what the host told of a datagram, for the windows options its socket asked. */
static void recv_info(const NetSocket *s, struct msghdr *msg, const struct sockaddr_storage *from, MimeNetRecvInfo *info)
{
    memset(info, 0, sizeof(*info));
    bool v6 = from->ss_family == AF_INET6 && !IN6_IS_ADDR_V4MAPPED(&((const struct sockaddr_in6 *)from)->sin6_addr);
    uint32_t got = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(msg); c; c = CMSG_NXTHDR(msg, c)) {
        const uint8_t *d = CMSG_DATA(c);
        size_t n = c->cmsg_len - CMSG_LEN(0);
        int v = 0;
        if (n >= sizeof(int))
            memcpy(&v, d, sizeof(int));
        else if (n)
            v = d[0];
        if (c->cmsg_level == IPPROTO_IP && !v6) {
            /* linux answers IP_TOS with a byte and IP_TTL with an int, macos names both by their option. */
            if (c->cmsg_type == IP_TOS || c->cmsg_type == IP_RECVTOS) {
                info->tos = d[0];
                got |= MIME_NET_RECV_TOS | MIME_NET_RECV_ECN;
            } else if (c->cmsg_type == IP_TTL || c->cmsg_type == IP_RECVTTL) {
                info->ttl = (uint8_t)v;
                got |= MIME_NET_RECV_TTL;
            } else if (c->cmsg_type == IP_PKTINFO && n >= sizeof(struct in_pktinfo)) {
                struct in_pktinfo p;
                memcpy(&p, d, sizeof(p));
                info->ifindex = (uint32_t)p.ipi_ifindex;
                memcpy(info->to, &p.ipi_addr, 4);
                got |= MIME_NET_RECV_PKTINFO;
            }
        } else if (c->cmsg_level == IPPROTO_IPV6 && v6) {
            if (c->cmsg_type == IPV6_TCLASS) {
                info->tos = (uint8_t)v;
                got |= MIME_NET_RECV_TOS | MIME_NET_RECV_ECN;
            } else if (c->cmsg_type == IPV6_HOPLIMIT) {
                info->ttl = (uint8_t)v;
                got |= MIME_NET_RECV_TTL;
            } else if (c->cmsg_type == IPV6_PKTINFO && n >= sizeof(struct in6_pktinfo)) {
                struct in6_pktinfo p;
                memcpy(&p, d, sizeof(p));
                info->ifindex = (uint32_t)p.ipi6_ifindex;
                memcpy(info->to, &p.ipi6_addr, 16);
                got |= MIME_NET_RECV_PKTINFO;
            }
        }
    }
    uint8_t ri = atomic_load_explicit(&s->recv_info, memory_order_acquire);
    uint32_t asked = v6 ? (uint32_t)ri >> 4 : ri & 15u;
    info->present = (asked & got) | (v6 ? MIME_NET_RECV_V6 : 0);
}

static uint64_t net_recv_iovecs(NetSocket *s, struct iovec *iov, size_t iovcnt, uint64_t flags, MimeNetAddr *a,
                                MimeNetRecvInfo *info, uint64_t *value)
{
    if (atomic_load_explicit(&s->severed, memory_order_acquire))
        return fail(value, 10053);
    struct sockaddr_storage ss;
    struct msghdr msg = {};
    union {
        struct cmsghdr align;
        char bytes[256];
    } control;
    char dummy;
    ssize_t n;
    for (;;) {
        msg.msg_name = &ss;
        msg.msg_namelen = sizeof(ss);
        msg.msg_iov = iov;
        msg.msg_iovlen = iovcnt;
        msg.msg_control = info ? control.bytes : nullptr;
        msg.msg_controllen = info ? sizeof(control.bytes) : 0;
        memset(&ss, 0, sizeof(ss));
        n = recvmsg(s->fd, &msg, host_flags(flags));
        /* offline, datagrams from other hosts are dropped. */
        if (n < 0 || s->stream || !msg.msg_namelen || reachable(&ss))
            break;
        if (flags & WIN_MSG_PEEK)
            recv(s->fd, &dummy, 1, 0);
    }
    if (n < 0) {
        /* an ICMP port unreachable of a datagram reports as a reset on windows. */
        if (!s->stream && errno == ECONNREFUSED)
            return fail(value, 10054);
        return fail_errno(value);
    }
    if (a) {
        if (msg.msg_namelen)
            from_host((struct sockaddr *)&ss, a);
        else
            memset(a, 0, sizeof(*a));
    }
    if (info)
        recv_info(s, &msg, &ss, info);
    if (!s->stream && (msg.msg_flags & MSG_TRUNC))
        return fail(value, 10040); /* WSAEMSGSIZE, the buffer is full. */
    *value = (uint64_t)n;
    return MIME_HC_STATUS_OK;
}

static uint64_t net_recv(MimeVm *vm, NetSocket *s, uint64_t pa, uint64_t len, uint64_t flags, uint64_t addr_pa,
                         uint64_t info_pa, uint64_t *value)
{
    char dummy;
    void *data = len ? mime_vm_phys_rw(vm, pa, (size_t)len) : &dummy;
    if (!data)
        return MIME_HC_STATUS_INVALID;
    MimeNetAddr *a = nullptr;
    if (addr_pa && !(a = guest_addr_rw(vm, addr_pa)))
        return MIME_HC_STATUS_INVALID;
    MimeNetRecvInfo *info = info_pa ? mime_vm_phys_rw(vm, info_pa, sizeof(MimeNetRecvInfo)) : nullptr;
    if (info_pa && !info)
        return MIME_HC_STATUS_INVALID;
    struct iovec iov = {data, (size_t)len};
    return net_recv_iovecs(s, &iov, 1, flags, a, info, value);
}

static uint64_t net_recv_iov(MimeVm *vm, NetSocket *s, uint64_t iov_pa, uint64_t count, uint64_t flags,
                             uint64_t addr_pa, uint64_t info_pa, uint64_t *value)
{
    if (!count || count > MIME_NET_MAX_IOV)
        return MIME_HC_STATUS_INVALID;
    const MimeNetIov *guest_iov = mime_vm_phys_array_ro(vm, iov_pa, (size_t)count, sizeof(MimeNetIov));
    if (!guest_iov)
        return MIME_HC_STATUS_INVALID;
    MimeNetIov local_iov[MIME_NET_MAX_IOV];
    memcpy(local_iov, guest_iov, (size_t)count * sizeof(MimeNetIov));

    char dummy;
    struct iovec host_iov[MIME_NET_MAX_IOV];
    for (uint64_t i = 0; i < count; i++) {
        if (local_iov[i].len == 0) {
            host_iov[i].iov_base = &dummy;
            host_iov[i].iov_len = 0;
            continue;
        }
        void *ptr = mime_vm_phys_rw(vm, local_iov[i].gpa, local_iov[i].len);
        if (!ptr)
            return MIME_HC_STATUS_INVALID;
        host_iov[i].iov_base = ptr;
        host_iov[i].iov_len = local_iov[i].len;
    }
    MimeNetAddr *a = nullptr;
    if (addr_pa && !(a = guest_addr_rw(vm, addr_pa)))
        return MIME_HC_STATUS_INVALID;
    MimeNetRecvInfo *info = info_pa ? mime_vm_phys_rw(vm, info_pa, sizeof(MimeNetRecvInfo)) : nullptr;
    if (info_pa && !info)
        return MIME_HC_STATUS_INVALID;
    return net_recv_iovecs(s, host_iov, (size_t)count, flags, a, info, value);
}

static int sockopt_int(int fd, int level, int name, bool set, int v, uint64_t *value)
{
    if (set)
        return setsockopt(fd, level, name, &v, sizeof(v));
    socklen_t l = sizeof(v);
    int r = getsockopt(fd, level, name, &v, &l);
    *value = (uint64_t)(uint32_t)v;
    return r;
}

static bool turn(int fd, int level, int name, bool on)
{
    int v = on;
    return setsockopt(fd, level, name, &v, sizeof(v)) == 0;
}

/*
 * windows' receive options of a datagram socket, MIME_NET_OPT_RECV_*. a dual stack socket reports its IPv4 datagrams
 * with the IPv4 options and its IPv6 ones with the IPv6 options, on windows as on linux.
 */
static uint64_t recv_option(NetSocket *s, uint32_t bit, bool set, bool on, uint64_t *value)
{
    if (s->stream)
        return fail(value, 10042); /* WSAENOPROTOOPT */
    if (!set) {
        *value = (atomic_load_explicit(&s->recv_info, memory_order_acquire) >> bit) & 1;
        return MIME_HC_STATUS_OK;
    }
    pthread_mutex_lock(&s->lock);
    uint8_t cur = atomic_load_explicit(&s->recv_info, memory_order_relaxed);
    uint8_t mask = on ? (uint8_t)(cur | 1u << bit) : (uint8_t)(cur & ~(1u << bit));
    struct sockaddr_storage ss;
    socklen_t sl = sizeof(ss);
    bool v6 = getsockname(s->fd, (struct sockaddr *)&ss, &sl) == 0 && ss.ss_family == AF_INET6;
    const uint8_t tos = MIME_NET_RECV_TOS | MIME_NET_RECV_ECN;
    bool ok4 = turn(s->fd, IPPROTO_IP, IP_PKTINFO, mask & MIME_NET_RECV_PKTINFO) &&
               turn(s->fd, IPPROTO_IP, IP_RECVTTL, mask & MIME_NET_RECV_TTL) &&
               turn(s->fd, IPPROTO_IP, IP_RECVTOS, mask & tos);
    bool ok6 = !v6 || (turn(s->fd, IPPROTO_IPV6, IPV6_RECVPKTINFO, (mask >> 4) & MIME_NET_RECV_PKTINFO) &&
                       turn(s->fd, IPPROTO_IPV6, IPV6_RECVHOPLIMIT, (mask >> 4) & MIME_NET_RECV_TTL) &&
                       turn(s->fd, IPPROTO_IPV6, IPV6_RECVTCLASS, (mask >> 4) & tos));
    /* the IPv4 options of an IPv6 socket only serve the IPv4 datagrams of a dual stack one. */
    if (!ok6 || (!ok4 && !v6)) {
        int err = errno;
        pthread_mutex_unlock(&s->lock);
        return fail(value, wsa_error(err));
    }
    atomic_store_explicit(&s->recv_info, mask, memory_order_release);
    pthread_mutex_unlock(&s->lock);
    return MIME_HC_STATUS_OK;
}

static uint64_t net_option(NetSocket *s, uint64_t option, bool set, uint64_t v, uint64_t *value)
{
    int fd = s->fd, r = -1;
    struct sockaddr_storage ss;
    socklen_t sl = sizeof(ss);
    *value = 0;
    if (option >= MIME_NET_OPT_RECV_FIRST && option <= MIME_NET_OPT_RECV_LAST)
        return recv_option(s, (uint32_t)(option - MIME_NET_OPT_RECV_FIRST), set, v != 0, value);
    switch (option) {
    case MIME_NET_OPT_REUSEADDR:
        r = sockopt_int(fd, SOL_SOCKET, SO_REUSEADDR, set, (int)v, value);
        if (set && r == 0)
            r = sockopt_int(fd, SOL_SOCKET, SO_REUSEPORT, set, (int)v, value);
        break;
    case MIME_NET_OPT_KEEPALIVE:
        r = sockopt_int(fd, SOL_SOCKET, SO_KEEPALIVE, set, (int)v, value);
        break;
    case MIME_NET_OPT_NODELAY:
        r = sockopt_int(fd, IPPROTO_TCP, TCP_NODELAY, set, (int)v, value);
        break;
    case MIME_NET_OPT_SNDBUF:
        r = sockopt_int(fd, SOL_SOCKET, SO_SNDBUF, set, (int)v, value);
        break;
    case MIME_NET_OPT_RCVBUF:
        r = sockopt_int(fd, SOL_SOCKET, SO_RCVBUF, set, (int)v, value);
        break;
    case MIME_NET_OPT_BROADCAST:
        r = sockopt_int(fd, SOL_SOCKET, SO_BROADCAST, set, (int)v, value);
        break;
    case MIME_NET_OPT_V6ONLY:
        r = sockopt_int(fd, IPPROTO_IPV6, IPV6_V6ONLY, set, (int)v, value);
        break;
    case MIME_NET_OPT_OOBINLINE:
        r = sockopt_int(fd, SOL_SOCKET, SO_OOBINLINE, set, (int)v, value);
        break;
    case MIME_NET_OPT_KEEPIDLE:
#ifdef __APPLE__
        r = sockopt_int(fd, IPPROTO_TCP, TCP_KEEPALIVE, set, (int)v, value);
#else
        r = sockopt_int(fd, IPPROTO_TCP, TCP_KEEPIDLE, set, (int)v, value);
#endif
        break;
    case MIME_NET_OPT_KEEPINTVL:
        r = sockopt_int(fd, IPPROTO_TCP, TCP_KEEPINTVL, set, (int)v, value);
        break;
    case MIME_NET_OPT_KEEPCNT:
        r = sockopt_int(fd, IPPROTO_TCP, TCP_KEEPCNT, set, (int)v, value);
        break;
    case MIME_NET_OPT_TTL:
        if (getsockname(fd, (struct sockaddr *)&ss, &sl) == 0 && ss.ss_family == AF_INET6)
            r = sockopt_int(fd, IPPROTO_IPV6, IPV6_UNICAST_HOPS, set, (int)v, value);
        else
            r = sockopt_int(fd, IPPROTO_IP, IP_TTL, set, (int)v, value);
        break;
    case MIME_NET_OPT_LINGER: {
        struct linger l = {(int)((v >> 16) & 1), (int)(v & 0xFFFF)};
        /* a lingering close would block the vCPU, so only an abortive one reaches the host. */
        if (set && l.l_linger)
            l.l_onoff = 0;
        if (set) {
            r = setsockopt(fd, SOL_SOCKET, SO_LINGER, &l, sizeof(l));
        } else {
            socklen_t ll = sizeof(l);
            r = getsockopt(fd, SOL_SOCKET, SO_LINGER, &l, &ll);
            *value = ((uint64_t)(l.l_onoff != 0) << 16) | (uint64_t)(l.l_linger & 0xFFFF);
        }
        break;
    }
    case MIME_NET_OPT_ERROR: {
        int e = 0;
        socklen_t el = sizeof(e);
        r = getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el);
        *value = e ? (uint64_t)(uint32_t)wsa_error(e) : 0;
        break;
    }
    case MIME_NET_OPT_NREAD: {
        int n = 0;
#ifdef __APPLE__
        if (!s->stream) {
            socklen_t nl = sizeof(n);
            r = getsockopt(fd, SOL_SOCKET, SO_NREAD, &n, &nl);
        } else {
            r = ioctl(fd, FIONREAD, &n);
        }
#else
        /* Linux answers the size of the next datagram for a datagram socket. */
        r = ioctl(fd, FIONREAD, &n);
#endif
        *value = (uint64_t)(uint32_t)n;
        break;
    }
    case MIME_NET_OPT_ATMARK: {
        int at = 0;
        r = ioctl(fd, SIOCATMARK, &at);
        *value = at != 0;
        break;
    }
    default:
        return fail(value, 10042);
    }
    if (r < 0)
        return fail_errno(value);
    return MIME_HC_STATUS_OK;
}

/* reports readiness and retrieves the pending socket error. */
static uint16_t readiness(NetSocket *s, short revents, int32_t *error)
{
    uint16_t r = 0;
    *error = 0;
    if (revents & POLLNVAL)
        return MIME_NET_INVALID;
    if (atomic_load_explicit(&s->severed, memory_order_acquire)) {
        *error = 10053;
        return MIME_NET_ERROR;
    }
    bool listening = atomic_load_explicit(&s->listening, memory_order_acquire);
    int peek_err = 0;
    if (revents & POLLIN) {
        if (!s->stream || listening) {
            r |= MIME_NET_READ;
        } else {
            int n = 0;
            if (ioctl(s->fd, FIONREAD, &n) == 0 && n > 0) {
                r |= MIME_NET_READ;
            } else {
                char c;
                ssize_t got = recv(s->fd, &c, 1, MSG_PEEK);
                if (got > 0)
                    r |= MIME_NET_READ;
                else if (got == 0)
                    r |= MIME_NET_HUP;
                else if (errno != EWOULDBLOCK && errno != EINTR) {
                    /* Linux MSG_PEEK may consume sk_err, so preserve errno for SO_ERROR fallback below. */
                    peek_err = errno;
                    revents |= POLLERR;
                }
            }
        }
    }
    if (revents & POLLOUT)
        r |= MIME_NET_WRITE;
#ifndef __APPLE__
    if ((revents & (POLLRDHUP | POLLHUP)) && s->stream && !listening)
        r |= MIME_NET_RDHUP;
#endif
    if (revents & (POLLERR | POLLHUP)) {
        int e = 0;
        socklen_t el = sizeof(e);
        if (getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &e, &el) != 0)
            e = 0;
        if (!e && peek_err)
            e = peek_err;
        if (e) {
            r |= MIME_NET_ERROR;
            *error = wsa_error(e);
        } else if ((revents & POLLHUP) && s->stream && !listening && !(r & MIME_NET_READ)) {
            r |= MIME_NET_HUP;
        }
    }
#ifndef __APPLE__
    if (s->stream && !s->listening && (revents & (POLLRDHUP | POLLHUP)) && !(r & MIME_NET_ERROR))
        r |= MIME_NET_RDHUP;
#endif
    return r;
}

static uint64_t net_poll(MimeVm *vm, uint64_t pa, uint64_t count, bool arm, uint64_t *value)
{
    if (count > NET_MAX_POLL)
        return MIME_HC_STATUS_INVALID;
    if (!atomic_load_explicit(&g_started, memory_order_acquire)) {
        *value = 0;
        return MIME_HC_STATUS_OK;
    }
    MimeNetPoll *entries = count ? mime_vm_phys_array_rw(vm, pa, (size_t)count, sizeof(MimeNetPoll)) : nullptr;
    if (count && !entries)
        return MIME_HC_STATUS_INVALID;
    if (!count) {
        *value = 0;
        return MIME_HC_STATUS_OK;
    }

    struct pollfd fds[NET_MAX_POLL];
    NetSocket *socks[NET_MAX_POLL];
    uint32_t first_idx[NET_MAX_POLL];

    pthread_mutex_lock(&g_table_lock);
    int kq = g_kq;
    for (uint64_t i = 0; i < count; i++) {
        NetSocket *s = lookup_locked(entries[i].socket);
        if (s)
            atomic_fetch_add_explicit(&s->refs, 1, memory_order_relaxed);
        socks[i] = s;
    }
    pthread_mutex_unlock(&g_table_lock);

    for (uint64_t i = 0; i < count; i++) {
        first_idx[i] = (uint32_t)i;
        fds[i].fd = socks[i] ? socks[i]->fd : -1;
        fds[i].events = POLLIN | POLLOUT;
#ifndef __APPLE__
        fds[i].events |= POLLRDHUP;
#endif
        fds[i].revents = 0;
    }
    /*
     * select lists a socket once for each of its sets. Deduplicate on stack so each descriptor is polled
     * once and arming merges events across duplicate entries without mutating shared socket state.
     */
    if (count > 1) {
        enum { POLL_HASH = 2048, POLL_HASH_MASK = POLL_HASH - 1 };
        uint32_t keys[POLL_HASH];
        uint16_t vals[POLL_HASH];
        memset(vals, 0, sizeof(vals));
        for (uint64_t i = 0; i < count; i++) {
            if (!socks[i])
                continue;
            uint32_t id = socks[i]->id;
            uint32_t h = (id * 2654435761u) & POLL_HASH_MASK;
            while (vals[h]) {
                if (keys[h] == id) {
                    first_idx[i] = (uint32_t)(vals[h] - 1);
                    fds[i].fd = -1;
                    break;
                }
                h = (h + 1) & POLL_HASH_MASK;
            }
            if (!vals[h]) {
                keys[h] = id;
                vals[h] = (uint16_t)(i + 1);
            }
        }
    }

    poll(fds, (nfds_t)count, 0);
    for (uint64_t i = 0; i < count; i++) {
        if (socks[i] && first_idx[i] != i) {
            fds[i].fd = socks[i]->fd;
            fds[i].revents = fds[first_idx[i]].revents;
        }
    }

    uint16_t arm_events[NET_MAX_POLL];
    if (arm) {
        for (uint64_t i = 0; i < count; i++)
            arm_events[i] = 0;
        for (uint64_t i = 0; i < count; i++) {
            if (socks[i])
                arm_events[first_idx[i]] |= entries[i].events;
        }
    }

    uint64_t ready = 0;
#ifdef __APPLE__
    struct kevent changes[2 * NET_MAX_POLL];
    int nchanges = 0;
#endif
    for (uint64_t i = 0; i < count; i++) {
        MimeNetPoll *e = &entries[i];
        int32_t error = 0;
        e->revents = socks[i] ? readiness(socks[i], fds[i].revents, &error) : MIME_NET_INVALID;
        e->error = error;
        bool read_done = e->revents & (MIME_NET_READ | MIME_NET_HUP | MIME_NET_ERROR | MIME_NET_INVALID);
        bool write_done = e->revents & (MIME_NET_WRITE | MIME_NET_ERROR | MIME_NET_INVALID);
        bool hup_done = e->revents & (MIME_NET_RDHUP | MIME_NET_HUP | MIME_NET_ERROR | MIME_NET_INVALID);
        if (((e->events & MIME_NET_READ) && read_done) || ((e->events & MIME_NET_WRITE) && write_done) ||
            ((e->events & MIME_NET_RDHUP) && hup_done))
            ready++;
        if (!arm || !socks[i] || first_idx[i] != i || kq < 0)
            continue;
        uint16_t mask = arm_events[i];
        if (!(mask & (MIME_NET_READ | MIME_NET_WRITE | MIME_NET_RDHUP)))
            continue;
        /* armed even when ready: a watch that fires at once costs a wakeup, a missed one a stall. */
#ifdef __APPLE__
        void *udata = (void *)(uintptr_t)e->socket;
        if (mask & MIME_NET_READ)
            EV_SET(&changes[nchanges++], fds[i].fd, EVFILT_READ, EV_ADD | EV_ONESHOT, 0, 0, udata);
        if (mask & MIME_NET_WRITE)
            EV_SET(&changes[nchanges++], fds[i].fd, EVFILT_WRITE, EV_ADD | EV_ONESHOT, 0, 0, udata);
#else
        /* one watch per descriptor: merge concurrent waiters' event masks until oneshot fires. */
        NetSocket *s = socks[i];
        pthread_mutex_lock(&s->lock);
        if (!atomic_load_explicit(&s->closed, memory_order_acquire)) {
            uint16_t merged = atomic_fetch_or_explicit(&s->armed, mask, memory_order_acq_rel) | mask;
            struct epoll_event ev = {.events = EPOLLONESHOT, .data.u64 = s->id};
            if (merged & MIME_NET_READ)
                ev.events |= EPOLLIN;
            if (merged & MIME_NET_WRITE)
                ev.events |= EPOLLOUT;
            if (merged & MIME_NET_RDHUP)
                ev.events |= EPOLLRDHUP;
            if (s->epoll_added) {
                if (epoll_ctl(kq, EPOLL_CTL_MOD, s->fd, &ev) != 0 && errno == ENOENT) {
                    if (epoll_ctl(kq, EPOLL_CTL_ADD, s->fd, &ev) == 0)
                        s->epoll_added = true;
                }
            } else {
                if (epoll_ctl(kq, EPOLL_CTL_ADD, s->fd, &ev) == 0)
                    s->epoll_added = true;
                else if (errno == EEXIST) {
                    s->epoll_added = true;
                    epoll_ctl(kq, EPOLL_CTL_MOD, s->fd, &ev);
                }
            }
        }
        pthread_mutex_unlock(&s->lock);
#endif
    }
#ifdef __APPLE__
    if (nchanges && kq >= 0)
        kevent(kq, changes, nchanges, nullptr, 0, nullptr);
#endif
    for (uint64_t i = 0; i < count; i++)
        sock_put(socks[i]);
    *value = ready;
    return MIME_HC_STATUS_OK;
}

static uint64_t net_events(MimeVm *vm, uint64_t pa, uint64_t max, uint64_t *value)
{
    uint32_t *out = max ? mime_vm_phys_array_rw(vm, pa, (size_t)max, sizeof(uint32_t)) : nullptr;
    if (max && !out)
        return MIME_HC_STATUS_INVALID;
    uint64_t n = 0;
    pthread_mutex_lock(&g_table_lock);
    while (n < max && g_ring_tail != g_ring_head) {
        uint32_t id = g_ring[g_ring_tail];
        g_ring_tail = (g_ring_tail + 1) % NET_RING;
        if (!(id & MIME_NET_RESOLVED)) {
            NetSocket *s = lookup_locked(id);
            if (!s)
                continue;
            s->queued = false;
        }
        out[n++] = id;
    }
    if (g_ring_tail != g_ring_head)
        __atomic_fetch_or(&vm->shared->irq_pending, MIME_IRQ_NET, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&g_table_lock);
    *value = n;
    return MIME_HC_STATUS_OK;
}

/* ------------------------------------------------------------ names and interfaces. */

static int32_t resolve_error(int e)
{
    switch (e) {
    case EAI_NONAME:
        return 11001; /* WSAHOST_NOT_FOUND */
    case EAI_AGAIN:
        return 11002; /* WSATRY_AGAIN */
#if defined(EAI_NODATA) && EAI_NODATA != EAI_NONAME
    case EAI_NODATA:
        return 11004; /* WSANO_DATA */
#endif
    case EAI_MEMORY:
        return 10055;
    default:
        return 11003; /* WSANO_RECOVERY */
    }
}

static bool localhost(const char *name)
{
    size_t n = strlen(name);
    if (n && name[n - 1] == '.')
        n--;
    return (n == 9 && !strncasecmp(name, "localhost", 9)) || (n > 10 && !strncasecmp(name + n - 10, ".localhost", 10));
}

static int64_t mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static bool neg_cache_hit(const char *name, int family)
{
    int64_t now = mono_ns();
    for (uint32_t i = 0; i < NET_NEG_CACHE; i++) {
        const NetNegEntry *e = &g_neg_cache[i];
        if (!e->expires_ns || e->expires_ns <= now)
            continue;
        if ((e->family == AF_UNSPEC || e->family == family) && !strcasecmp(e->name, name))
            return true;
    }
    return false;
}

static void neg_cache_store(const char *name, int family)
{
    int64_t expires = mono_ns() + NET_NEG_TTL_NS;
    for (uint32_t i = 0; i < NET_NEG_CACHE; i++) {
        NetNegEntry *e = &g_neg_cache[i];
        if (e->expires_ns && e->family == family && !strcasecmp(e->name, name)) {
            e->expires_ns = expires;
            return;
        }
    }
    NetNegEntry *slot = &g_neg_cache[g_neg_next++ % NET_NEG_CACHE];
    strlcpy(slot->name, name, sizeof(slot->name));
    slot->family = family;
    slot->expires_ns = expires;
}

static void neg_cache_drop(const char *name)
{
    for (uint32_t i = 0; i < NET_NEG_CACHE; i++) {
        if (g_neg_cache[i].expires_ns && !strcasecmp(g_neg_cache[i].name, name))
            g_neg_cache[i].expires_ns = 0;
    }
}

static void neg_cache_clear(void)
{
    memset(g_neg_cache, 0, sizeof(g_neg_cache));
    g_neg_gen++;
}

static void *resolve_thread(void *arg)
{
    NetResolve *r = arg;
    struct addrinfo hints = {}, *list = nullptr;
    hints.ai_family = r->family;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_ADDRCONFIG;
    /* offline, there is no server to ask: addresses and localhost alone resolve. */
    bool offline = atomic_load_explicit(&g_offline, memory_order_acquire);
    if (offline && !localhost(r->name))
        hints.ai_flags |= AI_NUMERICHOST;
    int e = getaddrinfo(r->name, nullptr, &hints, &list);
    pthread_mutex_lock(&g_table_lock);
    if (e) {
        r->error = resolve_error(e);
        if (e == EAI_NONAME && !offline && !atomic_load_explicit(&g_offline, memory_order_acquire) &&
            r->neg_gen == g_neg_gen)
            neg_cache_store(r->name, r->family);
    } else {
        for (struct addrinfo *ai = list; ai && r->count < NET_MAX_ANSWERS; ai = ai->ai_next) {
            if (ai->ai_family != AF_INET && ai->ai_family != AF_INET6)
                continue;
            MimeNetAddr a;
            from_host(ai->ai_addr, &a);
            bool seen = false;
            for (uint32_t i = 0; i < r->count && !seen; i++)
                seen = !memcmp(&r->addrs[i], &a, sizeof(a));
            if (!seen)
                r->addrs[r->count++] = a;
        }
        if (!r->count)
            r->error = 11004;
        else
            neg_cache_drop(r->name);
        freeaddrinfo(list);
    }
    r->done = true;
    push_ring_locked(MIME_NET_RESOLVED | r->id);
    MimeVm *vm = g_vm;
    pthread_mutex_unlock(&g_table_lock);
    if (vm)
        mime_vm_raise_irq(vm, MIME_IRQ_NET);
    return nullptr;
}

static uint64_t net_resolve(MimeVm *vm, uint64_t pa, uint64_t len, uint64_t family, uint64_t *value)
{
    if (!len || len >= sizeof(((NetResolve *)0)->name))
        return MIME_HC_STATUS_INVALID;
    const char *name = mime_vm_phys_ro(vm, pa, (size_t)len);
    if (!name)
        return MIME_HC_STATUS_INVALID;
    if (!ensure_started(vm))
        return fail(value, 10050);
    int fam = family == WIN_AF_INET ? AF_INET : family == WIN_AF_INET6 ? AF_INET6 : AF_UNSPEC;
    char key[sizeof(((NetResolve *)0)->name)];
    memcpy(key, name, len);
    key[len] = 0;
    if (!g_offline && neg_cache_hit(key, fam))
        return fail(value, 11001);
    NetResolve *r = calloc(1, sizeof(*r));
    if (!r)
        return fail(value, 10055);
    memcpy(r->name, name, len);
    r->family = family == WIN_AF_INET ? AF_INET : family == WIN_AF_INET6 ? AF_INET6 : AF_UNSPEC;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t thread;

    pthread_mutex_lock(&g_table_lock);
    g_next_resolve = (g_next_resolve + 1) & ~MIME_NET_RESOLVED;
    if (!g_next_resolve)
        g_next_resolve = 1;
    r->neg_gen = g_neg_gen;
    r->id = g_next_resolve;
    r->next = g_resolves;
    g_resolves = r;
    if (pthread_create(&thread, &attr, resolve_thread, r)) {
        g_resolves = r->next;
        pthread_mutex_unlock(&g_table_lock);
        free(r);
        pthread_attr_destroy(&attr);
        return fail(value, 10055);
    }
    uint32_t rid = r->id;
    pthread_mutex_unlock(&g_table_lock);
    pthread_attr_destroy(&attr);
    *value = rid;
    return MIME_HC_STATUS_OK;
}

static uint64_t net_answer(MimeVm *vm, uint64_t id, uint64_t pa, uint64_t max, uint64_t *value)
{
    pthread_mutex_lock(&g_table_lock);
    NetResolve **p = &g_resolves;
    while (*p && (*p)->id != id)
        p = &(*p)->next;
    NetResolve *r = *p;
    if (!r) {
        pthread_mutex_unlock(&g_table_lock);
        return MIME_HC_STATUS_NOT_FOUND;
    }
    if (!r->done) {
        pthread_mutex_unlock(&g_table_lock);
        return fail(value, 10035);
    }
    *p = r->next;
    pthread_mutex_unlock(&g_table_lock);

    uint64_t status = MIME_HC_STATUS_OK;
    if (r->error) {
        status = fail(value, r->error);
    } else {
        uint64_t n = r->count < max ? r->count : max;
        MimeNetAddr *out = n ? mime_vm_phys_array_rw(vm, pa, (size_t)n, sizeof(MimeNetAddr)) : nullptr;
        if (n && !out) {
            status = MIME_HC_STATUS_INVALID;
        } else {
            if (n)
                memcpy(out, r->addrs, n * sizeof(MimeNetAddr));
            *value = n;
        }
    }
    free(r);
    return status;
}

static uint8_t prefix_bits(const struct sockaddr *mask)
{
    if (!mask)
        return 0;
    const uint8_t *b;
    size_t len;
    if (mask->sa_family == AF_INET6) {
        b = (const uint8_t *)&((const struct sockaddr_in6 *)mask)->sin6_addr;
        len = 16;
    } else {
        b = (const uint8_t *)&((const struct sockaddr_in *)mask)->sin_addr;
        len = 4;
    }
    uint8_t bits = 0;
    for (size_t i = 0; i < len; i++)
        bits += (uint8_t)__builtin_popcount(b[i]);
    return bits;
}

static uint64_t net_interfaces(MimeVm *vm, uint64_t pa, uint64_t max, uint64_t *value)
{
    MimeNetInterface *out = max ? mime_vm_phys_array_rw(vm, pa, (size_t)max, sizeof(MimeNetInterface)) : nullptr;
    if (max && !out)
        return MIME_HC_STATUS_INVALID;
    struct ifaddrs *list;
    if (getifaddrs(&list) < 0)
        return fail_errno(value);
    uint64_t n = 0;
    for (struct ifaddrs *ifa = list; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || (ifa->ifa_addr->sa_family != AF_INET && ifa->ifa_addr->sa_family != AF_INET6))
            continue;
        if (atomic_load_explicit(&g_offline, memory_order_acquire) && !(ifa->ifa_flags & IFF_LOOPBACK))
            continue;
        if (n < max) {
            MimeNetInterface *e = &out[n];
            memset(e, 0, sizeof(*e));
            strlcpy(e->name, ifa->ifa_name, sizeof(e->name));
            e->index = if_nametoindex(ifa->ifa_name);
            if (ifa->ifa_flags & IFF_UP)
                e->flags |= MIME_NET_IF_UP;
            if (ifa->ifa_flags & IFF_LOOPBACK)
                e->flags |= MIME_NET_IF_LOOPBACK;
            if (ifa->ifa_flags & IFF_BROADCAST)
                e->flags |= MIME_NET_IF_BROADCAST;
            if (ifa->ifa_flags & IFF_MULTICAST)
                e->flags |= MIME_NET_IF_MULTICAST;
            if (ifa->ifa_flags & IFF_POINTOPOINT)
                e->flags |= MIME_NET_IF_POINTTOPOINT;
            if (ifa->ifa_flags & IFF_RUNNING)
                e->flags |= MIME_NET_IF_RUNNING;
            e->prefix = prefix_bits(ifa->ifa_netmask);
            from_host(ifa->ifa_addr, &e->addr);
            /* the link entry of the same interface has the MTU and the hardware address. */
            for (struct ifaddrs *link = list; link; link = link->ifa_next) {
#ifdef __APPLE__
                if (!link->ifa_addr || link->ifa_addr->sa_family != AF_LINK || strcmp(link->ifa_name, ifa->ifa_name))
                    continue;
                const struct sockaddr_dl *dl = (const struct sockaddr_dl *)link->ifa_addr;
                if (dl->sdl_alen && dl->sdl_alen <= sizeof(e->mac)) {
                    e->mac_length = dl->sdl_alen;
                    memcpy(e->mac, LLADDR(dl), dl->sdl_alen);
                }
                if (link->ifa_data)
                    e->mtu = ((const struct if_data *)link->ifa_data)->ifi_mtu;
#else
                if (!link->ifa_addr || link->ifa_addr->sa_family != AF_PACKET || strcmp(link->ifa_name, ifa->ifa_name))
                    continue;
                const struct sockaddr_ll *ll = (const struct sockaddr_ll *)link->ifa_addr;
                if (ll->sll_halen && ll->sll_halen <= sizeof(e->mac)) {
                    e->mac_length = ll->sll_halen;
                    memcpy(e->mac, ll->sll_addr, ll->sll_halen);
                }
                struct ifreq req;
                memset(&req, 0, sizeof(req));
                mime_strlcpy(req.ifr_name, ifa->ifa_name, sizeof(req.ifr_name));
                int probe = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
                if (probe >= 0) {
                    if (ioctl(probe, SIOCGIFMTU, &req) == 0)
                        e->mtu = (uint32_t)req.ifr_mtu;
                    close(probe);
                }
#endif
                break;
            }
        }
        n++;
    }
    freeifaddrs(list);
    *value = n < max ? n : max;
    return MIME_HC_STATUS_OK;
}

/* ------------------------------------------------------------ discord. */

/* where Discord, its Flatpak and Snap packages and the clients built like it serve discord-ipc-N. */
static const char *const g_ipc_dirs[] = {"", "/app/com.discordapp.Discord", "/app/com.discordapp.DiscordCanary",
                                         "/app/com.discordapp.DiscordPTB", "/app/dev.vencord.Vesktop",
                                         "/snap.discord", "/snap.discord-canary"};

static int ipc_connect(unsigned index, bool probe)
{
    char run[256];
    const char *base = getenv("XDG_RUNTIME_DIR");
    if (!base || !*base) {
        snprintf(run, sizeof(run), "/run/user/%u", (unsigned)getuid());
        base = run;
    }
    char darwin[256] = "";
#ifdef __APPLE__
    /* Discord serves its socket in the user's temporary folder, which the machine's environment may not name. */
    if (confstr(_CS_DARWIN_USER_TEMP_DIR, darwin, sizeof(darwin)) > sizeof(darwin))
        darwin[0] = 0;
#endif
    const char *temps[] = {getenv("TMPDIR"), darwin, getenv("TMP"), getenv("TEMP"), "/tmp"};
    size_t runs = sizeof(g_ipc_dirs) / sizeof(g_ipc_dirs[0]), all = runs + sizeof(temps) / sizeof(temps[0]);
    struct sockaddr_un sa = {.sun_family = AF_UNIX};
    for (size_t i = 0; i < all; i++) {
        const char *dir = i < runs ? base : temps[i - runs];
        const char *sub = i < runs ? g_ipc_dirs[i] : "";
        if (!dir || !*dir)
            continue;
        if ((size_t)snprintf(sa.sun_path, sizeof(sa.sun_path), "%s%s/discord-ipc-%u", dir, sub, index) >= sizeof(sa.sun_path))
            continue;
        struct stat st;
        if (stat(sa.sun_path, &st) != 0 || !S_ISSOCK(st.st_mode))
            continue;
        if (probe)
            return 0;
        /* macOS has no SOCK_CLOEXEC. */
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0)
            return -1;
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0)
            return fd;
        close(fd);
    }
    return -1;
}

static uint64_t net_ipc(MimeVm *vm, uint64_t index, bool probe, uint64_t *value)
{
    if (index > 9)
        return fail(value, 10022);
    if (!probe && !ensure_started(vm))
        return fail(value, 10050);
    int fd = ipc_connect((unsigned)index, probe);
    if (fd < 0)
        return fail(value, 10061); /* WSAECONNREFUSED */
    if (probe)
        return MIME_HC_STATUS_OK;
    prepare_fd(fd, false);
    uint32_t id = add_socket(fd, true, false, false, 0, 0);
    if (!id) {
        close(fd);
        return fail(value, 10024);
    }
    *value = id;
    return MIME_HC_STATUS_OK;
}

/* ------------------------------------------------------------ icmp echoes. */

#define ECHO_PACKET_MAX (8 + 65535 + 128)

static int32_t echo_error(int e)
{
    switch (e) {
    case EMSGSIZE:
        return 10040; /* WSAEMSGSIZE */
    case ENETUNREACH:
        return 10051;
    case EHOSTUNREACH:
        return 10065;
    case EADDRNOTAVAIL:
        return 10049;
    case EAFNOSUPPORT:
        return 10047;
    default:
        return wsa_error(e);
    }
}

static uint16_t icmp_checksum(const uint8_t *p, size_t n)
{
    uint32_t sum = 0;
    for (; n > 1; p += 2, n -= 2)
        sum += (uint32_t)p[0] << 8 | p[1];
    if (n)
        sum += (uint32_t)p[0] << 8;
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

/*
 * an unprivileged datagram socket of icmp, which linux allows to the groups of net.ipv4.ping_group_range and macos to
 * everyone. linux picks the identifier and reports icmp errors about the echo through the error queue.
 */
static uint64_t net_echo(MimeVm *vm, uint64_t pa, uint64_t data_pa, uint64_t len, uint64_t *value)
{
    if (len > 65535)
        return MIME_HC_STATUS_INVALID;
    const MimeNetEcho *e = pa ? mime_vm_phys_ro(vm, pa, sizeof(MimeNetEcho)) : nullptr;
    const uint8_t *data = len ? mime_vm_phys_ro(vm, data_pa, (size_t)len) : (const uint8_t *)"";
    if (!e || !data)
        return MIME_HC_STATUS_INVALID;
    struct sockaddr_storage to, from;
    socklen_t to_len, from_len;
    if (!to_host(&e->destination, &to, &to_len))
        return fail(value, 10047);
    if (!reachable(&to))
        return fail(value, 10051);
    if (!ensure_started(vm))
        return fail(value, 10050);
    bool v6 = to.ss_family == AF_INET6;
    int fd = socket(to.ss_family, SOCK_DGRAM, v6 ? IPPROTO_ICMPV6 : IPPROTO_ICMP);
    if (fd < 0)
        return fail(value, echo_error(errno));
    prepare_fd(fd, false);
    int on = 1, ttl = e->ttl;
    if (v6) {
        setsockopt(fd, IPPROTO_IPV6, IPV6_RECVHOPLIMIT, &on, sizeof(on));
#ifndef __APPLE__
        setsockopt(fd, IPPROTO_IPV6, IPV6_RECVERR, &on, sizeof(on));
#endif
        if (ttl)
            setsockopt(fd, IPPROTO_IPV6, IPV6_UNICAST_HOPS, &ttl, sizeof(ttl));
    } else {
        setsockopt(fd, IPPROTO_IP, IP_RECVTTL, &on, sizeof(on));
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
#ifdef __APPLE__
        int df = (e->flags & MIME_NET_ECHO_DONT_FRAGMENT) != 0;
        setsockopt(fd, IPPROTO_IP, IP_DONTFRAG, &df, sizeof(df));
#else
        setsockopt(fd, IPPROTO_IP, IP_RECVTOS, &on, sizeof(on));
        setsockopt(fd, IPPROTO_IP, IP_RECVERR, &on, sizeof(on));
        int pmtu = e->flags & MIME_NET_ECHO_DONT_FRAGMENT ? IP_PMTUDISC_DO : IP_PMTUDISC_DONT;
        setsockopt(fd, IPPROTO_IP, IP_MTU_DISCOVER, &pmtu, sizeof(pmtu));
#endif
        if (ttl)
            setsockopt(fd, IPPROTO_IP, IP_TTL, &ttl, sizeof(ttl));
    }
    if (e->source.family && (!to_host(&e->source, &from, &from_len) || from.ss_family != to.ss_family ||
                             bind(fd, (struct sockaddr *)&from, from_len) < 0)) {
        int32_t error = errno == EADDRNOTAVAIL || from.ss_family != to.ss_family ? 10049 : echo_error(errno);
        close(fd);
        return fail(value, error);
    }
    uint8_t small[2048];
    uint8_t *p = 8 + len <= sizeof(small) ? small : malloc(8 + (size_t)len);
    if (!p) {
        close(fd);
        return fail(value, 10055);
    }
    uint16_t id = (uint16_t)(getpid() ^ (fd << 4) ^ e->sequence);
    p[0] = v6 ? 128 : 8;
    p[1] = 0;
    p[2] = p[3] = 0;
    p[4] = (uint8_t)(id >> 8);
    p[5] = (uint8_t)id;
    p[6] = (uint8_t)(e->sequence >> 8);
    p[7] = (uint8_t)e->sequence;
    memcpy(p + 8, data, len);
    /* the kernel sums icmpv6 itself; linux sums icmp too, macos takes ours. */
    if (!v6) {
        uint16_t sum = icmp_checksum(p, 8 + len);
        p[2] = (uint8_t)(sum >> 8);
        p[3] = (uint8_t)sum;
    }
    ssize_t sent = sendto(fd, p, 8 + len, 0, (struct sockaddr *)&to, to_len);
    int send_err = errno;
    if (p != small)
        free(p);
    if (sent < 0) {
        close(fd);
        return fail(value, echo_error(send_err));
    }
    uint32_t sid = add_socket(fd, false, !loopback(&to), true, id, e->sequence);
    if (!sid) {
        close(fd);
        return fail(value, 10024);
    }
    *value = sid;
    return MIME_HC_STATUS_OK;
}

static void echo_control(struct msghdr *msg, MimeNetEchoReply *r, bool *icmp_error)
{
    for (struct cmsghdr *c = CMSG_FIRSTHDR(msg); c; c = CMSG_NXTHDR(msg, c)) {
        if (c->cmsg_level == IPPROTO_IP && (c->cmsg_type == IP_TTL || c->cmsg_type == IP_RECVTTL)) {
            int ttl = 0;
            memcpy(&ttl, CMSG_DATA(c), c->cmsg_len >= CMSG_LEN(sizeof(int)) ? sizeof(int) : 1);
            r->ttl = (uint8_t)ttl;
        } else if (c->cmsg_level == IPPROTO_IPV6 && c->cmsg_type == IPV6_HOPLIMIT) {
            int hops = 0;
            memcpy(&hops, CMSG_DATA(c), sizeof(hops));
            r->ttl = (uint8_t)hops;
        }
#ifndef __APPLE__
        else if (c->cmsg_level == IPPROTO_IP && c->cmsg_type == IP_TOS) {
            r->tos = *(const uint8_t *)CMSG_DATA(c);
        } else if ((c->cmsg_level == IPPROTO_IP && c->cmsg_type == IP_RECVERR) ||
                   (c->cmsg_level == IPPROTO_IPV6 && c->cmsg_type == IPV6_RECVERR)) {
            const struct sock_extended_err *ee = (const struct sock_extended_err *)CMSG_DATA(c);
            if (ee->ee_origin == SO_EE_ORIGIN_ICMP || ee->ee_origin == SO_EE_ORIGIN_ICMP6) {
                *icmp_error = true;
                r->error = 1;
                r->type = ee->ee_type;
                r->code = ee->ee_code;
                from_host(SO_EE_OFFENDER(ee), &r->from);
            }
        }
#endif
    }
}

/* the answer of an echo: its reply, or an icmp error a router or the destination sent about it. */
static uint64_t net_echo_reply(MimeVm *vm, NetSocket *s, uint64_t pa, uint64_t data_pa, uint64_t max, uint64_t *value)
{
    MimeNetEchoReply *r = pa ? mime_vm_phys_rw(vm, pa, sizeof(MimeNetEchoReply)) : nullptr;
    uint8_t *data = max ? mime_vm_phys_rw(vm, data_pa, (size_t)max) : nullptr;
    if (!r || (max && !data) || !s->echo)
        return MIME_HC_STATUS_INVALID;
    uint8_t *pkt = malloc(ECHO_PACKET_MAX);
    if (!pkt)
        return fail(value, 10055);
    uint64_t status = MIME_HC_STATUS_OK;
    struct sockaddr_storage ss;
    union {
        struct cmsghdr align;
        char bytes[512];
    } control;
    struct iovec iov = {pkt, ECHO_PACKET_MAX};
    struct msghdr msg;
#ifndef __APPLE__
    for (;;) {
        memset(&msg, 0, sizeof(msg));
        memset(r, 0, sizeof(*r));
        msg.msg_name = &ss;
        msg.msg_namelen = sizeof(ss);
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = control.bytes;
        msg.msg_controllen = sizeof(control.bytes);
        if (recvmsg(s->fd, &msg, MSG_ERRQUEUE) < 0)
            break;
        bool icmp_error = false;
        echo_control(&msg, r, &icmp_error);
        if (icmp_error) {
            *value = 0;
            goto out;
        }
    }
#endif
    for (;;) {
        memset(&msg, 0, sizeof(msg));
        memset(r, 0, sizeof(*r));
        memset(&ss, 0, sizeof(ss));
        msg.msg_name = &ss;
        msg.msg_namelen = sizeof(ss);
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = control.bytes;
        msg.msg_controllen = sizeof(control.bytes);
        ssize_t n = recvmsg(s->fd, &msg, 0);
        if (n < 0) {
            /* linux also reports a queued icmp error here once, the error queue has it. */
            if (errno == EWOULDBLOCK || errno == EINTR || errno == EHOSTUNREACH || errno == ENETUNREACH ||
                errno == ECONNREFUSED || errno == EMSGSIZE || errno == EPROTO)
                status = fail(value, 10035);
            else
                status = fail(value, echo_error(errno));
            goto out;
        }
        bool icmp_error = false;
        echo_control(&msg, r, &icmp_error);
        const uint8_t *p = pkt;
        bool v6 = ss.ss_family == AF_INET6;
#ifdef __APPLE__
        /* macos hands icmp datagrams over with their ip header, and icmp errors as datagrams of their own. */
        if (!v6) {
            if (n < 20)
                continue;
            size_t ihl = (size_t)(p[0] & 15) * 4;
            r->tos = p[1];
            r->ttl = p[8];
            if ((size_t)n < ihl + 8)
                continue;
            p += ihl;
            n -= (ssize_t)ihl;
        }
        uint8_t kind = p[0];
        bool error = v6 ? kind < 128 : kind == 3 || kind == 4 || kind == 11 || kind == 12;
        if (error) {
            /* the original echo follows the error header, behind its own ip header for ipv4. */
            const uint8_t *orig = p + 8;
            ssize_t left = n - 8;
            if (!v6 && left >= 20) {
                size_t ihl = (size_t)(orig[0] & 15) * 4;
                orig += ihl;
                left -= (ssize_t)ihl;
            } else if (v6) {
                orig += 40;
                left -= 40;
            }
            if (left < 8 || (orig[4] << 8 | orig[5]) != s->echo_id || (orig[6] << 8 | orig[7]) != s->echo_sequence)
                continue;
            r->error = 1;
            r->type = kind;
            r->code = p[1];
            from_host((struct sockaddr *)&ss, &r->from);
            *value = 0;
            goto out;
        }
        if (n < 8 || (p[4] << 8 | p[5]) != s->echo_id)
            continue;
#else
        if (icmp_error) {
            *value = 0;
            goto out;
        }
#endif
        if (n < 8 || p[0] != (v6 ? 129 : 0) || (p[6] << 8 | p[7]) != s->echo_sequence)
            continue;
        uint32_t size = (uint32_t)(n - 8);
        uint32_t copy = size < max ? size : (uint32_t)max;
        if (copy)
            memcpy(data, p + 8, copy);
        r->size = size;
        from_host((struct sockaddr *)&ss, &r->from);
        *value = copy;
        goto out;
    }
out:
    free(pkt);
    return status;
}

/* ------------------------------------------------------------ dispatch. */

#ifdef __linux__
static bool privileged_port(const struct sockaddr_storage *ss)
{
    uint16_t port = 0;
    if (ss->ss_family == AF_INET)
        port = ntohs(((const struct sockaddr_in *)ss)->sin_port);
    else if (ss->ss_family == AF_INET6)
        port = ntohs(((const struct sockaddr_in6 *)ss)->sin6_port);
    return port >= 1 && port < 1024;
}

static void *bind_thread(void *arg)
{
    NetBind *b = arg;
    int err = mime_net_privileged_bind(b->fd, &b->ss, (uint32_t)b->sl, b->stream, b->pid, b->process);
    close(b->fd);
    pthread_mutex_lock(&g_bind_lock);
    b->fd = -1;
    {
        NetSocket *owner = sock_get(b->sock_id);
        b->error = err ? wsa_error(err) : (owner ? 0 : 10038);
        sock_put(owner);
    }
    b->done = true;
    pthread_mutex_unlock(&g_bind_lock);
    mime_vm_raise_irq(g_vm, MIME_IRQ_NET);
    return nullptr;
}

static uint64_t start_privileged_bind(MimeVm *vm, NetSocket *s, uint64_t sock_id, const struct sockaddr_storage *ss,
                                      socklen_t sl, uint64_t pid, uint64_t name_pa, uint64_t name_len, uint64_t *value)
{
    int dup_fd = fcntl(s->fd, F_DUPFD_CLOEXEC, 0);
    if (dup_fd < 0)
        return fail(value, 10013);
    NetBind *b = calloc(1, sizeof(*b));
    if (!b) {
        close(dup_fd);
        return fail(value, 10055);
    }
    b->sock_id = sock_id;
    b->fd = dup_fd;
    b->stream = s->stream;
    b->pid = (uint32_t)pid;
    b->ss = *ss;
    b->sl = sl;
    if (name_pa && name_len) {
        size_t copy = name_len < sizeof(b->process) - 1 ? (size_t)name_len : sizeof(b->process) - 1;
        const char *name = mime_vm_phys(vm, name_pa, copy);
        if (name) {
            memcpy(b->process, name, copy);
            b->process[copy] = 0;
        }
    }
    if (!++g_next_bind)
        g_next_bind = 1;
    b->id = g_next_bind;
    b->next = g_binds;
    g_binds = b;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t thread;
    if (pthread_create(&thread, &attr, bind_thread, b)) {
        g_binds = b->next;
        close(dup_fd);
        free(b);
        pthread_attr_destroy(&attr);
        return fail(value, 10055);
    }
    pthread_attr_destroy(&attr);
    *value = b->id;
    return MIME_HC_STATUS_PENDING;
}

static uint64_t net_bind_result(uint64_t id, uint64_t *value)
{
    NetBind **p = &g_binds;
    while (*p && (*p)->id != id)
        p = &(*p)->next;
    NetBind *b = *p;
    if (!b)
        return MIME_HC_STATUS_NOT_FOUND;
    if (!b->done)
        return MIME_HC_STATUS_PENDING;
    *p = b->next;
    int32_t error = b->error;
    free(b);
    return error ? fail(value, error) : MIME_HC_STATUS_OK;
}
#endif

uint64_t mime_net_hcall(MimeVm *vm, uint64_t nr, uint64_t regs[8])
{
    uint64_t value = 0, status = MIME_HC_STATUS_OK;
    NetSocket *s = nullptr;

    switch (nr) {
    case MIME_HC_NET_CONFIG:
        status = mime_net_config(vm, regs[1], regs[2], &value);
        break;
    case MIME_HC_NET_SOCKET:
        status = net_socket(vm, regs[1], regs[2], regs[3], &value);
        break;
    case MIME_HC_NET_CLOSE:
        if (!close_socket_id(regs[1]))
            status = fail(&value, 10038); /* WSAENOTSOCK */
        break;
    case MIME_HC_NET_BIND: {
        s = sock_get(regs[1]);
        if (!s) {
            status = fail(&value, 10038);
            break;
        }
        const MimeNetAddr *a = guest_addr_ro(vm, regs[2]);
        struct sockaddr_storage ss;
        socklen_t sl;
        if (!a)
            status = MIME_HC_STATUS_INVALID;
        else if (!to_host(a, &ss, &sl))
            status = fail(&value, 10047);
        else if (!unspecified(&ss) && !reachable(&ss))
            status = fail(&value, 10049); /* WSAEADDRNOTAVAIL, the addresses of the network went away. */
        else if (bind(s->fd, (struct sockaddr *)&ss, sl) < 0) {
#ifdef __linux__
            if (errno == EACCES && privileged_port(&ss))
                status = start_privileged_bind(vm, s, regs[1], &ss, sl, regs[3], regs[4], regs[5], &value);
            else
#endif
                status = fail_errno(&value);
        }
        break;
    }
    case MIME_HC_NET_LISTEN:
        s = sock_get(regs[1]);
        if (!s) {
            status = fail(&value, 10038);
            break;
        }
        if (listen(s->fd, (int)(regs[2] > 4096 ? 4096 : regs[2])) < 0)
            status = fail_errno(&value);
        else
            atomic_store_explicit(&s->listening, true, memory_order_release);
        break;
    case MIME_HC_NET_CONNECT: {
        s = sock_get(regs[1]);
        if (!s) {
            status = fail(&value, 10038);
            break;
        }
        const MimeNetAddr *a = guest_addr_ro(vm, regs[2]);
        struct sockaddr_storage ss;
        socklen_t sl;
        if (!a) {
            status = MIME_HC_STATUS_INVALID;
        } else if (!s->stream && a->family == 0) {
            /* Windows UDP disconnect via AF_UNSPEC. */
            struct sockaddr sa = {.sa_family = AF_UNSPEC};
            int r = connect(s->fd, &sa, sizeof(sa));
            if (r == 0 || errno == EAFNOSUPPORT)
                atomic_store_explicit(&s->remote, false, memory_order_release);
            else
                status = fail_errno(&value);
        } else if (!to_host(a, &ss, &sl)) {
            status = fail(&value, 10047);
        } else if (atomic_load_explicit(&s->severed, memory_order_acquire)) {
            status = fail(&value, 10053);
        } else if (!reachable(&ss)) {
            status = fail(&value, 10051);
        } else {
            int r = connect(s->fd, (struct sockaddr *)&ss, sl);
            if (r == 0 || errno == EINPROGRESS)
                atomic_store_explicit(&s->remote, !loopback(&ss), memory_order_release);
            if (r < 0)
                status = fail_errno(&value);
        }
        break;
    }
    case MIME_HC_NET_ACCEPT: {
        s = sock_get(regs[1]);
        if (!s) {
            status = fail(&value, 10038);
            break;
        }
        MimeNetAddr *a = guest_addr_rw(vm, regs[2]);
        struct sockaddr_storage ss;
        int fd;
        for (;;) {
            socklen_t sl = sizeof(ss);
            fd = accept(s->fd, (struct sockaddr *)&ss, &sl);
            /* offline, connections from other hosts are refused. */
            if (fd < 0 || reachable(&ss))
                break;
            close(fd);
        }
        if (fd < 0) {
            status = fail_errno(&value);
            break;
        }
        prepare_fd(fd, true);
        uint32_t cid = add_socket(fd, true, !loopback(&ss), false, 0, 0);
        if (!cid) {
            close(fd);
            status = fail(&value, 10024);
            break;
        }
        if (a)
            from_host((struct sockaddr *)&ss, a);
        value = cid;
        break;
    }
    case MIME_HC_NET_SEND:
        s = sock_get(regs[1]);
        status = s ? net_send(vm, s, regs[2], regs[3], regs[4], regs[5], &value) : fail(&value, 10038);
        break;
    case MIME_HC_NET_RECV:
        s = sock_get(regs[1]);
        status = s ? net_recv(vm, s, regs[2], regs[3], regs[4], regs[5], regs[6], &value) : fail(&value, 10038);
        break;
    case MIME_HC_NET_SEND_IOV:
        s = sock_get(regs[1]);
        status = s ? net_send_iov(vm, s, regs[2], regs[3], regs[4], regs[5], &value) : fail(&value, 10038);
        break;
    case MIME_HC_NET_RECV_IOV:
        s = sock_get(regs[1]);
        status = s ? net_recv_iov(vm, s, regs[2], regs[3], regs[4], regs[5], regs[6], &value) : fail(&value, 10038);
        break;
    case MIME_HC_NET_SHUTDOWN: {
        s = sock_get(regs[1]);
        if (!s) {
            status = fail(&value, 10038);
            break;
        }
        int how = regs[2] == 0 ? SHUT_RD : regs[2] == 1 ? SHUT_WR : SHUT_RDWR;
        if (shutdown(s->fd, how) < 0)
            status = fail_errno(&value);
        break;
    }
    case MIME_HC_NET_NAME: {
        s = sock_get(regs[1]);
        if (!s) {
            status = fail(&value, 10038);
            break;
        }
        MimeNetAddr *a = guest_addr_rw(vm, regs[3]);
        struct sockaddr_storage ss;
        socklen_t sl = sizeof(ss);
        memset(&ss, 0, sizeof(ss));
        int r = regs[2] ? getpeername(s->fd, (struct sockaddr *)&ss, &sl) : getsockname(s->fd, (struct sockaddr *)&ss, &sl);
        if (!a)
            status = MIME_HC_STATUS_INVALID;
        else if (r < 0)
            status = fail_errno(&value);
        else
            from_host((struct sockaddr *)&ss, a);
        break;
    }
    case MIME_HC_NET_OPTION:
        s = sock_get(regs[1]);
        status = s ? net_option(s, regs[2], regs[3] != 0, regs[4], &value) : fail(&value, 10038);
        break;
    case MIME_HC_NET_POLL:
        status = net_poll(vm, regs[1], regs[2], regs[3] != 0, &value);
        break;
    case MIME_HC_NET_EVENTS:
        status = net_events(vm, regs[1], regs[2], &value);
        break;
    case MIME_HC_NET_RESOLVE:
        status = net_resolve(vm, regs[1], regs[2], regs[3], &value);
        break;
    case MIME_HC_NET_ANSWER:
        status = net_answer(vm, regs[1], regs[2], regs[3], &value);
        break;
    case MIME_HC_NET_INTERFACES:
        status = net_interfaces(vm, regs[1], regs[2], &value);
        break;
    case MIME_HC_NET_IPC:
        status = net_ipc(vm, regs[1], regs[2] != 0, &value);
        break;
    case MIME_HC_NET_ECHO:
        status = net_echo(vm, regs[1], regs[2], regs[3], &value);
        break;
    case MIME_HC_NET_ECHO_REPLY:
        s = sock_get(regs[1]);
        status = s ? net_echo_reply(vm, s, regs[2], regs[3], regs[4], &value) : fail(&value, 10038);
        break;
    case MIME_HC_NET_BIND_RESULT:
#ifdef __linux__
        status = net_bind_result(regs[1], &value);
#else
        status = MIME_HC_STATUS_UNSUPPORTED;
#endif
        break;
    default:
        status = MIME_HC_STATUS_UNSUPPORTED;
        break;
    }
    sock_put(s);
    regs[1] = value;
    return status;
}

bool mime_net_offline(void)
{
    return atomic_load_explicit(&g_offline, memory_order_acquire);
}

/* going offline aborts the connections to other hosts, as a network that goes away does. */
void mime_net_set_offline(bool offline)
{
    atomic_store_explicit(&g_offline, offline, memory_order_release);
    NetSocket *to_shut[NET_SLOTS];
    uint32_t shut_count = 0;
    bool raise = false;

    pthread_mutex_lock(&g_table_lock);
    MimeVm *vm = g_vm;
    neg_cache_clear();
    for (uint32_t i = 0; offline && g_kq >= 0 && i < NET_SLOTS; i++) {
        NetSocket *s = g_slots[i].sock;
        if (!s || !s->stream || !atomic_load_explicit(&s->remote, memory_order_acquire) ||
            atomic_load_explicit(&s->severed, memory_order_acquire))
            continue;
        atomic_store_explicit(&s->severed, true, memory_order_release);
        atomic_fetch_add_explicit(&s->refs, 1, memory_order_relaxed);
        to_shut[shut_count++] = s;
        if (!s->queued && push_ring_locked(s->id)) {
            s->queued = true;
            raise = true;
        }
    }
    pthread_mutex_unlock(&g_table_lock);

    for (uint32_t i = 0; i < shut_count; i++) {
        shutdown(to_shut[i]->fd, SHUT_RDWR);
        sock_put(to_shut[i]);
    }
    if (raise && vm)
        mime_vm_raise_irq(vm, MIME_IRQ_NET);
}

void mime_net_close_all(void)
{
    NetSocket *to_close[NET_SLOTS];
    uint32_t close_count = 0;
    pthread_mutex_lock(&g_table_lock);
    neg_cache_clear();
    if (g_kq < 0) {
        pthread_mutex_unlock(&g_table_lock);
        return;
    }
    atomic_store_explicit(&g_started, false, memory_order_release);
    for (uint32_t i = 0; i < NET_SLOTS; i++) {
        NetSocket *s = g_slots[i].sock;
        if (s) {
            g_slots[i].sock = nullptr;
            atomic_store_explicit(&s->closed, true, memory_order_release);
            to_close[close_count++] = s;
        }
    }
    g_ring_head = g_ring_tail = 0;
#ifdef __APPLE__
    struct kevent ev;
    EV_SET(&ev, 0, EVFILT_USER, 0, NOTE_TRIGGER, 0, nullptr);
    kevent(g_kq, &ev, 1, nullptr, 0, nullptr);
#else
    uint64_t one = 1;
    if (write(g_stop_fd, &one, sizeof(one)) < 0)
        mime_warn("cannot stop the network watch");
    int stop_fd = g_stop_fd;
#endif
    int kq = g_kq;
    pthread_t thread = g_thread;
    pthread_mutex_unlock(&g_table_lock);

    pthread_join(thread, nullptr);
    for (uint32_t i = 0; i < close_count; i++)
        sock_put(to_close[i]);

    pthread_mutex_lock(&g_table_lock);
    close(kq);
    g_kq = -1;
#ifndef __APPLE__
    close(stop_fd);
    g_stop_fd = -1;
#endif
    pthread_mutex_unlock(&g_table_lock);
#ifdef __linux__
    mime_net_privileged_bind_shutdown();
#endif
}
