/* host filesystem device. guest volumes map to host directories; mimefs forwards IRPs here. */
#include "vmm.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#ifdef __APPLE__
#include <sys/mount.h>
#else
#include <linux/openat2.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#endif
#ifdef __linux__
#include <liburing.h>
#include <linux/fiemap.h>
#ifndef STATX_BASIC_STATS
#include <linux/stat.h>
#endif
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/sysmacros.h>
#include <sys/uio.h>
#ifndef FS_IOC_FIEMAP
#define FS_IOC_FIEMAP _IOWR('f', 11, struct fiemap)
#endif
#endif
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#define FILE_SUPERSEDED 0
#define FILE_OPENED 1
#define FILE_CREATED 2
#define FILE_OVERWRITTEN 3

#define FILE_ATTRIBUTE_READONLY 0x01
#define FILE_ATTRIBUTE_HIDDEN 0x02
#define FILE_ATTRIBUTE_SYSTEM 0x04
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_REPARSE_POINT 0x400
#define FILE_ATTRIBUTE_ARCHIVE 0x20
#define FILE_ATTRIBUTE_NORMAL 0x80
#define FILE_ATTRIBUTE_SPARSE_FILE 0x200u

static uint64_t errno_status(int err)
{
    switch (err) {
    case ENOENT: return MIME_HC_STATUS_NOT_FOUND;
    case EACCES:
    case EPERM:
    case EROFS:
    case EXDEV:
    case ELOOP: return MIME_HC_STATUS_ACCESS_DENIED;
    case EEXIST: return MIME_HC_STATUS_EXISTS;
    case ENOTDIR: return MIME_HC_STATUS_NOT_DIRECTORY;
    case EISDIR: return MIME_HC_STATUS_IS_DIRECTORY;
    case ENOMEM: return MIME_HC_STATUS_NO_MEMORY;
    case ENOTEMPTY: return MIME_HC_STATUS_NOT_EMPTY;
    default: return MIME_HC_STATUS_IO_ERROR;
    }
}

uint64_t mime_fs_status_of(int err)
{
    return errno_status(err);
}

static uint64_t flush_fd(int fd)
{
    int result;
    do {
        result = fsync(fd);
    } while (result != 0 && errno == EINTR);
    return result == 0 ? MIME_HC_STATUS_OK : errno_status(errno);
}

static uint64_t flush_parent(const char *path)
{
    char parent[MIME_PATH_MAX];
    mime_strlcpy(parent, path, sizeof(parent));
    char *slash = strrchr(parent, '/');
    if (!slash)
        return MIME_HC_STATUS_INVALID;
    if (slash == parent)
        slash++;
    *slash = 0;
    int fd = open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return errno_status(errno);
    uint64_t status = flush_fd(fd);
    close(fd);
    return status;
}

/*
 * avoid access-time updates, which can wait for journal commits during reads and directory scans. one
 * database flush stalled Helium startup file calls for 4 to 16 ms. only the file owner can use this flag;
 * other callers fall back to plain open.
 */
static int open_quiet(const char *path, int flags, mode_t mode)
{
#ifdef O_NOATIME
    int fd = open(path, flags | O_NOATIME, mode);
    if (fd >= 0 || errno != EPERM)
        return fd;
#endif
    return open(path, flags, mode);
}

static DIR *opendir_quiet(const char *path)
{
    int fd = open_quiet(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
    DIR *dir = fd < 0 ? nullptr : fdopendir(fd);
    if (fd >= 0 && !dir)
        close(fd);
    return dir;
}

static struct timespec filetime_to_ts(uint64_t filetime)
{
    uint64_t ticks = filetime;
    /* a time before 1970 is the start of it. */
    if (ticks < 11644473600ull * 10000000ull)
        ticks = 11644473600ull * 10000000ull;
    ticks -= 11644473600ull * 10000000ull;
    return (struct timespec){.tv_sec = (time_t)(ticks / 10000000ull), .tv_nsec = (long)(ticks % 10000000ull) * 100};
}

/* names windows keeps both hidden and system, which no unix file mode says. */
static bool system_name(const char *path, const char *name)
{
    static const char *const names[] = {"$Recycle.Bin", "System Volume Information", "Documents and Settings",
                                        "pagefile.sys", "hiberfil.sys", "swapfile.sys", "DumpStack.log.tmp",
                                        "Application Data", "Local Settings", "My Documents", "My Music",
                                        "My Pictures", "My Videos", "NetHood", "PrintHood", "Recent", "SendTo",
                                        "Templates", "Start Menu", "Cookies", "All Users", "Default User", "Default"};
    static const char config[] = "Windows/System32/config";
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (!strcasecmp(name, names[i]))
            return true;
    /* the hive folder is hidden too, and only that one is called config. */
    size_t length = strlen(path), tail = sizeof(config) - 1;
    return length > tail && !strcasecmp(path + length - tail, config);
}

static void fill_info(const MimeFsStat *s, const char *path, int fd, const char *name, MimeFsInfo *info)
{
    const struct stat *st = &s->st;
    memset(info, 0, sizeof(*info));
    bool dir = S_ISDIR(st->st_mode);
    MimeFsTimes times;
    mime_fs_times(path, fd, s, &times);
    info->size = dir ? 0 : (uint64_t)st->st_size;
    info->allocation_size = dir ? 0 : (uint64_t)st->st_blocks * 512;
    info->creation_time = times.creation;
    info->access_time = times.access;
    info->write_time = times.write;
    info->change_time = times.change;
    info->file_id = (uint64_t)st->st_ino;
    /* a directory is one name on ntfs, where the host counts the entries that point back to it. */
    info->links = dir ? 1 : (uint32_t)st->st_nlink;
    uint32_t attrs = dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
    if (S_ISLNK(st->st_mode)) {
        /* a link has no data of its own, and the permissions of a host link are not its own to give. */
        bool linked_dir = false;
        uint32_t tag = MIME_REPARSE_TAG_SYMLINK;
        mime_fs_link_kind(path, &tag, &linked_dir);
        info->size = info->allocation_size = 0;
        info->links = 1;
        info->reparse_tag = tag;
        attrs = FILE_ATTRIBUTE_REPARSE_POINT | (linked_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE);
    } else if (!(st->st_mode & S_IWUSR)) {
        attrs |= FILE_ATTRIBUTE_READONLY;
    }
    /* what the guest set stands, and with it a file is archived only when the guest said so. */
    if (times.has_attributes && !S_ISLNK(st->st_mode))
        attrs = (attrs & ~(uint32_t)FILE_ATTRIBUTE_ARCHIVE) | (times.attributes & (dir ? ~0u : ~(uint32_t)FILE_ATTRIBUTE_READONLY));
    if (name && name[0] == '.' && strcmp(name, ".") != 0 && strcmp(name, "..") != 0)
        attrs |= FILE_ATTRIBUTE_HIDDEN;
    if (name && system_name(path, name))
        attrs |= FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
    info->attributes = attrs;
}

/*
 * resolve missing path components case-insensitively below the volume root. the first component with no
 * matching directory entry stays as written for creation.
 */
static void match_case(char *path, size_t root_length)
{
    struct stat st;
    if (lstat(path, &st) == 0)
        return;
    char *component = path + root_length;
    while (*component == '/')
        component++;
    while (*component) {
        char *end = strchr(component, '/');
        if (end)
            *end = 0;
        bool found = lstat(path, &st) == 0;
        if (!found) {
            char *dir_end = component - 1;
            *dir_end = 0;
            const char *dir_path = dir_end == path ? "/" : path;
            char spelling[256];
            bool known;
            found = strlen(component) < sizeof(spelling) && mime_dir_spelling(dir_path, component, spelling, &known);
            if (found) {
                memcpy(component, spelling, strlen(component));
            } else if (!known || strlen(component) >= sizeof(spelling)) {
                DIR *dir = opendir_quiet(dir_path);
                struct dirent *e;
                while (dir && (e = readdir(dir))) {
                    if (strlen(e->d_name) == strlen(component) && mime_names_same(e->d_name, component)) {
                        memcpy(component, e->d_name, strlen(component));
                        found = true;
                        break;
                    }
                }
                if (dir)
                    closedir(dir);
            }
            *dir_end = '/';
        }
        if (end)
            *end = '/';
        if (!found || !end)
            return;
        component = end + 1;
    }
}

void mime_fs_match_case(char *path, size_t root_length)
{
    match_case(path, root_length);
}

/* converts a guest volume path to a host path, refusing to escape the volume. */
static bool host_path(MimeVm *vm, uint32_t volume, const uint16_t *path, uint32_t chars, char *out, size_t out_size)
{
    char root[MIME_PATH_MAX];
    if (!mime_fs_volume_root(vm, volume, root, sizeof(root)))
        return false;

    char utf8[MIME_PATH_MAX * 2];
    mime_utf16_to_utf8(utf8, sizeof(utf8), path, chars);

    /* split into components, normalising separators, '.' and '..'. */
    char *components[256];
    int depth = 0;
    char *save = nullptr;
    for (char *p = utf8; *p; p++) {
        if (*p == '\\')
            *p = '/';
    }
    for (char *tok = strtok_r(utf8, "/", &save); tok; tok = strtok_r(nullptr, "/", &save)) {
        if (strcmp(tok, ".") == 0)
            continue;
        if (strcmp(tok, "..") == 0) {
            if (depth > 0)
                depth--;
            continue;
        }
        if (depth == 256)
            return false;
        components[depth++] = tok;
    }

    size_t n = (size_t)snprintf(out, out_size, "%s", root);
    for (int i = 0; i < depth; i++) {
        n += (size_t)snprintf(out + n, n < out_size ? out_size - n : 0, "/%s", components[i]);
        if (n >= out_size)
            return false;
    }
    if (n == 0)
        snprintf(out, out_size, "/");
    if (depth)
        match_case(out, strlen(root));
    return true;
}

static void sd_memory_forget(const struct stat *st);

/* the registry journal, and the file a new one is written to before it takes the journal's place. */
static bool is_private_registry(MimeVm *vm, const char *path)
{
    const char *name = path + strlen(vm->paths->drive_c);
    return !strcasecmp(name, "/Windows/System32/config/registry.journal") ||
           !strcasecmp(name, "/Windows/System32/config/registry.journal.new");
}

/*
 * Linux file windows use a separate lock: mapping changes can wait a millisecond for all vCPUs, and must not
 * block other file calls. macOS fills windows on demand under the file lock.
 */
#ifdef __linux__
#define WINDOW_LOCK(vm) (&(vm)->window_lock)
#else
#define WINDOW_LOCK(vm) (&(vm)->fs_lock)
#endif

/*
 * vm->fs_lock protects the handle slot table, handle host_path updates, windows and stored descriptors.
 * handles are reference counted via fs_handle_get/fs_handle_put so closing a handle concurrently with
 * in-flight I/O never frees the handle or closes its fd before all active callers finish.
 */
static MimeFsHandle *fs_handle_get(MimeVm *vm, uint64_t h)
{
    MimeFsHandle *fh = nullptr;
    pthread_mutex_lock(&vm->fs_lock);
    if (h && h <= vm->fs_handle_slots) {
        fh = *mime_fs_handle_slot(vm, (uint32_t)(h - 1));
        if (fh)
            atomic_fetch_add_explicit(&fh->refs, 1, memory_order_relaxed);
    }
    pthread_mutex_unlock(&vm->fs_lock);
    return fh;
}

static void dir_stream_free(MimeFsHandle *fh);

static void fs_handle_destroy(MimeVm *vm, MimeFsHandle *fh)
{
    pthread_mutex_destroy(&fh->append_lock);
    if (fh->fd >= 0)
        close(fh->fd);
    if (fh->append_tried && fh->append_fd >= 0)
        close(fh->append_fd);
    if (fh->delete_on_close && fh->host_path) {
        MimeFsStat gone;
        MimeFsTimes times = {};
        bool known = (fh->is_link ? mime_fs_lstat(fh->host_path, &gone) : mime_fs_stat(fh->host_path, &gone)) == 0;
        if (known) {
            mime_fs_times(fh->host_path, -1, &gone, &times);
            pthread_mutex_lock(&vm->fs_lock);
            sd_memory_forget(&gone.st);
            pthread_mutex_unlock(&vm->fs_lock);
        }
        mime_fswatch_self(fh->host_path, MIME_FSWATCH_REMOVE);
        if (fh->is_dir ? rmdir(fh->host_path) != 0 : unlink(fh->host_path) != 0) {
            mime_fswatch_self(fh->host_path, MIME_FSWATCH_UNDO_REMOVE);
        } else if (known) {
            mime_fs_tunnel_add(fh->host_path, times.creation);
            if (gone.st.st_nlink <= 1)
                mime_fs_times_forget(&gone.st);
        }
    }
    free(fh->host_path);
    dir_stream_free(fh);
    free(fh);
}

static void fs_handle_put(MimeVm *vm, MimeFsHandle *fh)
{
    if (!fh)
        return;
    if (atomic_fetch_sub_explicit(&fh->refs, 1, memory_order_acq_rel) == 1)
        fs_handle_destroy(vm, fh);
}

/* snapshots fh->host_path under vm->fs_lock so concurrent fs_rename cannot UAF fh->host_path. */
static bool fs_copy_path(MimeVm *vm, MimeFsHandle *fh, char *out, size_t size)
{
    bool ok = false;
    pthread_mutex_lock(&vm->fs_lock);
    if (fh->host_path) {
        mime_strlcpy(out, fh->host_path, size);
        ok = true;
    }
    pthread_mutex_unlock(&vm->fs_lock);
    return ok;
}

/* a free slot after the last one taken, or a new chunk of them. 0 when a million files are open. */
static uint64_t alloc_handle(MimeVm *vm, MimeFsHandle *fh)
{
    uint64_t h = 0;
    atomic_init(&fh->refs, 1);
    pthread_mutex_init(&fh->append_lock, nullptr);
    pthread_mutex_lock(&vm->fs_lock);
    for (uint32_t n = 0; n < vm->fs_handle_slots; n++) {
        uint32_t i = (vm->fs_handle_next + n) % vm->fs_handle_slots;
        MimeFsHandle **slot = mime_fs_handle_slot(vm, i);
        if (!*slot) {
            *slot = fh;
            h = i + 1;
            break;
        }
    }
    if (!h && vm->fs_handle_slots < MIME_VMM_FS_CHUNK * MIME_VMM_FS_CHUNKS) {
        MimeFsHandle **chunk = calloc(MIME_VMM_FS_CHUNK, sizeof(*chunk));
        if (chunk) {
            vm->fs_handles[vm->fs_handle_slots / MIME_VMM_FS_CHUNK] = chunk;
            chunk[0] = fh;
            h = vm->fs_handle_slots + 1;
            vm->fs_handle_slots += MIME_VMM_FS_CHUNK;
        }
    }
    if (h)
        vm->fs_handle_next = (uint32_t)(h % vm->fs_handle_slots);
    pthread_mutex_unlock(&vm->fs_lock);
    if (!h)
        pthread_mutex_destroy(&fh->append_lock);
    return h;
}

static void free_handle(MimeVm *vm, uint64_t h)
{
    MimeFsHandle *fh = nullptr;
    pthread_mutex_lock(&vm->fs_lock);
    if (h && h <= vm->fs_handle_slots) {
        MimeFsHandle **slot = mime_fs_handle_slot(vm, (uint32_t)(h - 1));
        fh = *slot;
        *slot = nullptr;
    }
    pthread_mutex_unlock(&vm->fs_lock);
    fs_handle_put(vm, fh);
}

/* windows refuses to mark a directory that still has entries for deletion. */
static bool dir_empty(const char *path)
{
    DIR *d = opendir(path);
    if (!d)
        return true;
    struct dirent *e;
    bool empty = true;
    while (empty && (e = readdir(d)))
        empty = !strcmp(e->d_name, ".") || !strcmp(e->d_name, "..");
    closedir(d);
    return empty;
}

/*
 * a write through a handle that keeps a time leaves it as it was. the host moved the write time, and with it the
 * change time, so those are put back, or the change time is made now where only the write time was kept.
 */
static void times_after_write(MimeFsHandle *fh, const char *path, const MimeFsStat *before, const MimeFsTimes *kept)
{
    if (fh->frozen & MIME_FS_TIME_WRITE) {
        struct timespec times[2] = {{.tv_nsec = UTIME_OMIT}, before->st.st_mtim};
        futimens(fh->fd, times);
    }
    if (fh->frozen & MIME_FS_TIME_CHANGE) {
        uint64_t change = kept->change;
        mime_fs_times_set(path, fh->fd, nullptr, &change);
    } else if (fh->frozen & MIME_FS_TIME_WRITE) {
        mime_fs_times_changed(path, fh->fd);
    }
}

/*
 * sets the times and the read only attribute of an open file the way NTFS does. a time that is set stops this
 * handle from updating it with its own writes, and so does a time given as -1 until it is given as -2. a change
 * to the file is a change time of now, unless the handle keeps that or the caller gave one.
 */
static uint64_t fs_set_basic(MimeVm *vm, MimeFsHandle *fh, uint64_t pa)
{
    const MimeFsBasic *basic = mime_vm_phys_ro(vm, pa, sizeof(*basic));
    if (!basic || fh->fd < 0)
        return MIME_HC_STATUS_INVALID;
    char path_buf[MIME_PATH_MAX];
    const char *path = fs_copy_path(vm, fh, path_buf, sizeof(path_buf)) ? path_buf : nullptr;
    MimeFsBasic b = *basic;
    if (fh->is_link) {
        /* a link keeps the times of the host's link and no attributes of its own. */
        if (!path)
            return MIME_HC_STATUS_INVALID;
        struct timespec times[2] = {{.tv_nsec = UTIME_OMIT}, {.tv_nsec = UTIME_OMIT}};
        if (b.mask & MIME_FS_BASIC_ACCESS)
            times[0] = filetime_to_ts(b.access_time);
        if (b.mask & MIME_FS_BASIC_WRITE)
            times[1] = filetime_to_ts(b.write_time);
        if ((b.mask & (MIME_FS_BASIC_ACCESS | MIME_FS_BASIC_WRITE)) &&
            utimensat(AT_FDCWD, path, times, AT_SYMLINK_NOFOLLOW) != 0)
            return errno_status(errno);
        return MIME_HC_STATUS_OK;
    }
    bool change_kept = (fh->frozen & MIME_FS_TIME_CHANGE) || (b.freeze & MIME_FS_TIME_CHANGE);
    bool changed = false;
    if (b.mask & MIME_FS_BASIC_TOUCH) {
        if (!fh->no_access_update)
            mime_fs_touch_access(fh, false);
        b.mask &= ~(uint32_t)MIME_FS_BASIC_TOUCH;
        if (!b.mask && !b.freeze && !b.thaw)
            return MIME_HC_STATUS_OK;
    }
    if (b.mask & (MIME_FS_BASIC_ACCESS | MIME_FS_BASIC_WRITE)) {
        struct timespec times[2] = {{.tv_nsec = UTIME_OMIT}, {.tv_nsec = UTIME_OMIT}};
        if (b.mask & MIME_FS_BASIC_ACCESS)
            times[0] = filetime_to_ts(b.access_time);
        if (b.mask & MIME_FS_BASIC_WRITE)
            times[1] = filetime_to_ts(b.write_time);
        if (futimens(fh->fd, times) != 0)
            return errno_status(errno);
        changed = true;
    }
    /* a directory without write permission cannot have files made in it, which is not what read only means for it. */
    if ((b.mask & MIME_FS_BASIC_READONLY) && !fh->is_dir) {
        struct stat st;
        if (fstat(fh->fd, &st) != 0)
            return errno_status(errno);
        mode_t mode = st.st_mode & 07777;
        if (b.attributes & FILE_ATTRIBUTE_READONLY)
            mode &= ~(mode_t)(S_IWUSR | S_IWGRP | S_IWOTH);
        else
            mode |= S_IWUSR;
        if (mode != (st.st_mode & 07777)) {
            if (fchmod(fh->fd, mode) != 0)
                return errno_status(errno);
            changed = true;
        }
    }
    /* the other attributes are kept beside the times, as the host has none of them. */
    if (b.mask & MIME_FS_BASIC_READONLY) {
        MimeFsStat before;
        MimeFsTimes kept;
        uint32_t wanted = b.attributes & MIME_FS_KEPT_ATTRIBUTES;
        if (!fh->is_dir)
            wanted &= ~(uint32_t)FILE_ATTRIBUTE_READONLY;
        bool known = mime_fs_fstat(fh->fd, &before) == 0;
        if (known)
            mime_fs_times(path, fh->fd, &before, &kept);
        uint32_t current = known && kept.has_attributes ? kept.attributes : fh->is_dir ? 0 : FILE_ATTRIBUTE_ARCHIVE;
        wanted = (wanted & ~FILE_ATTRIBUTE_SPARSE_FILE) | (current & FILE_ATTRIBUTE_SPARSE_FILE);
        if (current != wanted) {
            changed = true;
            mime_fs_attributes_set(path, fh->fd, wanted);
        }
    }
    uint64_t creation = b.creation_time, change = b.change_time, now = mime_fs_now();
    if (b.mask & MIME_FS_BASIC_CREATION)
        changed = true;
    if (!(b.mask & MIME_FS_BASIC_CHANGE) && changed && !change_kept)
        change = now;
    bool set_change = (b.mask & MIME_FS_BASIC_CHANGE) || (changed && !change_kept);
    if ((b.mask & MIME_FS_BASIC_CREATION) || set_change)
        mime_fs_times_set(path, fh->fd, (b.mask & MIME_FS_BASIC_CREATION) ? &creation : nullptr,
                          set_change ? &change : nullptr);
    fh->frozen = (uint8_t)((fh->frozen | b.freeze) & ~b.thaw);
    return MIME_HC_STATUS_OK;
}

/* the zeroes a range of a file gets written as, in pieces of a fixed buffer. */
static uint64_t write_zeroes(int fd, uint64_t start, uint64_t end)
{
    static const uint8_t zeroes[65536];
    while (start < end) {
        size_t n = end - start < sizeof(zeroes) ? (size_t)(end - start) : sizeof(zeroes);
        ssize_t done = pwrite(fd, zeroes, n, (off_t)start);
        if (done < 0) {
            if (errno == EINTR)
                continue;
            return errno_status(errno);
        }
        if (done == 0)
            return errno_status(ENOSPC);
        start += (uint64_t)done;
    }
    return MIME_HC_STATUS_OK;
}

/*
 * FSCTL_SET_SPARSE, FSCTL_SET_ZERO_DATA and FSCTL_QUERY_ALLOCATED_RANGES on the host file. a file that is not sparse is
 * whole on windows, so the guest fills the holes the host left when the attribute changes; a sparse file frees the
 * pieces a zeroed range covers whole and writes zeroes in the rest, which is what allocates a piece there on ntfs.
 */
static uint64_t fs_sparse(MimeVm *vm, MimeFsHandle *fh, uint64_t op, uint64_t start, uint64_t end, uint64_t pa,
                          uint64_t capacity, uint64_t *count)
{
    struct stat st;
    if (fh->is_dir || fh->is_link || fstat(fh->fd, &st) != 0)
        return MIME_HC_STATUS_INVALID;
    uint64_t size = (uint64_t)st.st_size;
    if (op == MIME_FS_SPARSE_FILL) {
#ifdef __linux__
        if (size && fallocate(fh->fd, FALLOC_FL_KEEP_SIZE, 0, (off_t)size) != 0 && errno != EOPNOTSUPP)
            return errno_status(errno);
#endif
        return MIME_HC_STATUS_OK;
    }
    if (op == MIME_FS_SPARSE_ZERO || op == MIME_FS_SPARSE_PUNCH) {
        if (end > size)
            end = size;
        if (start >= end)
            return MIME_HC_STATUS_OK;
        char path_buf[MIME_PATH_MAX];
        bool has_path = fs_copy_path(vm, fh, path_buf, sizeof(path_buf));
        if (has_path)
            mime_fswatch_self(path_buf, MIME_FSWATCH_MODIFY);
        uint64_t first = (start + MIME_FS_SPARSE_UNIT - 1) & ~(MIME_FS_SPARSE_UNIT - 1);
        uint64_t last = end & ~(MIME_FS_SPARSE_UNIT - 1);
        uint64_t status = MIME_HC_STATUS_OK;
#ifdef __linux__
        if (op == MIME_FS_SPARSE_PUNCH && first < last &&
            fallocate(fh->fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, (off_t)first, (off_t)(last - first)) == 0) {
            status = write_zeroes(fh->fd, start, first);
            if (status == MIME_HC_STATUS_OK)
                status = write_zeroes(fh->fd, last, end);
        } else
#endif
            status = write_zeroes(fh->fd, start, end);
        if (has_path)
            mime_fswatch_self(path_buf, MIME_FSWATCH_MODIFY);
        return status;
    }
    if (op != MIME_FS_SPARSE_RANGES)
        return MIME_HC_STATUS_INVALID;
    MimeFsRange *out = capacity ? mime_vm_phys_array_rw(vm, pa, (size_t)capacity, sizeof(MimeFsRange)) : nullptr;
    if (capacity && !out)
        return MIME_HC_STATUS_INVALID;
    if (end > size)
        end = size;
    uint64_t n = 0, at = start;
#ifdef __linux__
    /* the extents the file has on the disk, preallocated ones too, which SEEK_DATA counts as holes. */
    enum { EXTENTS = 64 };
    struct {
        struct fiemap map;
        struct fiemap_extent extents[EXTENTS];
    } f;
    bool mapped = false;
    while (at < end) {
        memset(&f, 0, sizeof(f));
        f.map.fm_start = at;
        f.map.fm_length = end - at;
        f.map.fm_flags = FIEMAP_FLAG_SYNC;
        f.map.fm_extent_count = EXTENTS;
        if (ioctl(fh->fd, FS_IOC_FIEMAP, &f.map) != 0)
            break;
        mapped = true;
        if (!f.map.fm_mapped_extents)
            break;
        uint64_t stop = at;
        for (uint32_t i = 0; i < f.map.fm_mapped_extents; i++) {
            const struct fiemap_extent *e = &f.extents[i];
            uint64_t a = e->fe_logical < at ? at : e->fe_logical, b = e->fe_logical + e->fe_length;
            if (b > end)
                b = end;
            if (a < b) {
                if (n && n <= capacity && out[n - 1].offset + out[n - 1].length == a)
                    out[n - 1].length += b - a;
                else {
                    if (n < capacity)
                        out[n] = (MimeFsRange){a, b - a};
                    n++;
                }
            }
            stop = e->fe_logical + e->fe_length;
            if (e->fe_flags & FIEMAP_EXTENT_LAST)
                stop = end;
        }
        if (stop <= at)
            break;
        at = stop;
    }
    if (mapped) {
        *count = n;
        return MIME_HC_STATUS_OK;
    }
    at = start;
#endif
    while (at < end) {
        off_t data = lseek(fh->fd, (off_t)at, SEEK_DATA);
        if (data < 0) {
            if (errno == ENXIO)
                break;
            /* a host file system that cannot tell holes: all of it is data. */
            if (n < capacity)
                out[n] = (MimeFsRange){at, end - at};
            n++;
            break;
        }
        if ((uint64_t)data >= end)
            break;
        off_t hole = lseek(fh->fd, data, SEEK_HOLE);
        uint64_t stop = hole < 0 || (uint64_t)hole > end ? end : (uint64_t)hole;
        if (n < capacity)
            out[n] = (MimeFsRange){(uint64_t)data, stop - (uint64_t)data};
        n++;
        at = stop;
    }
    *count = n;
    return MIME_HC_STATUS_OK;
}

static void open_fill_sd(MimeVm *vm, MimeFsOpen *req, const char *path);

/* an open by id gives the name back, as the guest keeps names. */
static uint64_t fs_open_path(MimeVm *vm, MimeFsOpen *req, const char *path);

/* a link on the way: the guest gets the tag, where the link ends in its path and the names the link holds. */
static uint64_t fs_reparse_reply(MimeVm *vm, MimeFsOpen *req, const char *path, size_t through, int component)
{
    char link[MIME_PATH_MAX];
    memcpy(link, path, through);
    link[through] = 0;
    MimeFsReparse r;
    if (!mime_fs_link_read(vm, link, &r))
        return MIME_HC_STATUS_IO_ERROR;
    uint32_t prefix = mime_fs_guest_prefix(req->path, req->path_chars, component);
    uint32_t chars = r.substitute_chars + r.print_chars;
    if (!prefix || chars > MIME_ARRAY_COUNT(req->path))
        return MIME_HC_STATUS_INVALID;
    req->reparse_tag = r.tag;
    req->reparse_flags = r.flags;
    req->reparse_prefix = prefix;
    req->reparse_substitute = r.substitute_chars;
    memcpy(req->path, r.names, chars * sizeof(uint16_t));
    req->path_chars = chars;
    return MIME_HC_STATUS_REPARSE;
}

/* a link opened as itself: no data, the times and name of the link. */
static uint64_t fs_open_link(MimeVm *vm, MimeFsOpen *req, const char *path, const MimeFsStat *ls)
{
    uint32_t tag;
    bool directory;
    if (!mime_fs_link_kind(path, &tag, &directory))
        return MIME_HC_STATUS_NOT_FOUND;
    if (req->disposition == MIME_FS_DISP_CREATE)
        return MIME_HC_STATUS_EXISTS;
    if ((req->flags & MIME_FS_OPEN_DIRECTORY) && !directory)
        return MIME_HC_STATUS_NOT_DIRECTORY;
    if ((req->flags & MIME_FS_OPEN_NON_DIRECTORY) && directory)
        return MIME_HC_STATUS_IS_DIRECTORY;
    const char *leaf = strrchr(path, '/');
    leaf = leaf ? leaf + 1 : path;
    if (req->flags & MIME_FS_OPEN_STAT_ONLY) {
        fill_info(ls, path, -1, leaf, &req->info_out);
        req->handle_out = 0;
        req->action_out = FILE_OPENED;
        open_fill_sd(vm, req, path);
        return MIME_HC_STATUS_OK;
    }
    int fd = mime_fs_open_link(path);
    if (fd < 0)
        return errno_status(errno);
    MimeFsHandle *fh = mime_xcalloc(1, sizeof(*fh));
    fh->fd = fd;
    fh->is_link = true;
    fh->volume = req->volume;
    fh->host_path = mime_xstrdup(path);
    uint64_t h = alloc_handle(vm, fh);
    if (!h) {
        close(fd);
        free(fh->host_path);
        free(fh);
        return MIME_HC_STATUS_NO_MEMORY;
    }
    MimeFsStat ms;
    if (mime_fs_fstat(fd, &ms) != 0)
        ms = *ls;
    fill_info(&ms, path, fd, leaf, &req->info_out);
    req->handle_out = h;
    req->action_out = FILE_OPENED;
    open_fill_sd(vm, req, path);
    return MIME_HC_STATUS_OK;
}

#ifdef __linux__
static int system_root_fd(MimeVm *vm)
{
    int cur = __atomic_load_n(&vm->drive_c_fd_plus1, __ATOMIC_ACQUIRE);
    if (cur > 0)
        return cur - 1;
    if (cur < 0)
        return -1;
    int fd = open_quiet(vm->paths->drive_c, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
    int next = fd >= 0 ? fd + 1 : -1;
    int expected = 0;
    if (!__atomic_compare_exchange_n(&vm->drive_c_fd_plus1, &expected, next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        if (fd >= 0)
            close(fd);
        return expected > 0 ? expected - 1 : -1;
    }
    return fd;
}

/* fallback component walk when SYS_openat2 returns ENOSYS: never follows symlinks or '..'. */
static int open_beneath_fallback(int root_fd, const char *rel, int flags, mode_t mode, bool quiet)
{
    if (!strcmp(rel, ".")) {
        int f = flags | O_CLOEXEC;
        int fd;
#ifdef O_NOATIME
        if (quiet) {
            do {
                fd = openat(root_fd, ".", f | O_NOATIME, mode);
            } while (fd < 0 && errno == EINTR);
            if (fd >= 0 || errno != EPERM)
                return fd;
        }
#endif
        do {
            fd = openat(root_fd, ".", f, mode);
        } while (fd < 0 && errno == EINTR);
        return fd;
    }
    char copy[MIME_PATH_MAX];
    size_t rlen = strlen(rel);
    while (rlen > 0 && rel[rlen - 1] == '/')
        rlen--;
    if (rlen == 0)
        return open_beneath_fallback(root_fd, ".", flags, mode, quiet);
    if (rlen >= sizeof(copy)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(copy, rel, rlen);
    copy[rlen] = 0;
    int dir_fd = root_fd;
    char *p = copy;
    while (*p) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        char *slash = strchr(p, '/');
        if (slash)
            *slash = 0;
        if (!strcmp(p, ".") || !strcmp(p, "..")) {
            if (dir_fd != root_fd)
                close(dir_fd);
            errno = EXDEV;
            return -1;
        }
        if (slash) {
            int next;
            do {
                next = openat(dir_fd, p, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            } while (next < 0 && errno == EINTR);
            if (dir_fd != root_fd)
                close(dir_fd);
            if (next < 0)
                return -1;
            dir_fd = next;
            p = slash + 1;
        } else {
            int f = flags | O_NOFOLLOW | O_CLOEXEC;
            int fd;
#ifdef O_NOATIME
            if (quiet) {
                do {
                    fd = openat(dir_fd, p, f | O_NOATIME, mode);
                } while (fd < 0 && errno == EINTR);
                if (fd >= 0 || errno != EPERM) {
                    int saved = errno;
                    if (dir_fd != root_fd)
                        close(dir_fd);
                    errno = saved;
                    return fd;
                }
            }
#endif
            do {
                fd = openat(dir_fd, p, f, mode);
            } while (fd < 0 && errno == EINTR);
            int saved = errno;
            if (dir_fd != root_fd)
                close(dir_fd);
            errno = saved;
            return fd;
        }
    }
    if (dir_fd != root_fd)
        close(dir_fd);
    errno = EINVAL;
    return -1;
}

static int open_beneath_fd(int root_fd, const char *rel, int flags, mode_t mode, bool quiet)
{
    struct open_how how = {
        .flags = (uint64_t)(flags | O_CLOEXEC),
        .mode = (flags & (O_CREAT | O_TMPFILE)) ? (uint64_t)(mode & 07777) : 0,
        .resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS,
    };
#ifdef O_NOATIME
    if (quiet)
        how.flags |= O_NOATIME;
#endif
    int fd;
    do {
        fd = (int)syscall(SYS_openat2, root_fd, rel, &how, sizeof(how));
    } while (fd < 0 && errno == EINTR);
#ifdef O_NOATIME
    if (fd < 0 && quiet && errno == EPERM) {
        how.flags &= ~(uint64_t)O_NOATIME;
        do {
            fd = (int)syscall(SYS_openat2, root_fd, rel, &how, sizeof(how));
        } while (fd < 0 && errno == EINTR);
    }
#endif
    if (fd < 0 && errno == ENOSYS)
        return open_beneath_fallback(root_fd, rel, flags, mode, quiet);
    return fd;
}

/* splits an absolute host path inside volume into a root dirfd and relative path beneath it. */
static bool volume_open_root(MimeVm *vm, uint32_t volume, const char *path, int *root_fd_out, bool *close_root_out,
                             const char **rel_out)
{
    char root[MIME_PATH_MAX];
    if (!mime_fs_volume_root(vm, volume, root, sizeof(root))) {
        errno = EINVAL;
        return false;
    }
    size_t root_len = strlen(root);
    const char *root_dir = root;
    const char *rel = nullptr;
    if (root_len == 0 || (root_len == 1 && root[0] == '/')) {
        root_dir = "/";
        if (path[0] != '/') {
            errno = EXDEV;
            return false;
        }
        rel = path + 1;
    } else {
        while (root_len > 1 && root[root_len - 1] == '/')
            root_len--;
        if (strncmp(path, root, root_len) != 0 || (path[root_len] != '\0' && path[root_len] != '/')) {
            errno = EXDEV;
            return false;
        }
        rel = path + root_len;
        if (*rel == '/')
            rel++;
    }
    while (*rel == '/')
        rel++;
    if (!*rel)
        rel = ".";
    int root_fd = -1;
    bool close_root = false;
    if (volume == MIME_FS_VOLUME_SYSTEM)
        root_fd = system_root_fd(vm);
    if (root_fd < 0) {
        root_fd = open_quiet(root_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
        if (root_fd < 0)
            return false;
        close_root = true;
    }
    *root_fd_out = root_fd;
    *close_root_out = close_root;
    *rel_out = rel;
    return true;
}

static int open_in_volume(MimeVm *vm, uint32_t volume, const char *path, int flags, mode_t mode, bool quiet)
{
    int root_fd = -1;
    bool close_root = false;
    const char *rel = nullptr;
    if (!volume_open_root(vm, volume, path, &root_fd, &close_root, &rel))
        return -1;
    int fd = open_beneath_fd(root_fd, rel, flags, mode, quiet);
    int saved = errno;
    if (close_root)
        close(root_fd);
    errno = saved;
    return fd;
}

static int mkdir_in_volume(MimeVm *vm, uint32_t volume, const char *path, mode_t mode)
{
    int root_fd = -1;
    bool close_root = false;
    const char *rel = nullptr;
    if (!volume_open_root(vm, volume, path, &root_fd, &close_root, &rel))
        return -1;
    if (!strcmp(rel, ".")) {
        if (close_root)
            close(root_fd);
        errno = EEXIST;
        return -1;
    }
    const char *slash = strrchr(rel, '/');
    int parent_fd = root_fd;
    bool close_parent = false;
    const char *leaf = rel;
    if (slash) {
        char parent_rel[MIME_PATH_MAX];
        size_t plen = (size_t)(slash - rel);
        if (plen >= sizeof(parent_rel)) {
            if (close_root)
                close(root_fd);
            errno = ENAMETOOLONG;
            return -1;
        }
        memcpy(parent_rel, rel, plen);
        parent_rel[plen] = 0;
        parent_fd = open_beneath_fd(root_fd, parent_rel, O_PATH | O_DIRECTORY, 0, false);
        if (parent_fd < 0) {
            int saved = errno;
            if (close_root)
                close(root_fd);
            errno = saved;
            return -1;
        }
        close_parent = true;
        leaf = slash + 1;
    }
    int r = mkdirat(parent_fd, leaf, mode);
    int saved = errno;
    if (close_parent)
        close(parent_fd);
    if (close_root)
        close(root_fd);
    errno = saved;
    return r;
}

/*
 * Fast path for exact-case, symlink-free read-only opens and stat-only queries on C: using Linux openat2
 * (RESOLVE_NO_SYMLINKS | RESOLVE_BENEATH). Collapses 8~12 per-component lstat/stat/open syscalls into 2 syscalls,
 * falling back cleanly to the full case-folding + reparse-point path on any mismatch (-ENOENT/-ELOOP/etc.).
 */
static bool fs_open_fast_system(MimeVm *vm, MimeFsOpen *req, uint64_t *status_out)
{
    if (req->volume != MIME_FS_VOLUME_SYSTEM || (req->flags & (MIME_FS_OPEN_BY_ID | MIME_FS_OPEN_WRITE)))
        return false;
    bool stat_only = (req->flags & MIME_FS_OPEN_STAT_ONLY) != 0;
    if (stat_only) {
        if (req->disposition != MIME_FS_DISP_OPEN)
            return false;
    } else if (req->disposition != MIME_FS_DISP_OPEN && req->disposition != MIME_FS_DISP_OPEN_IF) {
        return false;
    }
    int root_fd = system_root_fd(vm);
    if (root_fd < 0)
        return false;

    char utf8[MIME_PATH_MAX * 2];
    mime_utf16_to_utf8(utf8, sizeof(utf8), req->path, req->path_chars);
    char *components[256];
    int depth = 0;
    char *save = nullptr;
    for (char *p = utf8; *p; p++)
        if (*p == '\\')
            *p = '/';
    for (char *tok = strtok_r(utf8, "/", &save); tok; tok = strtok_r(nullptr, "/", &save)) {
        if (strcmp(tok, ".") == 0)
            continue;
        if (strcmp(tok, "..") == 0) {
            if (depth > 0)
                depth--;
            continue;
        }
        if (depth == 256)
            return false;
        components[depth++] = tok;
    }
    if (depth == 0)
        return false;

    char full[MIME_PATH_MAX];
    size_t root_len = strlen(vm->paths->drive_c);
    if (root_len >= sizeof(full))
        return false;
    memcpy(full, vm->paths->drive_c, root_len);
    size_t n = root_len;
    for (int i = 0; i < depth; i++) {
        size_t clen = strlen(components[i]);
        if (n + 1 + clen >= sizeof(full))
            return false;
        full[n++] = '/';
        memcpy(full + n, components[i], clen);
        n += clen;
    }
    full[n] = 0;
    if (!stat_only && is_private_registry(vm, full))
        return false;

    const char *rel = full + root_len + 1;
    bool want_dir = (req->flags & MIME_FS_OPEN_DIRECTORY) != 0;
    bool want_file = (req->flags & MIME_FS_OPEN_NON_DIRECTORY) != 0;
    struct open_how how = {
        .flags = stat_only ? (uint64_t)(O_PATH | O_CLOEXEC | O_NOFOLLOW)
                           : (uint64_t)(O_RDONLY | O_CLOEXEC | (want_dir ? O_DIRECTORY : 0)),
        .resolve = RESOLVE_NO_SYMLINKS | RESOLVE_BENEATH,
    };
#ifdef O_NOATIME
    if (!stat_only)
        how.flags |= O_NOATIME;
#endif
    int fd = (int)syscall(SYS_openat2, root_fd, rel, &how, sizeof(how));
#ifdef O_NOATIME
    if (fd < 0 && !stat_only && errno == EPERM) {
        how.flags &= ~(uint64_t)O_NOATIME;
        fd = (int)syscall(SYS_openat2, root_fd, rel, &how, sizeof(how));
    }
#endif
    if (fd < 0)
        return false;

    MimeFsStat ms;
    if (mime_fs_fstat(fd, &ms) != 0 || S_ISLNK(ms.st.st_mode)) {
        close(fd);
        return false;
    }
    bool is_dir = S_ISDIR(ms.st.st_mode);
    const char *leaf = components[depth - 1];
    if (stat_only) {
        close(fd);
        if (want_dir && !is_dir) {
            *status_out = MIME_HC_STATUS_NOT_DIRECTORY;
            return true;
        }
        if (want_file && is_dir) {
            *status_out = MIME_HC_STATUS_IS_DIRECTORY;
            return true;
        }
        fill_info(&ms, full, -1, leaf, &req->info_out);
        req->handle_out = 0;
        req->action_out = FILE_OPENED;
        open_fill_sd(vm, req, full);
        *status_out = MIME_HC_STATUS_OK;
        return true;
    }
    if (want_dir && !is_dir) {
        close(fd);
        *status_out = MIME_HC_STATUS_NOT_DIRECTORY;
        return true;
    }
    if (want_file && is_dir) {
        close(fd);
        *status_out = MIME_HC_STATUS_IS_DIRECTORY;
        return true;
    }
    MimeFsHandle *fh = mime_xcalloc(1, sizeof(*fh));
    fh->fd = fd;
    fh->is_dir = is_dir;
    fh->volume = req->volume;
    fh->no_access_update = (req->flags & MIME_FS_OPEN_NO_ACCESS_TIME) != 0;
    fh->host_path = mime_xstrdup(full);
    uint64_t h = alloc_handle(vm, fh);
    if (!h) {
        close(fd);
        free(fh->host_path);
        free(fh);
        *status_out = MIME_HC_STATUS_NO_MEMORY;
        return true;
    }
    fill_info(&ms, full, fd, leaf, &req->info_out);
    req->handle_out = h;
    req->action_out = FILE_OPENED;
    open_fill_sd(vm, req, full);
    *status_out = MIME_HC_STATUS_OK;
    return true;
}
#endif

static uint64_t fs_open(MimeVm *vm, MimeFsOpen *req)
{
    char path[MIME_PATH_MAX];
    if (req->path_chars > MIME_ARRAY_COUNT(req->path))
        return MIME_HC_STATUS_INVALID;
#ifdef __linux__
    uint64_t fast_status;
    if (fs_open_fast_system(vm, req, &fast_status))
        return fast_status;
#endif
    if (req->flags & MIME_FS_OPEN_BY_ID) {
        if (!mime_fs_path_of_id(vm, req->volume, req->path, req->path_chars, path, sizeof(path))) {
            req->action_out = 0;
            return MIME_HC_STATUS_NOT_FOUND;
        }
        uint16_t name[MIME_ARRAY_COUNT(req->path)];
        uint32_t chars = mime_fs_guest_name(vm, req->volume, path, name, MIME_ARRAY_COUNT(name));
        if (!chars || chars >= MIME_ARRAY_COUNT(name))
            return MIME_HC_STATUS_INVALID;
        uint64_t status = fs_open_path(vm, req, path);
        if (status == MIME_HC_STATUS_OK) {
            memcpy(req->path, name, chars * sizeof(uint16_t));
            req->path_chars = chars;
        }
        return status;
    }
    if (!host_path(vm, req->volume, req->path, req->path_chars, path, sizeof(path)))
        return MIME_HC_STATUS_INVALID;
    /* a link in the path is for the guest to follow, which it does by opening the name its target gives. */
    size_t through;
    char root[MIME_PATH_MAX];
    if (!mime_fs_volume_root(vm, req->volume, root, sizeof(root)))
        return MIME_HC_STATUS_INVALID;
    int component = mime_fs_find_link(path, strlen(root), (req->flags & MIME_FS_OPEN_REPARSE_POINT) != 0, &through);
    if (component)
        return fs_reparse_reply(vm, req, path, through, component);
    return fs_open_path(vm, req, path);
}

static uint64_t fs_open_path(MimeVm *vm, MimeFsOpen *req, const char *path)
{
    MimeFsStat ms;
    if (req->flags & MIME_FS_OPEN_REPARSE_POINT) {
        MimeFsStat ls;
        if (mime_fs_lstat(path, &ls) == 0 && S_ISLNK(ls.st.st_mode))
            return fs_open_link(vm, req, path, &ls);
    }
    bool exists = mime_fs_stat(path, &ms) == 0;
    struct stat st = ms.st;
    if (req->flags & MIME_FS_OPEN_STAT_ONLY) {
        /* queries attributes without opening a handle. */
        if (!exists) {
            char parent[MIME_PATH_MAX];
            mime_strlcpy(parent, path, sizeof(parent));
            char *slash = strrchr(parent, '/');
            if (slash && slash != parent)
                *slash = 0;
            req->action_out = mime_dir_exists(parent) ? 0 : 1;
            return MIME_HC_STATUS_NOT_FOUND;
        }
        bool is_dir = S_ISDIR(st.st_mode);
        if ((req->flags & MIME_FS_OPEN_DIRECTORY) && !is_dir)
            return MIME_HC_STATUS_NOT_DIRECTORY;
        if ((req->flags & MIME_FS_OPEN_NON_DIRECTORY) && is_dir)
            return MIME_HC_STATUS_IS_DIRECTORY;
        const char *leaf = strrchr(path, '/');
        fill_info(&ms, path, -1, leaf ? leaf + 1 : path, &req->info_out);
        req->handle_out = 0;
        req->action_out = FILE_OPENED;
        open_fill_sd(vm, req, path);
        return MIME_HC_STATUS_OK;
    }
    bool want_dir = req->flags & MIME_FS_OPEN_DIRECTORY;
    bool want_file = req->flags & MIME_FS_OPEN_NON_DIRECTORY;
    bool write = req->flags & MIME_FS_OPEN_WRITE;
    bool private_registry = req->volume == MIME_FS_VOLUME_SYSTEM && is_private_registry(vm, path);
#ifndef __linux__
    int private_flags = private_registry ? O_NOFOLLOW : 0;
#endif
    uint32_t action = FILE_OPENED;
    int fd;

    if (exists) {
        bool is_dir = S_ISDIR(st.st_mode);
        if (req->disposition == MIME_FS_DISP_CREATE)
            return MIME_HC_STATUS_EXISTS;
        if (want_dir && !is_dir)
            return MIME_HC_STATUS_NOT_DIRECTORY;
        if (want_file && is_dir)
            return MIME_HC_STATUS_IS_DIRECTORY;
        if (is_dir) {
#ifdef __linux__
            fd = open_in_volume(vm, req->volume, path, O_RDONLY | O_DIRECTORY, 0, true);
#else
            fd = open_quiet(path, O_RDONLY | O_DIRECTORY, 0);
#endif
        } else {
            int flags = write ? O_RDWR : O_RDONLY;
            if (req->disposition == MIME_FS_DISP_OVERWRITE || req->disposition == MIME_FS_DISP_OVERWRITE_IF ||
                req->disposition == MIME_FS_DISP_SUPERSEDE) {
                flags = O_RDWR | O_TRUNC;
                action = req->disposition == MIME_FS_DISP_SUPERSEDE ? FILE_SUPERSEDED : FILE_OVERWRITTEN;
            }
            if (flags & O_TRUNC)
                mime_fswatch_self(path, MIME_FSWATCH_MODIFY);
#ifdef __linux__
            fd = open_in_volume(vm, req->volume, path, flags, 0, true);
            if (fd < 0 && errno == EACCES && !write)
                fd = open_in_volume(vm, req->volume, path, O_RDONLY, 0, true);
#else
            fd = open_quiet(path, flags | private_flags, 0);
            if (fd < 0 && errno == EACCES && !write)
                fd = open_quiet(path, O_RDONLY | private_flags, 0);
#endif
        }
    } else {
        if (req->disposition == MIME_FS_DISP_OPEN || req->disposition == MIME_FS_DISP_OVERWRITE) {
            char parent[MIME_PATH_MAX];
            mime_strlcpy(parent, path, sizeof(parent));
            char *slash = strrchr(parent, '/');
            if (slash && slash != parent)
                *slash = 0;
            req->action_out = mime_dir_exists(parent) ? 0 : 1; /* 1 means a parent directory is missing. */
            return MIME_HC_STATUS_NOT_FOUND;
        }
        /* record the guest-owned change before its notification can arrive. */
        mime_fswatch_self(path, MIME_FSWATCH_CREATE);
        if (want_dir) {
#ifdef __linux__
            if (mkdir_in_volume(vm, req->volume, path, 0755) != 0) {
#else
            if (mkdir(path, 0755) != 0) {
#endif
                int error = errno;
                mime_fswatch_self(path, MIME_FSWATCH_UNDO_CREATE);
                /* a parent that is not there makes the path missing, not the name. */
                req->action_out = error == ENOENT ? 1 : 0;
                return errno_status(error);
            }
#ifdef __linux__
            fd = open_in_volume(vm, req->volume, path, O_RDONLY | O_DIRECTORY, 0, true);
#else
            fd = open_quiet(path, O_RDONLY | O_DIRECTORY, 0);
#endif
        } else {
#ifdef __linux__
            fd = open_in_volume(vm, req->volume, path, O_RDWR | O_CREAT | O_EXCL, private_registry ? 0600 : 0644, false);
#else
            fd = open(path, O_RDWR | O_CREAT | O_EXCL | private_flags, private_registry ? 0600 : 0644);
#endif
            if (fd < 0) {
                int error = errno;
                mime_fswatch_self(path, MIME_FSWATCH_UNDO_CREATE);
                /* another opener made the file between the look and the create, so the one that is there is opened. */
                if (error == EEXIST && req->disposition != MIME_FS_DISP_CREATE)
                    return fs_open_path(vm, req, path);
                req->action_out = error == ENOENT ? 1 : 0;
                errno = error;
            }
        }
        action = FILE_CREATED;
    }
    if (fd < 0)
        return errno_status(errno);
    if (mime_fs_fstat(fd, &ms) != 0 || (private_registry && S_ISREG(ms.st.st_mode) && fchmod(fd, 0600) != 0)) {
        uint64_t status = errno_status(errno);
        close(fd);
        return status;
    }
    st = ms.st;
    if (action == FILE_CREATED) {
        /* a name that lost a file lately gives its creation time to the new one. */
        uint64_t tunneled;
        if (mime_fs_tunnel_take(path, &tunneled))
            mime_fs_times_set(path, fd, &tunneled, nullptr);
        else
            mime_fs_times_created(path, fd, &ms);
    } else if (action != FILE_OPENED && !S_ISDIR(st.st_mode)) {
        /* the file was emptied: that is a write, and a read as far as the access time goes. */
        struct timespec times[2] = {{.tv_nsec = UTIME_NOW}, {.tv_nsec = UTIME_OMIT}};
        clock_gettime(CLOCK_REALTIME, &times[0]);
        futimens(fd, times);
        mime_fs_fstat(fd, &ms);
    }
    if (private_registry && S_ISREG(st.st_mode) && (action == FILE_CREATED || st.st_size == 0)) {
        /* retry the directory sync until a record is in the journal, when the entry is known to be there. */
        uint64_t status = flush_parent(path);
        if (status != MIME_HC_STATUS_OK) {
            close(fd);
            return status;
        }
    }

    MimeFsHandle *fh = mime_xcalloc(1, sizeof(*fh));
    fh->fd = fd;
    fh->is_dir = S_ISDIR(st.st_mode);
    fh->volume = req->volume;
    fh->no_access_update = (req->flags & MIME_FS_OPEN_NO_ACCESS_TIME) != 0;
    fh->host_path = mime_xstrdup(path);
    uint64_t h = alloc_handle(vm, fh);
    if (!h) {
        close(fd);
        free(fh->host_path);
        free(fh);
        return MIME_HC_STATUS_NO_MEMORY;
    }
    const char *leaf = strrchr(path, '/');
    fill_info(&ms, path, fd, leaf ? leaf + 1 : path, &req->info_out);
    req->handle_out = h;
    req->action_out = action;
    open_fill_sd(vm, req, path);
    return MIME_HC_STATUS_OK;
}

/* optional flags in a[5] of MIME_HC_FS_READDIR (low 32 bits; high 32 bits hold UTF-16 pattern length). */
#define MIME_READDIR_NAME_ONLY   1u
#define MIME_READDIR_HAS_PATTERN 2u

static inline uint16_t dir_fold_ascii(uint16_t c)
{
    return (c >= 'a' && c <= 'z') ? (uint16_t)(c - 32) : c;
}

#ifdef __linux__
/* Windows DOS wildcard matcher matching guest mimefs.c:name_matches for ASCII patterns. */
static bool dir_pattern_matches(const uint16_t *pat, uint32_t plen, const uint16_t *name, uint32_t nlen)
{
    uint32_t p = 0, n = 0, star_p = UINT32_MAX, star_n = 0;
    while (n < nlen) {
        if (p < plen) {
            uint16_t c = pat[p];
            if (c == '*' || c == '<') {
                star_p = p++;
                star_n = n;
                continue;
            }
            if (c == '?' || c == '>' || (c == '"' && name[n] == '.') || dir_fold_ascii(c) == dir_fold_ascii(name[n])) {
                p++;
                n++;
                continue;
            }
        }
        if (star_p != UINT32_MAX) {
            p = star_p + 1;
            n = ++star_n;
            continue;
        }
        return false;
    }
    while (p < plen && (pat[p] == '*' || pat[p] == '<' || pat[p] == '>' || pat[p] == '"' ||
                        (pat[p] == '.' && p + 1 < plen && (pat[p + 1] == '*' || pat[p + 1] == '<'))))
        p++;
    return p == plen;
}

/* Linux kernel getdents64 ABI record layout. */
struct mime_linux_dirent64 {
    uint64_t d_ino;
    int64_t d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[];
};

#define DIR_STREAM_BUF_SIZE 32768u
/* minimum reclen is 24 bytes -> at most 32768 / 24 + 1 = 1366 entries per 32 KiB chunk. */
#define DIR_STREAM_MAX_CHUNK_ENTRIES 1366u

typedef struct DirStream {
    alignas(8) uint8_t buf[DIR_STREAM_BUF_SIZE];
    const struct mime_linux_dirent64 *entries[DIR_STREAM_MAX_CHUNK_ENTRIES];
    uint32_t entry_count;
    uint32_t entry_pos;
    uint64_t next_index;
    bool eof;
} DirStream;

static void dir_stream_free(MimeFsHandle *fh)
{
    free(fh->dir_entries);
    fh->dir_entries = nullptr;
    fh->dir_count = 0;
    fh->dir_loaded = false;
}

static int dir_chunk_entry_cmp(const void *a, const void *b)
{
    const struct mime_linux_dirent64 *x = *(const struct mime_linux_dirent64 *const *)a;
    const struct mime_linux_dirent64 *y = *(const struct mime_linux_dirent64 *const *)b;
    const unsigned char *px = (const unsigned char *)x->d_name;
    const unsigned char *py = (const unsigned char *)y->d_name;
    while (*px && *py) {
        unsigned char cx = *px++, cy = *py++;
        if (cx >= 'a' && cx <= 'z')
            cx -= 32;
        if (cy >= 'a' && cy <= 'z')
            cy -= 32;
        if (cx != cy)
            return cx < cy ? -1 : 1;
    }
    return *px ? 1 : *py ? -1 : 0;
}

/* lazy stat using AT_STATX_DONT_SYNC (no network/disk sync) with ENOSYS fallback to fstatat. */
static int dir_stat_entry(int dir_fd, const char *name, MimeFsStat *out)
{
    struct statx x;
    if (statx(dir_fd, name, AT_SYMLINK_NOFOLLOW | AT_STATX_DONT_SYNC, STATX_BASIC_STATS | STATX_BTIME, &x) == 0) {
        memset(out, 0, sizeof(*out));
        struct stat *st = &out->st;
        st->st_dev = makedev(x.stx_dev_major, x.stx_dev_minor);
        st->st_ino = x.stx_ino;
        st->st_mode = x.stx_mode;
        st->st_nlink = x.stx_nlink;
        st->st_uid = x.stx_uid;
        st->st_gid = x.stx_gid;
        st->st_rdev = makedev(x.stx_rdev_major, x.stx_rdev_minor);
        st->st_size = (off_t)x.stx_size;
        st->st_blksize = (blksize_t)x.stx_blksize;
        st->st_blocks = (blkcnt_t)x.stx_blocks;
        st->st_atim = (struct timespec){.tv_sec = x.stx_atime.tv_sec, .tv_nsec = x.stx_atime.tv_nsec};
        st->st_mtim = (struct timespec){.tv_sec = x.stx_mtime.tv_sec, .tv_nsec = x.stx_mtime.tv_nsec};
        st->st_ctim = (struct timespec){.tv_sec = x.stx_ctime.tv_sec, .tv_nsec = x.stx_ctime.tv_nsec};
        if (x.stx_mask & STATX_BTIME) {
            out->birth = (struct timespec){.tv_sec = x.stx_btime.tv_sec, .tv_nsec = x.stx_btime.tv_nsec};
            out->has_birth = true;
        }
        return 0;
    }
    if (errno != ENOSYS)
        return -1;
    memset(out, 0, sizeof(*out));
    return fstatat(dir_fd, name, &out->st, AT_SYMLINK_NOFOLLOW);
}

/* reads the next bounded 32 KiB chunk of dirents from fh->fd via SYS_getdents64 and sorts names in-chunk. */
static bool load_dir_chunk(MimeFsHandle *fh, DirStream *s)
{
    s->entry_count = 0;
    s->entry_pos = 0;
    while (!s->eof && s->entry_count == 0) {
        long r;
        do {
            r = syscall(SYS_getdents64, fh->fd, s->buf, sizeof(s->buf));
        } while (r < 0 && errno == EINTR);
        if (r <= 0) {
            s->eof = true;
            return false;
        }
        size_t len = (size_t)r;
        size_t off = 0;
        while (off + offsetof(struct mime_linux_dirent64, d_name) < len) {
            const struct mime_linux_dirent64 *d = (const struct mime_linux_dirent64 *)(s->buf + off);
            if (d->d_reclen < offsetof(struct mime_linux_dirent64, d_name) || off + d->d_reclen > len)
                break;
            off += d->d_reclen;
            if ((d->d_name[0] == '.' && d->d_name[1] == '\0') ||
                (d->d_name[0] == '.' && d->d_name[1] == '.' && d->d_name[2] == '\0'))
                continue;
            if (s->entry_count < DIR_STREAM_MAX_CHUNK_ENTRIES)
                s->entries[s->entry_count++] = d;
        }
    }
    if (s->entry_count > 1)
        qsort(s->entries, s->entry_count, sizeof(s->entries[0]), dir_chunk_entry_cmp);
    return s->entry_count > 0;
}

static uint64_t fs_readdir_stream(MimeVm *vm, MimeFsHandle *fh, uint64_t index, MimeFsDirEntry *de, uint64_t want,
                                  bool name_only, const uint16_t *pat, uint32_t pat_chars)
{
    char dir_path[MIME_PATH_MAX];
    if (!fs_copy_path(vm, fh, dir_path, sizeof(dir_path)))
        return 0;

    pthread_mutex_lock(&fh->append_lock);
    /* already reached EOF on a previous call and freed the stream buffer; avoid a redundant rewind pass. */
    if (index > 0 && fh->dir_loaded && !fh->dir_entries && index >= fh->dir_count) {
        pthread_mutex_unlock(&fh->append_lock);
        return 0;
    }
    DirStream *s = fh->dir_entries;
    bool restart = (index == 0 || !fh->dir_loaded || !s || index < s->next_index);
    if (!s) {
        s = mime_xcalloc(1, sizeof(*s));
        fh->dir_entries = s;
    }
    if (restart) {
        if (lseek(fh->fd, 0, SEEK_SET) < 0) {
            dir_stream_free(fh);
            pthread_mutex_unlock(&fh->append_lock);
            return 0;
        }
        s->entry_count = 0;
        s->entry_pos = 0;
        s->next_index = 0;
        s->eof = false;
        fh->dir_count = 0;
        fh->dir_loaded = true;
    }

    uint64_t n = 0;
    while (n < want) {
        if (s->entry_pos >= s->entry_count) {
            if (s->eof || !load_dir_chunk(fh, s))
                break;
        }
        const struct mime_linux_dirent64 *d = s->entries[s->entry_pos++];
        uint16_t name16[MIME_ARRAY_COUNT(de->name)];
        uint32_t name_chars = (uint32_t)mime_utf8_to_utf16(name16, MIME_ARRAY_COUNT(name16), d->d_name);
        if (pat && pat_chars && !dir_pattern_matches(pat, pat_chars, name16, name_chars))
            continue;
        if (s->next_index < index) {
            s->next_index++;
            continue;
        }
        MimeFsDirEntry *out = &de[n];
        memset(out, 0, sizeof(*out));
        out->name_chars = name_chars;
        if (name_chars)
            memcpy(out->name, name16, name_chars * sizeof(uint16_t));
        if (name_only) {
            out->info.file_id = d->d_ino;
            if (d->d_type == DT_DIR)
                out->info.attributes = FILE_ATTRIBUTE_DIRECTORY;
            else if (d->d_type == DT_LNK)
                out->info.attributes = FILE_ATTRIBUTE_REPARSE_POINT;
            else
                out->info.attributes = FILE_ATTRIBUTE_ARCHIVE;
        } else {
            MimeFsStat st;
            if (dir_stat_entry(fh->fd, d->d_name, &st) != 0)
                continue;
            char full[MIME_PATH_MAX];
            mime_path_join(full, sizeof(full), dir_path, d->d_name);
            fill_info(&st, full, -1, d->d_name, &out->info);
        }
        s->next_index++;
        n++;
    }
    if (s->eof && s->entry_pos >= s->entry_count) {
        uint64_t final_count = s->next_index;
        free(fh->dir_entries);
        fh->dir_entries = nullptr;
        fh->dir_count = final_count > UINT32_MAX ? UINT32_MAX : (uint32_t)final_count;
        fh->dir_loaded = true;
    }
    pthread_mutex_unlock(&fh->append_lock);
    return n;
}
#else
static void dir_stream_free(MimeFsHandle *fh)
{
    free(fh->dir_entries);
    fh->dir_entries = nullptr;
    fh->dir_count = 0;
    fh->dir_loaded = false;
}

static int dirent_cmp(const void *a, const void *b)
{
    const MimeFsDirEntry *x = a, *y = b;
    uint32_t n = MIME_MIN(x->name_chars, y->name_chars);
    for (uint32_t i = 0; i < n; i++) {
        uint16_t cx = dir_fold_ascii(x->name[i]), cy = dir_fold_ascii(y->name[i]);
        if (cx != cy)
            return cx < cy ? -1 : 1;
    }
    return (int)x->name_chars - (int)y->name_chars;
}

static void load_dir(MimeVm *vm, MimeFsHandle *fh)
{
    char dir_path[MIME_PATH_MAX];
    if (!fs_copy_path(vm, fh, dir_path, sizeof(dir_path)))
        return;
    DIR *dir = opendir_quiet(dir_path);
    if (!dir)
        return;
    int dfd = dirfd(dir);
    uint32_t capacity = 64;
    MimeFsDirEntry *entries = mime_xmalloc(capacity * sizeof(MimeFsDirEntry));
    uint32_t count = 0;
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        MimeFsStat st;
        if ((dfd >= 0 ? mime_fs_lstat_at(dfd, e->d_name, &st) : -1) != 0) {
            if (dfd >= 0)
                continue;
            char full_fallback[MIME_PATH_MAX];
            mime_path_join(full_fallback, sizeof(full_fallback), dir_path, e->d_name);
            if (mime_fs_lstat(full_fallback, &st) != 0)
                continue;
        }
        char full[MIME_PATH_MAX];
        mime_path_join(full, sizeof(full), dir_path, e->d_name);
        if (count == capacity) {
            capacity *= 2;
            entries = mime_xrealloc(entries, capacity * sizeof(MimeFsDirEntry));
        }
        MimeFsDirEntry *de = &entries[count++];
        memset(de, 0, sizeof(*de));
        fill_info(&st, full, -1, e->d_name, &de->info);
        de->name_chars = (uint32_t)mime_utf8_to_utf16(de->name, MIME_ARRAY_COUNT(de->name), e->d_name);
    }
    closedir(dir);
    qsort(entries, count, sizeof(MimeFsDirEntry), dirent_cmp);
    fh->dir_entries = entries;
    fh->dir_count = count;
}
#endif

/* ------------------------------------------------------------------ lock-free liburing async file engine */

#ifdef __linux__
#define FS_URING_ENTRIES 256u
#define FS_URING_MAX_INFLIGHT (FS_URING_ENTRIES - 4u)
#define FS_URING_MAX_IOV 1024u
#define FS_URING_MAX_BYTES 0x7FFFF000ull
#define FS_URING_KICK_TAG 1ull
#define FS_URING_MAX_RETRIES 64u

typedef struct FsUringReq {
    struct FsUringReq *next;
    struct FsUringReq *prev;
    MimeFsHandle *fh;
    uint64_t user_data;
    uint64_t offset;
    uint64_t total_len;
    uint64_t done;
    uint32_t op;
    uint32_t seq;
    uint32_t iov_count;
    uint32_t iov_cursor;
    uint32_t retries;
    uint16_t pool_idx;
    bool keeping;
    bool has_path;
    char path[MIME_PATH_MAX];
    MimeFsStat before;
    MimeFsTimes kept;
    struct iovec *iov;
    struct iovec inline_iov[MIME_FS_MAX_INLINE_IOV];
} FsUringReq;

typedef struct FsUringCtx {
    MimeVm *vm;
    MimeFsRing *guest_ring;
    struct io_uring ring;
    bool ring_inited;
    int kick_fd;
    pthread_t thread;
    bool thread_started;
    _Atomic bool stop;
    bool kick_armed;
    uint32_t sq_head;
    uint32_t cq_tail;
    FsUringReq *inflight_head;
    uint32_t inflight_count;
    uint32_t free_top;
    uint16_t free_stack[FS_URING_MAX_INFLIGHT];
    FsUringReq req_pool[FS_URING_MAX_INFLIGHT];
} FsUringCtx;

static pthread_mutex_t g_fs_ring_lock = PTHREAD_MUTEX_INITIALIZER;

static void fs_uring_req_link(FsUringCtx *ctx, FsUringReq *req)
{
    req->prev = nullptr;
    req->next = ctx->inflight_head;
    if (ctx->inflight_head)
        ctx->inflight_head->prev = req;
    ctx->inflight_head = req;
    ctx->inflight_count++;
}

static void fs_uring_req_unlink(FsUringCtx *ctx, FsUringReq *req)
{
    if (req->prev)
        req->prev->next = req->next;
    else
        ctx->inflight_head = req->next;
    if (req->next)
        req->next->prev = req->prev;
    req->next = nullptr;
    req->prev = nullptr;
    ctx->inflight_count--;
}

static FsUringReq *fs_uring_req_alloc(FsUringCtx *ctx)
{
    if (!ctx->free_top)
        return nullptr;
    uint16_t idx = ctx->free_stack[--ctx->free_top];
    FsUringReq *req = &ctx->req_pool[idx];
    req->next = nullptr;
    req->prev = nullptr;
    req->fh = nullptr;
    req->user_data = 0;
    req->offset = 0;
    req->total_len = 0;
    req->done = 0;
    req->op = 0;
    req->seq = 0;
    req->iov_count = 0;
    req->iov_cursor = 0;
    req->retries = 0;
    req->pool_idx = idx;
    req->keeping = false;
    req->has_path = false;
    req->iov = nullptr;
    return req;
}

static void fs_uring_req_free(FsUringCtx *ctx, FsUringReq *req)
{
    if (!req)
        return;
    fs_handle_put(ctx->vm, req->fh);
    req->fh = nullptr;
    if (req->iov && req->iov != req->inline_iov)
        free(req->iov);
    req->iov = nullptr;
    ctx->free_stack[ctx->free_top++] = req->pool_idx;
}

static void fs_uring_push_cqe(FsUringCtx *ctx, uint64_t user_data, int64_t result, uint32_t status, uint32_t seq)
{
    MimeFsRing *gr = ctx->guest_ring;
    /* spin briefly if guest CQ is completely full (cannot happen when guest bounds outstanding <= 255). */
    while ((uint32_t)(ctx->cq_tail - __atomic_load_n(&gr->cq_head, __ATOMIC_ACQUIRE)) >= MIME_FS_RING_SLOTS) {
        if (atomic_load_explicit(&ctx->stop, memory_order_acquire))
            return;
        mime_vm_raise_irq(ctx->vm, MIME_IRQ_FS_IO);
        struct timespec ts = {.tv_sec = 0, .tv_nsec = 100000};
        nanosleep(&ts, nullptr);
    }
    MimeFsCqe *cqe = &gr->cq[ctx->cq_tail & MIME_FS_RING_MASK];
    cqe->user_data = user_data;
    cqe->result = result;
    cqe->status = status;
    cqe->seq = seq;
    ctx->cq_tail++;
}

static struct io_uring_sqe *fs_uring_get_sqe(FsUringCtx *ctx)
{
    struct io_uring_sqe *sqe = io_uring_get_sqe(&ctx->ring);
    if (!sqe) {
        io_uring_submit(&ctx->ring);
        sqe = io_uring_get_sqe(&ctx->ring);
    }
    return sqe;
}

static void fs_uring_arm_kick(FsUringCtx *ctx)
{
    if (ctx->kick_armed)
        return;
    struct io_uring_sqe *ksqe = fs_uring_get_sqe(ctx);
    if (!ksqe)
        return;
    io_uring_prep_poll_add(ksqe, ctx->kick_fd, POLLIN);
    io_uring_sqe_set_data(ksqe, (void *)(uintptr_t)FS_URING_KICK_TAG);
    ctx->kick_armed = true;
}

static void fs_uring_prep_req(struct io_uring_sqe *usqe, FsUringReq *req)
{
    if (req->op == MIME_FS_OP_READV) {
        io_uring_prep_readv(usqe, req->fh->fd, &req->iov[req->iov_cursor], req->iov_count - req->iov_cursor,
                            req->offset + req->done);
    } else if (req->op == MIME_FS_OP_WRITEV) {
        io_uring_prep_writev(usqe, req->fh->fd, &req->iov[req->iov_cursor], req->iov_count - req->iov_cursor,
                             req->offset + req->done);
    } else {
        io_uring_prep_fsync(usqe, req->fh->fd, 0);
    }
    io_uring_sqe_set_data(usqe, req);
}

static uint32_t fs_uring_advance_iov(FsUringReq *req, uint64_t bytes)
{
    uint32_t idx = req->iov_cursor;
    while (idx < req->iov_count && bytes > 0) {
        size_t seg = req->iov[idx].iov_len;
        if (bytes >= seg) {
            bytes -= seg;
            idx++;
        } else {
            req->iov[idx].iov_base = (uint8_t *)req->iov[idx].iov_base + bytes;
            req->iov[idx].iov_len = seg - (size_t)bytes;
            bytes = 0;
        }
    }
    req->iov_cursor = idx;
    return req->iov_count - idx;
}

static bool fs_uring_drain_sq(FsUringCtx *ctx, bool *completed_any)
{
    MimeVm *vm = ctx->vm;
    MimeFsRing *gr = ctx->guest_ring;
    uint32_t sq_tail = __atomic_load_n(&gr->sq_tail, __ATOMIC_ACQUIRE);
    bool popped_any = false;

    while (ctx->sq_head != sq_tail && ctx->inflight_count < FS_URING_MAX_INFLIGHT) {
        uint32_t cq_used = (uint32_t)(ctx->cq_tail - __atomic_load_n(&gr->cq_head, __ATOMIC_ACQUIRE));
        if (cq_used + ctx->inflight_count >= MIME_FS_RING_SLOTS)
            break;

        /* snapshot SQE fields once to avoid TOCTOU against guest RAM. */
        MimeFsSqe sqe = gr->sq[ctx->sq_head & MIME_FS_RING_MASK];
        ctx->sq_head++;
        popped_any = true;

        if (sqe.op == MIME_FS_OP_NOP) {
            fs_uring_push_cqe(ctx, sqe.user_data, 0, MIME_HC_STATUS_OK, sqe.seq);
            *completed_any = true;
            continue;
        }
        if (sqe.op != MIME_FS_OP_READV && sqe.op != MIME_FS_OP_WRITEV && sqe.op != MIME_FS_OP_FSYNC) {
            fs_uring_push_cqe(ctx, sqe.user_data, -EINVAL, MIME_HC_STATUS_INVALID, sqe.seq);
            *completed_any = true;
            continue;
        }

        MimeFsHandle *fh = fs_handle_get(vm, sqe.handle);
        if (!fh || fh->fd < 0) {
            fs_handle_put(vm, fh);
            fs_uring_push_cqe(ctx, sqe.user_data, -EBADF, MIME_HC_STATUS_INVALID, sqe.seq);
            *completed_any = true;
            continue;
        }

        if (sqe.op == MIME_FS_OP_FSYNC) {
            if (fh->is_link) {
                fs_handle_put(vm, fh);
                fs_uring_push_cqe(ctx, sqe.user_data, 0, MIME_HC_STATUS_OK, sqe.seq);
                *completed_any = true;
                continue;
            }
            FsUringReq *req = fs_uring_req_alloc(ctx);
            if (!req) {
                fs_handle_put(vm, fh);
                fs_uring_push_cqe(ctx, sqe.user_data, -ENOMEM, MIME_HC_STATUS_NO_MEMORY, sqe.seq);
                *completed_any = true;
                continue;
            }
            struct io_uring_sqe *usqe = fs_uring_get_sqe(ctx);
            if (!usqe) {
                req->fh = fh;
                fs_uring_req_free(ctx, req);
                fs_uring_push_cqe(ctx, sqe.user_data, -EAGAIN, MIME_HC_STATUS_IO_ERROR, sqe.seq);
                *completed_any = true;
                continue;
            }
            req->fh = fh;
            req->user_data = sqe.user_data;
            req->op = sqe.op;
            req->seq = sqe.seq;
            fs_uring_req_link(ctx, req);
            fs_uring_prep_req(usqe, req);
            continue;
        }

        /* READV / WRITEV */
        if (fh->is_link) {
            fs_handle_put(vm, fh);
            fs_uring_push_cqe(ctx, sqe.user_data, sqe.op == MIME_FS_OP_WRITEV ? -EACCES : 0,
                              sqe.op == MIME_FS_OP_WRITEV ? MIME_HC_STATUS_ACCESS_DENIED : MIME_HC_STATUS_OK, sqe.seq);
            *completed_any = true;
            continue;
        }
        if (fh->is_dir) {
            fs_handle_put(vm, fh);
            fs_uring_push_cqe(ctx, sqe.user_data, -EISDIR, MIME_HC_STATUS_IS_DIRECTORY, sqe.seq);
            *completed_any = true;
            continue;
        }

        bool ext = (sqe.flags & MIME_FS_SQE_EXT_IOV) != 0;
        uint32_t max_allowed = ext ? FS_URING_MAX_IOV : MIME_FS_MAX_INLINE_IOV;
        if (sqe.iov_count > max_allowed) {
            fs_handle_put(vm, fh);
            fs_uring_push_cqe(ctx, sqe.user_data, -EINVAL, MIME_HC_STATUS_INVALID, sqe.seq);
            *completed_any = true;
            continue;
        }
        if (sqe.iov_count == 0) {
            fs_handle_put(vm, fh);
            fs_uring_push_cqe(ctx, sqe.user_data, 0, MIME_HC_STATUS_OK, sqe.seq);
            *completed_any = true;
            continue;
        }

        const MimeFsIov *src_iov = sqe.iov;
        if (ext) {
            src_iov = mime_vm_phys_array_ro(vm, sqe.iov[0].gpa, sqe.iov_count, sizeof(MimeFsIov));
            if (!src_iov) {
                fs_handle_put(vm, fh);
                fs_uring_push_cqe(ctx, sqe.user_data, -EFAULT, MIME_HC_STATUS_INVALID, sqe.seq);
                *completed_any = true;
                continue;
            }
        }

        FsUringReq *req = fs_uring_req_alloc(ctx);
        if (!req) {
            fs_handle_put(vm, fh);
            fs_uring_push_cqe(ctx, sqe.user_data, -ENOMEM, MIME_HC_STATUS_NO_MEMORY, sqe.seq);
            *completed_any = true;
            continue;
        }
        if (sqe.iov_count > MIME_FS_MAX_INLINE_IOV) {
            req->iov = calloc(sqe.iov_count, sizeof(struct iovec));
            if (!req->iov) {
                req->fh = fh;
                fs_uring_req_free(ctx, req);
                fs_uring_push_cqe(ctx, sqe.user_data, -ENOMEM, MIME_HC_STATUS_NO_MEMORY, sqe.seq);
                *completed_any = true;
                continue;
            }
        } else {
            req->iov = req->inline_iov;
        }

        /* translate every guest GPA directly into host VA (zero bounce buffers, zero memcpy). */
        uint32_t out_cnt = 0;
        uint64_t total_len = 0;
        bool bad_iov = false;
        for (uint32_t i = 0; i < sqe.iov_count; i++) {
            uint64_t gpa = src_iov[i].gpa;
            uint32_t len = src_iov[i].len;
            if (len == 0)
                continue;
            if (__builtin_add_overflow(total_len, (uint64_t)len, &total_len) || total_len > FS_URING_MAX_BYTES) {
                bad_iov = true;
                break;
            }
            void *host_va = nullptr;
            if (sqe.op == MIME_FS_OP_READV) {
                host_va = mime_vm_phys_rw(vm, gpa, (size_t)len);
            } else {
                const void *ro = mime_vm_phys_ro(vm, gpa, (size_t)len);
                host_va = (void *)(uintptr_t)ro;
            }
            if (!host_va) {
                bad_iov = true;
                break;
            }
            req->iov[out_cnt].iov_base = host_va;
            req->iov[out_cnt].iov_len = (size_t)len;
            out_cnt++;
        }
        if (bad_iov) {
            req->fh = fh;
            fs_uring_req_free(ctx, req);
            fs_uring_push_cqe(ctx, sqe.user_data, -EFAULT, MIME_HC_STATUS_INVALID, sqe.seq);
            *completed_any = true;
            continue;
        }
        if (out_cnt == 0 || total_len == 0) {
            req->fh = fh;
            fs_uring_req_free(ctx, req);
            fs_uring_push_cqe(ctx, sqe.user_data, 0, MIME_HC_STATUS_OK, sqe.seq);
            *completed_any = true;
            continue;
        }

        struct io_uring_sqe *usqe = fs_uring_get_sqe(ctx);
        if (!usqe) {
            req->fh = fh;
            fs_uring_req_free(ctx, req);
            fs_uring_push_cqe(ctx, sqe.user_data, -EAGAIN, MIME_HC_STATUS_IO_ERROR, sqe.seq);
            *completed_any = true;
            continue;
        }

        req->fh = fh;
        req->user_data = sqe.user_data;
        req->offset = sqe.offset;
        req->total_len = total_len;
        req->op = sqe.op;
        req->seq = sqe.seq;
        req->iov_count = out_cnt;
        if (sqe.op == MIME_FS_OP_WRITEV) {
            req->has_path = fs_copy_path(vm, fh, req->path, sizeof(req->path));
            if (req->has_path)
                mime_fswatch_self(req->path, MIME_FSWATCH_MODIFY);
            if ((fh->frozen & (MIME_FS_TIME_WRITE | MIME_FS_TIME_CHANGE)) &&
                mime_fs_fstat(fh->fd, &req->before) == 0) {
                mime_fs_times(req->has_path ? req->path : nullptr, fh->fd, &req->before, &req->kept);
                req->keeping = true;
            }
        }
        fs_uring_req_link(ctx, req);
        fs_uring_prep_req(usqe, req);
    }

    if (popped_any)
        __atomic_store_n(&gr->sq_head, ctx->sq_head, __ATOMIC_RELEASE);
    return popped_any;
}

static bool fs_uring_harvest_cq(FsUringCtx *ctx, bool *completed_any)
{
    MimeVm *vm = ctx->vm;
    struct io_uring_cqe *cqe;
    unsigned head;
    unsigned count = 0;
    bool resubmit_any = false;

    io_uring_for_each_cqe(&ctx->ring, head, cqe) {
        count++;
        uint64_t tag = cqe->user_data;
        int32_t res = cqe->res;

        if (tag == FS_URING_KICK_TAG) {
            uint64_t val = 0;
            if (read(ctx->kick_fd, &val, sizeof(val)) < 0) {}
            ctx->kick_armed = false;
            continue;
        }

        FsUringReq *req = (FsUringReq *)(uintptr_t)tag;
        if (!req)
            continue;

        if ((res == -EINTR || res == -EAGAIN) && req->retries < FS_URING_MAX_RETRIES) {
            struct io_uring_sqe *usqe = io_uring_get_sqe(&ctx->ring);
            if (usqe) {
                req->retries++;
                fs_uring_prep_req(usqe, req);
                resubmit_any = true;
                continue;
            }
        }

        if (req->op == MIME_FS_OP_WRITEV && res > 0) {
            req->done += (uint64_t)res;
            if (req->done < req->total_len) {
                uint32_t rem = fs_uring_advance_iov(req, (uint64_t)res);
                if (rem > 0) {
                    struct io_uring_sqe *usqe = io_uring_get_sqe(&ctx->ring);
                    if (usqe) {
                        fs_uring_prep_req(usqe, req);
                        resubmit_any = true;
                        continue;
                    }
                }
            }
        } else if (req->op == MIME_FS_OP_READV && res > 0) {
            req->done += (uint64_t)res;
        }

        uint32_t status = MIME_HC_STATUS_OK;
        int64_t result = 0;
        if (res < 0) {
            if (req->done > 0) {
                result = (int64_t)req->done;
                status = MIME_HC_STATUS_OK;
            } else {
                result = (int64_t)res;
                status = (uint32_t)errno_status(-res);
            }
        } else if (req->op == MIME_FS_OP_FSYNC) {
            result = 0;
            status = MIME_HC_STATUS_OK;
        } else {
            result = (int64_t)req->done;
            status = MIME_HC_STATUS_OK;
        }

        if (req->op == MIME_FS_OP_WRITEV) {
            if (req->has_path)
                mime_fswatch_self(req->path, MIME_FSWATCH_MODIFY);
            if (req->done > 0) {
                if (req->keeping)
                    times_after_write(req->fh, req->has_path ? req->path : nullptr, &req->before, &req->kept);
                mime_fs_touch_access(req->fh, false);
            }
            if (result >= 0 && req->done < req->total_len)
                mime_warn("fs: uring write of %llu bytes at %llu to %s stopped after %llu bytes",
                          (unsigned long long)req->total_len, (unsigned long long)req->offset,
                          req->has_path ? req->path : "", (unsigned long long)req->done);
        }

        uint64_t ud = req->user_data;
        uint32_t seq = req->seq;
        fs_uring_req_unlink(ctx, req);
        fs_uring_req_free(ctx, req);
        fs_uring_push_cqe(ctx, ud, result, status, seq);
        *completed_any = true;
    }

    if (count > 0)
        io_uring_cq_advance(&ctx->ring, count);
    return resubmit_any;
}

static void *fs_uring_worker(void *arg)
{
    FsUringCtx *ctx = arg;
    MimeVm *vm = ctx->vm;
    MimeFsRing *gr = ctx->guest_ring;
    mime_set_thread_name("mime-fs-uring");
    (void)setpriority(PRIO_PROCESS, 0, -15);

    while (!atomic_load_explicit(&ctx->stop, memory_order_acquire)) {
        __atomic_store_n(&gr->host_idle, 0, __ATOMIC_RELEASE);

        bool completed_any = false;
        bool resubmit = fs_uring_harvest_cq(ctx, &completed_any);
        bool popped = fs_uring_drain_sq(ctx, &completed_any);

        if (completed_any) {
            __atomic_store_n(&gr->cq_tail, ctx->cq_tail, __ATOMIC_RELEASE);
            mime_vm_raise_irq(vm, MIME_IRQ_FS_IO);
        }

        if (resubmit || popped) {
            fs_uring_arm_kick(ctx);
            int sr = io_uring_submit(&ctx->ring);
            if (sr < 0 && sr != -EINTR)
                mime_warn("fs: io_uring_submit failed: %s", strerror(-sr));
            /* immediately check for fast completions / newly queued guest SQEs before going idle. */
            struct io_uring_cqe *peek = nullptr;
            if (io_uring_peek_cqe(&ctx->ring, &peek) == 0)
                continue;
            if (__atomic_load_n(&gr->sq_tail, __ATOMIC_ACQUIRE) != ctx->sq_head &&
                ctx->inflight_count < FS_URING_MAX_INFLIGHT) {
                uint32_t cq_used = (uint32_t)(ctx->cq_tail - __atomic_load_n(&gr->cq_head, __ATOMIC_ACQUIRE));
                if (cq_used + ctx->inflight_count < MIME_FS_RING_SLOTS)
                    continue;
            }
        }

        /* Dekker protocol: publish host_idle=1 with SEQ_CST, then re-check sq_tail and stop before waiting. */
        fs_uring_arm_kick(ctx);
        __atomic_store_n(&gr->host_idle, 1, __ATOMIC_SEQ_CST);

        if (atomic_load_explicit(&ctx->stop, memory_order_acquire))
            break;

        uint32_t sq_tail = __atomic_load_n(&gr->sq_tail, __ATOMIC_ACQUIRE);
        uint32_t cq_used = (uint32_t)(ctx->cq_tail - __atomic_load_n(&gr->cq_head, __ATOMIC_ACQUIRE));
        if (sq_tail != ctx->sq_head && ctx->inflight_count < FS_URING_MAX_INFLIGHT &&
            cq_used + ctx->inflight_count < MIME_FS_RING_SLOTS) {
            __atomic_store_n(&gr->host_idle, 0, __ATOMIC_RELEASE);
            continue;
        }

        struct io_uring_cqe *peek = nullptr;
        if (io_uring_peek_cqe(&ctx->ring, &peek) == 0) {
            __atomic_store_n(&gr->host_idle, 0, __ATOMIC_RELEASE);
            continue;
        }

        if (sq_tail != ctx->sq_head && ctx->inflight_count == 0 && cq_used >= MIME_FS_RING_SLOTS) {
            /* defensive: guest CQ full with pending SQEs and nothing in flight; nudge guest and bound wait. */
            mime_vm_raise_irq(vm, MIME_IRQ_FS_IO);
            struct __kernel_timespec ts = {.tv_sec = 0, .tv_nsec = 1000000};
            struct io_uring_cqe *wait_cqe = nullptr;
            io_uring_submit(&ctx->ring);
            (void)io_uring_wait_cqe_timeout(&ctx->ring, &wait_cqe, &ts);
            continue;
        }

        int wr = io_uring_submit_and_wait(&ctx->ring, 1);
        if (wr < 0 && wr != -EINTR && wr != -EAGAIN) {
            mime_warn("fs: io_uring_submit_and_wait failed: %s", strerror(-wr));
            struct timespec ts = {.tv_sec = 0, .tv_nsec = 1000000};
            nanosleep(&ts, nullptr);
        }
    }

    __atomic_store_n(&gr->host_idle, 0, __ATOMIC_RELEASE);
    return nullptr;
}

static uint64_t fs_ring_setup(MimeVm *vm, uint64_t pa, uint64_t size)
{
    if (size < sizeof(MimeFsRing))
        return MIME_HC_STATUS_INVALID;
    MimeFsRing *ring = mime_vm_phys_rw(vm, pa, sizeof(MimeFsRing));
    if (!ring || ring->magic != MIME_FS_RING_MAGIC)
        return MIME_HC_STATUS_INVALID;

    mime_fs_ring_destroy(vm);

    FsUringCtx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx)
        return MIME_HC_STATUS_NO_MEMORY;
    ctx->vm = vm;
    ctx->guest_ring = ring;
    ctx->kick_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (ctx->kick_fd < 0) {
        int err = errno;
        free(ctx);
        return errno_status(err);
    }

    int ur = io_uring_queue_init(FS_URING_ENTRIES, &ctx->ring, 0);
    if (ur < 0) {
        close(ctx->kick_fd);
        free(ctx);
        return errno_status(-ur);
    }
    ctx->ring_inited = true;
    for (uint32_t i = 0; i < FS_URING_MAX_INFLIGHT; i++)
        ctx->free_stack[i] = (uint16_t)(FS_URING_MAX_INFLIGHT - 1u - i);
    ctx->free_top = FS_URING_MAX_INFLIGHT;
    ctx->sq_head = __atomic_load_n(&ring->sq_head, __ATOMIC_RELAXED);
    ctx->cq_tail = __atomic_load_n(&ring->cq_tail, __ATOMIC_RELAXED);

    pthread_mutex_lock(&g_fs_ring_lock);
    vm->fs_ring = ring;
    vm->fs_ring_pa = pa;
    /* let kvm.c unregister any previous ioeventfd before installing and atomically publishing ctx->kick_fd. */
    (void)mime_kvm_register_fs_kick(vm, ctx->kick_fd);

    if (pthread_create(&ctx->thread, nullptr, fs_uring_worker, ctx) != 0) {
        __atomic_store_n(&vm->fs_kick_fd, -1, __ATOMIC_RELEASE);
        vm->fs_ring = nullptr;
        vm->fs_ring_pa = 0;
        pthread_mutex_unlock(&g_fs_ring_lock);
        io_uring_queue_exit(&ctx->ring);
        close(ctx->kick_fd);
        free(ctx);
        return MIME_HC_STATUS_NO_MEMORY;
    }
    ctx->thread_started = true;
    vm->fs_uring_ctx = ctx;
    pthread_mutex_unlock(&g_fs_ring_lock);
    return MIME_HC_STATUS_OK;
}
#endif

void mime_fs_ring_destroy(MimeVm *vm)
{
#ifdef __linux__
    if (!vm)
        return;
    pthread_mutex_lock(&g_fs_ring_lock);
    FsUringCtx *ctx = vm->fs_uring_ctx;
    vm->fs_uring_ctx = nullptr;
    vm->fs_ring = nullptr;
    vm->fs_ring_pa = 0;
    __atomic_store_n(&vm->fs_kick_fd, -1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_fs_ring_lock);
    if (!ctx)
        return;

    atomic_store_explicit(&ctx->stop, true, memory_order_release);
    if (ctx->kick_fd >= 0) {
        uint64_t one = 1;
        if (write(ctx->kick_fd, &one, sizeof(one)) < 0) {}
    }
    if (ctx->thread_started)
        pthread_join(ctx->thread, nullptr);
    /* exit io_uring first so the host kernel drops all references to in-flight iovecs/fds. */
    if (ctx->ring_inited)
        io_uring_queue_exit(&ctx->ring);
    while (ctx->inflight_head) {
        FsUringReq *req = ctx->inflight_head;
        fs_uring_req_unlink(ctx, req);
        fs_uring_req_free(ctx, req);
    }
    if (ctx->kick_fd >= 0)
        close(ctx->kick_fd);
    free(ctx);
#else
    (void)vm;
#endif
}


/*
 * store guest security descriptors in file extended attributes so they survive renames and restarts.
 * filesystems without attributes and host-owned files use a session-only table keyed by device and inode.
 */
#ifdef __APPLE__
#define SD_ATTRIBUTE "mime.security"
#define sd_get_attribute(path, buf, size) getxattr((path), SD_ATTRIBUTE, (buf), (size), 0, 0)
#define sd_set_attribute(path, buf, size) setxattr((path), SD_ATTRIBUTE, (buf), (size), 0, 0)
#define sd_remove_attribute(path) removexattr((path), SD_ATTRIBUTE, 0)
#else
#define SD_ATTRIBUTE "user.mime.security"
#define sd_get_attribute(path, buf, size) lgetxattr((path), SD_ATTRIBUTE, (buf), (size))
#define sd_set_attribute(path, buf, size) lsetxattr((path), SD_ATTRIBUTE, (buf), (size), 0)
#define sd_remove_attribute(path) lremovexattr((path), SD_ATTRIBUTE)
#endif

/* the object id ntfs keeps with a file, sixteen bytes, kept the same way. */
#ifdef __APPLE__
#define OBJECT_ID_ATTRIBUTE "mime.objectid"
#define object_id_get(path, buf) getxattr((path), OBJECT_ID_ATTRIBUTE, (buf), 16, 0, 0)
#define object_id_set(path, buf) setxattr((path), OBJECT_ID_ATTRIBUTE, (buf), 16, 0, 0)
#else
#define OBJECT_ID_ATTRIBUTE "user.mime.objectid"
#define object_id_get(path, buf) lgetxattr((path), OBJECT_ID_ATTRIBUTE, (buf), 16)
#define object_id_set(path, buf) lsetxattr((path), OBJECT_ID_ATTRIBUTE, (buf), 16, 0)
#endif

static uint64_t fs_object_id(MimeVm *vm, MimeFsHandle *fh, uint64_t pa, bool create)
{
    uint8_t *id = mime_vm_phys_rw(vm, pa, 16);
    if (!id || !fh->host_path)
        return MIME_HC_STATUS_INVALID;
    uint8_t stored[16];
    if (object_id_get(fh->host_path, stored) == 16) {
        memcpy(id, stored, 16);
        return MIME_HC_STATUS_OK;
    }
    if (errno != ENODATA
#ifdef ENOATTR
        && errno != ENOATTR
#endif
    )
        return MIME_HC_STATUS_INVALID;
    if (!create)
        return MIME_HC_STATUS_NOT_FOUND;
    return object_id_set(fh->host_path, id) == 0 ? MIME_HC_STATUS_OK : MIME_HC_STATUS_INVALID;
}

#define SD_MAX_BYTES (64u << 10)

typedef struct SdMemory {
    dev_t dev;
    ino_t ino;
    uint32_t length;
    uint8_t *data;
} SdMemory;

static SdMemory *g_sd_memory;
static size_t g_sd_memory_count;

static SdMemory *sd_memory_find(const struct stat *st)
{
    for (size_t i = 0; i < g_sd_memory_count; i++)
        if (g_sd_memory[i].dev == st->st_dev && g_sd_memory[i].ino == st->st_ino)
            return &g_sd_memory[i];
    return NULL;
}

static void sd_memory_forget(const struct stat *st)
{
    SdMemory *m = sd_memory_find(st);
    if (!m)
        return;
    free(m->data);
    *m = g_sd_memory[--g_sd_memory_count];
}

static void sd_memory_set(const struct stat *st, const void *data, uint32_t length)
{
    SdMemory *m = sd_memory_find(st);
    if (!length) {
        sd_memory_forget(st);
        return;
    }
    if (!m) {
        g_sd_memory = mime_xrealloc(g_sd_memory, (g_sd_memory_count + 1) * sizeof(*g_sd_memory));
        m = &g_sd_memory[g_sd_memory_count++];
        m->dev = st->st_dev;
        m->ino = st->st_ino;
        m->data = NULL;
    }
    m->data = mime_xrealloc(m->data, length);
    memcpy(m->data, data, length);
    m->length = length;
}

/* returns the stored descriptor length, 0 if absent, and bytes if they fit. */
static ssize_t sd_read_path(const char *path, bool memory_only, void *buf, size_t capacity)
{
    if (!memory_only) {
        ssize_t n = sd_get_attribute(path, buf, capacity);
        if (n >= 0)
            return n;
        if (errno == ERANGE) {
            n = sd_get_attribute(path, NULL, 0);
            if (n >= 0)
                return n;
        }
    }
    /* only descriptors that could not be persisted need table entries. */
    if (!g_sd_memory_count)
        return 0;
    struct stat st;
    if (lstat(path, &st) != 0)
        return 0;
    SdMemory *m = sd_memory_find(&st);
    if (!m)
        return 0;
    if (m->length <= capacity)
        memcpy(buf, m->data, m->length);
    return m->length;
}

/*
 * cache paths without descriptors, since most opens check parent directories that have none. guest descriptor
 * changes and renames invalidate the cache. host-side descriptor changes remain unseen until that
 * invalidation.
 */
#define SD_NEGATIVE_SLOTS 4096
static struct {
    uint64_t hash;
    uint32_t generation;
} g_sd_negative[SD_NEGATIVE_SLOTS];
static uint32_t g_sd_generation = 1;

static uint64_t path_hash(const char *path, size_t length)
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < length; i++)
        h = (h ^ (uint8_t)path[i]) * 1099511628211ull;
    return h | 1;
}

static bool sd_known_empty(const char *path, size_t length)
{
    uint64_t h = path_hash(path, length);
    return g_sd_negative[h % SD_NEGATIVE_SLOTS].hash == h && g_sd_negative[h % SD_NEGATIVE_SLOTS].generation == g_sd_generation;
}

static void sd_note_empty(const char *path, size_t length)
{
    uint64_t h = path_hash(path, length);
    g_sd_negative[h % SD_NEGATIVE_SLOTS].hash = h;
    g_sd_negative[h % SD_NEGATIVE_SLOTS].generation = g_sd_generation;
}

/*
 * finds the closest descriptor from the file up to the volume root. the result packs ancestor distance in the
 * high half and descriptor length in the low half; length 0 means absent.
 */
static uint64_t sd_nearest(MimeVm *vm, uint32_t volume, const char *host_path, void *buf, uint64_t capacity, uint64_t up,
                           uint64_t *result)
{
    bool system = volume == MIME_FS_VOLUME_SYSTEM;
    char path[MIME_PATH_MAX];
    mime_strlcpy(path, host_path, sizeof(path));
    size_t root = system ? strlen(vm->paths->drive_c) : 0;
    uint64_t distance = 0;
    for (uint64_t i = 0; i < up; i++) {
        char *slash = strrchr(path, '/');
        if (!slash || (size_t)(slash - path) < root || !system)
            return MIME_HC_STATUS_NOT_FOUND;
        *slash = 0;
        if (!path[0])
            return MIME_HC_STATUS_NOT_FOUND;
    }
    uint8_t scratch[16];
    for (;;) {
        size_t length = strlen(path);
        /* cache absent file and directory descriptors until a descriptor or name changes. */
        bool above = system;
        ssize_t n = above && sd_known_empty(path, length) ? 0 : sd_read_path(path, !system, buf ? buf : scratch, buf ? capacity : 0);
        if (n > 0) {
            *result = (distance << 32) | (uint64_t)n;
            return (uint64_t)n > capacity ? MIME_HC_STATUS_NO_MEMORY : MIME_HC_STATUS_OK;
        }
        if (above && n == 0)
            sd_note_empty(path, length);
        if (!system || length <= root)
            break;
        char *slash = strrchr(path, '/');
        if (!slash || (size_t)(slash - path) < root)
            break;
        *slash = 0;
        distance++;
    }
    *result = 0;
    return MIME_HC_STATUS_OK;
}

/* returns the nearest descriptor with open results to avoid a second guest exit. */
static void open_fill_sd(MimeVm *vm, MimeFsOpen *req, const char *path)
{
    req->sd_length = 0;
    req->sd_distance = 0;
    req->sd_status = MIME_HC_STATUS_OK;
    if (!(req->flags & MIME_FS_OPEN_WANT_SD))
        return;
    uint64_t result = 0;
    pthread_mutex_lock(&vm->fs_lock);
    uint64_t status = sd_nearest(vm, req->volume, path, req->sd_data, sizeof(req->sd_data), 0, &result);
    pthread_mutex_unlock(&vm->fs_lock);
    req->sd_status = (uint32_t)status;
    req->sd_length = (uint32_t)result;
    req->sd_distance = (uint32_t)(result >> 32);
}

static uint64_t fs_get_sd(MimeVm *vm, MimeFsHandle *fh, uint64_t pa, uint64_t capacity, uint64_t up, uint64_t *result)
{
    void *buf = capacity ? mime_vm_phys_rw(vm, pa, (size_t)capacity) : NULL;
    if (capacity && !buf)
        return MIME_HC_STATUS_INVALID;
    return sd_nearest(vm, fh->volume, fh->host_path, buf, capacity, up, result);
}

static uint64_t fs_set_sd(MimeVm *vm, MimeFsHandle *fh, uint64_t pa, uint64_t length)
{
    g_sd_generation++;
    const void *buf = length ? mime_vm_phys_ro(vm, pa, (size_t)length) : NULL;
    if (length > SD_MAX_BYTES || (length && !buf))
        return MIME_HC_STATUS_INVALID;
    struct stat st;
    if (lstat(fh->host_path, &st) != 0)
        return errno_status(errno);
    if (fh->volume == MIME_FS_VOLUME_SYSTEM) {
        if (!length) {
            sd_remove_attribute(fh->host_path);
            sd_memory_forget(&st);
            return MIME_HC_STATUS_OK;
        }
        if (sd_set_attribute(fh->host_path, buf, length) == 0) {
            sd_memory_forget(&st);
            return MIME_HC_STATUS_OK;
        }
    }
    sd_memory_set(&st, buf, (uint32_t)length);
    return MIME_HC_STATUS_OK;
}

/* the entry of a directory that has the name in other letters, with its spelling in found. */
bool mime_fs_find_entry(const char *dir, const char *leaf, char *found, size_t size)
{
    bool known;
    found[0] = 0;
    if (mime_dir_spelling(dir, leaf, found, &known))
        return true;
    if (known || strlen(leaf) >= size)
        return false;
    DIR *d = opendir_quiet(dir);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (strlen(e->d_name) == strlen(leaf) && mime_names_same(e->d_name, leaf)) {
            mime_strlcpy(found, e->d_name, size);
            break;
        }
    }
    if (d)
        closedir(d);
    return found[0] != 0;
}

/* the handle with the number, for the code that works on two of them. */
MimeFsHandle *mime_fs_handle(MimeVm *vm, uint64_t h)
{
    MimeFsHandle *fh = nullptr;
    pthread_mutex_lock(&vm->fs_lock);
    if (h && h <= vm->fs_handle_slots)
        fh = *mime_fs_handle_slot(vm, (uint32_t)(h - 1));
    pthread_mutex_unlock(&vm->fs_lock);
    return fh;
}

/*
 * renames a file or directory relative to another handle. case-insensitive replacements use the existing
 * spelling; renaming the same entry uses the requested spelling to support case changes. update open handle
 * paths for the entry and its descendants.
 */
static uint64_t fs_rename(MimeVm *vm, const uint64_t a[8])
{
    uint64_t status = MIME_HC_STATUS_INVALID;
    MimeFsHandle *src = fs_handle_get(vm, a[1]), *dir = a[2] ? fs_handle_get(vm, a[2]) : nullptr;
    char src_path[MIME_PATH_MAX], dir_buf[MIME_PATH_MAX], own_dir[MIME_PATH_MAX];
    /* no directory handle is a new name in the file's own directory. */
    if (!src || !fs_copy_path(vm, src, src_path, sizeof(src_path)) ||
        (a[2] && (!dir || !dir->is_dir || src->volume != dir->volume || !fs_copy_path(vm, dir, dir_buf, sizeof(dir_buf)))))
        goto out;
    if (!dir) {
        mime_strlcpy(own_dir, src_path, sizeof(own_dir));
        char *slash = strrchr(own_dir, '/');
        if (!slash)
            goto out;
        if (slash == own_dir)
            slash++;
        *slash = 0;
    }
    const char *dir_path = dir ? dir_buf : own_dir;
    const uint16_t *wide = a[4] && a[4] < 256 ? mime_vm_phys_array_ro(vm, a[3], (size_t)a[4], sizeof(uint16_t)) : nullptr;
    if (!wide)
        goto out;
    char leaf[1024];
    mime_utf16_to_utf8(leaf, sizeof(leaf), wide, a[4]);
    if (!leaf[0] || strchr(leaf, '/') || !strcmp(leaf, ".") || !strcmp(leaf, ".."))
        goto out;
    bool replace = (a[5] & MIME_FS_RENAME_REPLACE) != 0;

    struct stat from;
    if (lstat(src_path, &from) != 0) {
        status = errno_status(errno);
        goto out;
    }
    char target[MIME_PATH_MAX], found[1024] = "";
    mime_path_join(target, sizeof(target), dir_path, leaf);
    struct stat there;
    bool exists = lstat(target, &there) == 0;
    /* a case-insensitive host finds another file under the new spelling too, so its own is looked up. */
    if (!exists || !(there.st_dev == from.st_dev && there.st_ino == from.st_ino)) {
        mime_fs_find_entry(dir_path, leaf, found, sizeof(found));
        if (found[0]) {
            char twin[MIME_PATH_MAX];
            struct stat other;
            mime_path_join(twin, sizeof(twin), dir_path, found);
            if (lstat(twin, &other) == 0 && (!exists || (other.st_dev == there.st_dev && other.st_ino == there.st_ino))) {
                exists = true;
                there = other;
                if (!(there.st_dev == from.st_dev && there.st_ino == from.st_ino))
                    mime_strlcpy(target, twin, sizeof(target));
            }
        }
    }
    bool same = exists && there.st_dev == from.st_dev && there.st_ino == from.st_ino;
    if (exists && !same) {
        if (!replace) {
            status = MIME_HC_STATUS_EXISTS;
            goto out;
        }
        /* a directory is never replaced, and neither is a file by a directory. */
        if (S_ISDIR(there.st_mode) || S_ISDIR(from.st_mode)) {
            status = MIME_HC_STATUS_ACCESS_DENIED;
            goto out;
        }
    }
    if (!strcmp(src_path, target)) {
        status = MIME_HC_STATUS_OK;
        goto out;
    }
    size_t from_length = strlen(src_path);
    if (S_ISDIR(from.st_mode) && !strncmp(target, src_path, from_length) && target[from_length] == '/')
        goto out;
    MimeFsTimes times = {};
    MimeFsStat known;
    if (src->fd >= 0 && mime_fs_fstat(src->fd, &known) == 0)
        mime_fs_times(src_path, src->fd, &known, &times);
    mime_fswatch_self(src_path, MIME_FSWATCH_MOVE_FROM);
    mime_fswatch_self(target, MIME_FSWATCH_MOVE_TO);
    if (rename(src_path, target) != 0) {
        mime_fswatch_self(src_path, MIME_FSWATCH_UNDO_MOVE);
        mime_fswatch_self(target, MIME_FSWATCH_UNDO_MOVE);
        status = errno_status(errno);
        goto out;
    }
    if (exists && !same && there.st_nlink <= 1)
        mime_fs_times_forget(&there);
    /* the file keeps its creation time, and its change time is now. a name it takes that lost a file lately gets that file's. */
    if (src->fd >= 0) {
        uint64_t tunneled, now = mime_fs_now();
        if (times.creation)
            mime_fs_tunnel_add(src_path, times.creation);
        bool tunnel = !exists && mime_fs_tunnel_take(target, &tunneled);
        mime_fs_times_set(target, src->fd, tunnel ? &tunneled : nullptr, &now);
    }
    /* the journal takes its place for good only when the directory says so. */
    if (src->volume == MIME_FS_VOLUME_SYSTEM && is_private_registry(vm, target))
        flush_parent(target);

    pthread_mutex_lock(&vm->fs_lock);
    g_sd_generation++;
    for (uint32_t i = 0; i < vm->fs_handle_slots; i++) {
        MimeFsHandle *fh = *mime_fs_handle_slot(vm, i);
        if (!fh || !fh->host_path)
            continue;
        if (exists && !same && !strcmp(fh->host_path, target)) {
            /* the replaced file lost its name; delete-on-close must not remove its replacement. */
            fh->delete_on_close = false;
        } else if (!strncmp(fh->host_path, src_path, from_length) &&
                   (fh->host_path[from_length] == '/' || !fh->host_path[from_length])) {
            char moved[MIME_PATH_MAX];
            snprintf(moved, sizeof(moved), "%s%s", target, fh->host_path + from_length);
            free(fh->host_path);
            fh->host_path = mime_xstrdup(moved);
        }
    }
    pthread_mutex_unlock(&vm->fs_lock);
    status = MIME_HC_STATUS_OK;
out:
    fs_handle_put(vm, dir);
    fs_handle_put(vm, src);
    return status;
}

/*
 * appends are written through a second descriptor of the file opened with O_APPEND, so the kernel puts every write at
 * the end under the file's own lock: guest writers and host programs that append alike cannot get in each other's
 * way. the offset the data went to is where the descriptor's position ended up, less what was written.
 */
static pthread_mutex_t g_append_lock = PTHREAD_MUTEX_INITIALIZER;

static int open_append_fd(const MimeFsHandle *fh)
{
#ifdef __linux__
    char path[64];
    snprintf(path, sizeof(path), "/proc/self/fd/%d", fh->fd);
    return open(path, O_WRONLY | O_APPEND | O_CLOEXEC);
#else
    char path[MIME_PATH_MAX];
    if (fcntl(fh->fd, F_GETPATH, path) < 0)
        return -1;
    return open(path, O_WRONLY | O_APPEND | O_CLOEXEC);
#endif
}

/* the bytes written, or -1 with errno set. */
static ssize_t append_write(MimeFsHandle *fh, const void *buf, size_t length, uint64_t *start)
{
    ssize_t done = 0;
    pthread_mutex_lock(&fh->append_lock);
    if (!fh->append_tried) {
        fh->append_tried = true;
        fh->append_fd = open_append_fd(fh);
    }
    if (fh->append_fd >= 0) {
        while ((size_t)done < length) {
            ssize_t part = write(fh->append_fd, (const char *)buf + done, length - (size_t)done);
            if (part < 0 && errno == EINTR)
                continue;
            if (part == 0)
                errno = ENOSPC;
            if (part <= 0) {
                if (done == 0)
                    done = -1;
                break;
            }
            done += part;
        }
        off_t end = done > 0 ? lseek(fh->append_fd, 0, SEEK_CUR) : 0;
        *start = end >= done && done > 0 ? (uint64_t)(end - done) : 0;
    } else {
        /* a file that cannot be opened again is appended to at the size it has, which guest writers still agree on. */
        pthread_mutex_lock(&g_append_lock);
        struct stat st;
        if (fstat(fh->fd, &st) < 0) {
            done = -1;
        } else {
            *start = (uint64_t)st.st_size;
            while ((size_t)done < length) {
                ssize_t part = pwrite(fh->fd, (const char *)buf + done, (size_t)(length - (size_t)done),
                                      (off_t)(*start + (uint64_t)done));
                if (part < 0 && errno == EINTR)
                    continue;
                if (part == 0)
                    errno = ENOSPC;
                if (part <= 0) {
                    if (done == 0)
                        done = -1;
                    break;
                }
                done += part;
            }
        }
        int inner = errno;
        pthread_mutex_unlock(&g_append_lock);
        errno = inner;
    }
    int saved = errno;
    pthread_mutex_unlock(&fh->append_lock);
    errno = saved;
    return done;
}

uint64_t mime_fs_hcall(MimeVm *vm, uint64_t nr, uint64_t regs[8])
{
    uint64_t status = MIME_HC_STATUS_OK;
    uint64_t a[8]; /* arguments, regs[1] doubles as the result. */
    memcpy(a, regs, sizeof(a));
    regs[1] = 0;
    switch (nr) {
    case MIME_HC_FS_OPEN: {
        MimeFsOpen *req = mime_vm_phys_rw(vm, a[1], sizeof(MimeFsOpen));
        status = req ? fs_open(vm, req) : MIME_HC_STATUS_INVALID;
        break;
    }
    case MIME_HC_GENUINE_OPEN: {
        /* microsoft's copy of a manifest entry, which the host keeps open, as a read-only handle the guest reads. */
        MimeFsInfo *info = mime_vm_phys_rw(vm, a[2], sizeof(MimeFsInfo));
        char path[MIME_PATH_MAX];
        int fd = info ? mime_genuine_dup((uint32_t)a[1], path, sizeof(path)) : -1;
        if (fd < 0) {
            status = MIME_HC_STATUS_NOT_FOUND;
            break;
        }
        MimeFsStat ms;
        if (mime_fs_fstat(fd, &ms) != 0) {
            close(fd);
            status = MIME_HC_STATUS_NOT_FOUND;
            break;
        }
        MimeFsHandle *fh = mime_xcalloc(1, sizeof(*fh));
        fh->fd = fd;
        fh->volume = MIME_FS_VOLUME_GENUINE;
        fh->no_access_update = true;
        fh->host_path = mime_xstrdup(path);
        uint64_t h = alloc_handle(vm, fh);
        if (!h) {
            close(fd);
            free(fh->host_path);
            free(fh);
            status = MIME_HC_STATUS_NO_MEMORY;
            break;
        }
        const char *name = strrchr(path, '/');
        fill_info(&ms, path, fd, name ? name + 1 : path, info);
        regs[1] = h;
        break;
    }
    case MIME_HC_FS_CLOSE:
        free_handle(vm, a[1]);
        break;
    case MIME_HC_FS_FLUSH: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        if (!fh) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        if (!fh->is_link) {
            /* the flush takes milliseconds and the other files must not wait for it, so it runs on a duplicate. */
            int fd = dup(fh->fd);
            if (fd < 0) {
                status = errno_status(errno);
            } else {
                status = flush_fd(fd);
                close(fd);
            }
        }
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_READ:
    case MIME_HC_FS_APPEND:
    case MIME_HC_FS_WRITE: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        uint8_t dummy = 0;
        void *rbuf = nullptr;
        const void *wbuf = nullptr;
        if (nr == MIME_HC_FS_READ)
            rbuf = a[4] ? mime_vm_phys_rw(vm, a[3], (size_t)a[4]) : &dummy;
        else
            wbuf = a[4] ? mime_vm_phys_ro(vm, a[3], (size_t)a[4]) : &dummy;
        if (!fh || (nr == MIME_HC_FS_READ ? !rbuf : !wbuf)) {
            fs_handle_put(vm, fh);
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        if (fh->is_link) {
            fs_handle_put(vm, fh);
            status = nr == MIME_HC_FS_WRITE ? MIME_HC_STATUS_ACCESS_DENIED : MIME_HC_STATUS_OK;
            break;
        }
        if (fh->is_dir) {
            fs_handle_put(vm, fh);
            status = MIME_HC_STATUS_IS_DIRECTORY;
            break;
        }
        char fpath_buf[MIME_PATH_MAX];
        const char *fpath = fs_copy_path(vm, fh, fpath_buf, sizeof(fpath_buf)) ? fpath_buf : nullptr;
        if (nr != MIME_HC_FS_READ && fpath)
            mime_fswatch_self(fpath, MIME_FSWATCH_MODIFY);
        MimeFsStat before = {};
        MimeFsTimes kept = {};
        bool keeping = nr != MIME_HC_FS_READ && (fh->frozen & (MIME_FS_TIME_WRITE | MIME_FS_TIME_CHANGE)) &&
                       mime_fs_fstat(fh->fd, &before) == 0;
        if (keeping)
            mime_fs_times(fpath, fh->fd, &before, &kept);
        ssize_t n;
        if (nr == MIME_HC_FS_READ) {
            n = 0;
            while ((uint64_t)n < a[4]) {
                ssize_t part = pread(fh->fd, (char *)rbuf + n, (size_t)(a[4] - (uint64_t)n),
                                     (off_t)(a[2] + (uint64_t)n));
                if (part < 0) {
                    if (errno == EINTR)
                        continue;
                    if (n == 0)
                        n = -1;
                    break;
                }
                if (part == 0)
                    break;
                n += part;
            }
            if (n < 0)
                status = errno_status(errno);
            else
                regs[1] = (uint64_t)n;
        } else if (nr == MIME_HC_FS_APPEND) {
            uint64_t start = 0;
            n = append_write(fh, wbuf, (size_t)a[4], &start);
            if (fpath)
                mime_fswatch_self(fpath, MIME_FSWATCH_MODIFY);
            if (n > 0) {
                if (keeping)
                    times_after_write(fh, fpath, &before, &kept);
                mime_fs_touch_access(fh, false);
                if ((uint64_t)n < a[4])
                    mime_warn("fs: append of %llu bytes to %s stopped after %lld bytes: %s", (unsigned long long)a[4],
                              fpath ? fpath : "", (long long)n, strerror(errno));
            }
            if (n < 0)
                status = errno_status(errno);
            else
                regs[1] = start;
        } else {
            n = 0;
            /* a write that comes back short is asked again for the rest: the guest takes a short count for a full disk. */
            while ((uint64_t)n < a[4]) {
                ssize_t part = pwrite(fh->fd, (const char *)wbuf + n, (size_t)(a[4] - (uint64_t)n),
                                      (off_t)(a[2] + (uint64_t)n));
                if (part < 0 && errno == EINTR)
                    continue;
                if (part == 0)
                    errno = ENOSPC;
                if (part <= 0) {
                    if (part < 0 && n == 0)
                        n = -1;
                    break;
                }
                n += part;
            }
            if (n >= 0 && (uint64_t)n < a[4])
                mime_warn("fs: write of %llu bytes at %llu to %s stopped after %lld bytes: %s", (unsigned long long)a[4],
                          (unsigned long long)a[2], fpath ? fpath : "", (long long)n, strerror(errno));
            if (fpath)
                mime_fswatch_self(fpath, MIME_FSWATCH_MODIFY);
            if (n > 0) {
                if (keeping)
                    times_after_write(fh, fpath, &before, &kept);
                mime_fs_touch_access(fh, false);
            }
            if (n < 0)
                status = errno_status(errno);
            else
                regs[1] = (uint64_t)n;
        }
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_VOLUME_QUERY: {
        MimeFsVolumeInfo *info = mime_vm_phys_rw(vm, a[2], sizeof(*info));
        char root[MIME_PATH_MAX];
        if (!info || !mime_fs_volume_root(vm, (uint32_t)a[1], root, sizeof(root))) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        /* the volume of the file asked about, so Z:\home tells the free space of /home and not of /. */
        MimeFsHandle *fh = fs_handle_get(vm, a[3]);
        struct statfs volume;
        int sr = fh && fh->volume == a[1] && fh->fd >= 0 ? fstatfs(fh->fd, &volume) : statfs(root[0] ? root : "/", &volume);
        int saved = errno;
        fs_handle_put(vm, fh);
        if (sr != 0) {
            status = errno_status(saved);
            break;
        }
        memset(info, 0, sizeof(*info));
        info->total_units = volume.f_blocks;
        info->available_units = volume.f_bavail;
        info->free_units = volume.f_bfree;
        info->bytes_per_unit = volume.f_bsize;
        break;
    }
    case MIME_HC_FS_QUERY: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        MimeFsInfo *info = mime_vm_phys_rw(vm, a[2], sizeof(MimeFsInfo));
        MimeFsStat st;
        if (!fh || !info) {
            fs_handle_put(vm, fh);
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        if (mime_fs_fstat(fh->fd, &st) != 0) {
            status = errno_status(errno);
        } else {
            char fpath[MIME_PATH_MAX];
            if (!fs_copy_path(vm, fh, fpath, sizeof(fpath)))
                fpath[0] = 0;
            const char *name = strrchr(fpath, '/');
            fill_info(&st, fpath, fh->fd, name ? name + 1 : fpath, info);
        }
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_READDIR: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        if (fh && fh->is_link) {
            fs_handle_put(vm, fh);
            regs[1] = 0;
            break;
        }
        /* batch directory entries to avoid one guest exit per entry. */
        uint64_t want = a[4] ? MIME_MIN(a[4], 64u) : 1;
        MimeFsDirEntry *de = mime_vm_phys_array_rw(vm, a[3], (size_t)want, sizeof(MimeFsDirEntry));
        if (!fh || !de || !fh->is_dir) {
            fs_handle_put(vm, fh);
            status = MIME_HC_STATUS_INVALID;
            break;
        }
#ifdef __linux__
        uint32_t rd_flags = (uint32_t)a[5];
        uint32_t pat_chars = (uint32_t)(a[5] >> 32);
        bool name_only = (rd_flags & MIME_READDIR_NAME_ONLY) != 0;
        const uint16_t *pat = nullptr;
        uint16_t pat_copy[260];
        if ((rd_flags & MIME_READDIR_HAS_PATTERN) && pat_chars > 0 && pat_chars <= MIME_ARRAY_COUNT(pat_copy)) {
            const uint16_t *src = mime_vm_phys_array_ro(vm, a[6], pat_chars, sizeof(uint16_t));
            if (src) {
                memcpy(pat_copy, src, pat_chars * sizeof(uint16_t));
                pat = pat_copy;
            }
        }
        regs[1] = fs_readdir_stream(vm, fh, a[2], de, want, name_only, pat, pat ? pat_chars : 0);
#else
        if (a[2] == 0 || !fh->dir_loaded) {
            dir_stream_free(fh);
            load_dir(vm, fh);
            fh->dir_loaded = true;
        }
        uint64_t n = 0;
        if (fh->dir_entries) {
            while (n < want && a[2] + n < fh->dir_count) {
                de[n] = ((MimeFsDirEntry *)fh->dir_entries)[a[2] + n];
                n++;
            }
            if (a[2] + n >= fh->dir_count) {
                free(fh->dir_entries);
                fh->dir_entries = nullptr;
            }
        }
        regs[1] = n;
#endif
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_SET_SIZE: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        if (!fh || fh->is_dir || fh->is_link) {
            status = MIME_HC_STATUS_INVALID;
        } else {
            char fpath_buf[MIME_PATH_MAX];
            const char *fpath = fs_copy_path(vm, fh, fpath_buf, sizeof(fpath_buf)) ? fpath_buf : nullptr;
            if (fpath)
                mime_fswatch_self(fpath, MIME_FSWATCH_MODIFY);
            MimeFsStat before = {};
            MimeFsTimes kept = {};
            bool keeping = (fh->frozen & (MIME_FS_TIME_WRITE | MIME_FS_TIME_CHANGE)) && mime_fs_fstat(fh->fd, &before) == 0;
            if (keeping)
                mime_fs_times(fpath, fh->fd, &before, &kept);
            int tr;
            do {
                tr = ftruncate(fh->fd, (off_t)a[2]);
            } while (tr != 0 && errno == EINTR);
            if (tr != 0) {
                status = errno_status(errno);
            } else if (keeping) {
                times_after_write(fh, fpath, &before, &kept);
            } else {
                /* a size set is a write even when the size stays, which the host would not count. */
                struct timespec times[2] = {{.tv_nsec = UTIME_OMIT}, {.tv_nsec = UTIME_NOW}};
                clock_gettime(CLOCK_REALTIME, &times[1]);
                futimens(fh->fd, times);
            }
            if (fpath)
                mime_fswatch_self(fpath, MIME_FSWATCH_MODIFY);
        }
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_SPARSE: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        status = fh ? fs_sparse(vm, fh, a[2], a[3], a[4], a[5], a[6], &regs[1]) : MIME_HC_STATUS_INVALID;
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_SPARSE: {
        MimeFsHandle *fh = get_handle(vm, a[1]);
        status = fh ? fs_sparse(vm, fh, a[2], a[3], a[4], a[5], a[6], &regs[1]) : MIME_HC_STATUS_INVALID;
        break;
    }
    case MIME_HC_FS_SET_BASIC: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        status = fh ? fs_set_basic(vm, fh, a[2]) : MIME_HC_STATUS_INVALID;
        if (fh && status == MIME_HC_STATUS_OK) {
            char fpath[MIME_PATH_MAX];
            if (fs_copy_path(vm, fh, fpath, sizeof(fpath)))
                mime_fswatch_self(fpath, MIME_FSWATCH_MODIFY);
        }
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_WATCH: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        char fpath[MIME_PATH_MAX];
        status = fh && fh->is_dir && fs_copy_path(vm, fh, fpath, sizeof(fpath))
                     ? mime_fswatch_add(vm, fpath, (uint32_t)a[2], (uint32_t)a[3], a[4] != 0)
                     : MIME_HC_STATUS_INVALID;
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_UNWATCH:
        mime_fswatch_remove((uint32_t)a[1]);
        break;
    case MIME_HC_FS_CHANGES:
        status = mime_fswatch_fetch(vm, a[1], a[2], &regs[1]);
        break;
    case MIME_HC_FS_GET_SD: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        pthread_mutex_lock(&vm->fs_lock);
        status = fh && fh->host_path ? fs_get_sd(vm, fh, a[2], a[3], a[4], &regs[1]) : MIME_HC_STATUS_INVALID;
        pthread_mutex_unlock(&vm->fs_lock);
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_SET_SD: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        pthread_mutex_lock(&vm->fs_lock);
        if (fh && fh->host_path)
            mime_fswatch_self(fh->host_path, MIME_FSWATCH_MODIFY);
        status = fh && fh->host_path ? fs_set_sd(vm, fh, a[2], a[3]) : MIME_HC_STATUS_INVALID;
        if (fh && fh->host_path)
            mime_fswatch_self(fh->host_path, MIME_FSWATCH_MODIFY);
        pthread_mutex_unlock(&vm->fs_lock);
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_DELETE: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        char fpath[MIME_PATH_MAX];
        if (!fh)
            status = MIME_HC_STATUS_INVALID;
        else if (a[2] && fh->is_dir && fs_copy_path(vm, fh, fpath, sizeof(fpath)) && !dir_empty(fpath))
            status = MIME_HC_STATUS_NOT_EMPTY;
        else
            fh->delete_on_close = a[2] != 0;
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_RENAME:
        status = fs_rename(vm, a);
        break;
    case MIME_HC_FS_LINK: {
        MimeFsHandle *src = fs_handle_get(vm, a[1]), *dir = a[2] ? fs_handle_get(vm, a[2]) : nullptr;
        const uint16_t *wide = a[4] && a[4] < 256 ? mime_vm_phys_array_ro(vm, a[3], (size_t)a[4], sizeof(uint16_t)) : nullptr;
        if (!src || (a[2] && !dir) || !wide) {
            fs_handle_put(vm, dir);
            fs_handle_put(vm, src);
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        char leaf[1024];
        mime_utf16_to_utf8(leaf, sizeof(leaf), wide, a[4]);
        uint32_t flags = (uint32_t)a[5];
        status = mime_fs_link(vm, src, dir, leaf, flags, &regs[1]);
        if (status == MIME_HC_STATUS_OK) {
            char fpath[MIME_PATH_MAX];
            if (fs_copy_path(vm, src, fpath, sizeof(fpath)))
                mime_fs_times_changed(fpath, src->fd);
        }
        fs_handle_put(vm, dir);
        fs_handle_put(vm, src);
        break;
    }
    case MIME_HC_FS_SET_REPARSE:
    case MIME_HC_FS_GET_REPARSE:
    case MIME_HC_FS_DELETE_REPARSE: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        if (!fh) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        if (nr == MIME_HC_FS_GET_REPARSE) {
            status = mime_fs_reparse_get(vm, fh, a[2]);
            fs_handle_put(vm, fh);
            break;
        }
        pthread_mutex_lock(&vm->fs_lock);
        g_sd_generation++;
        pthread_mutex_unlock(&vm->fs_lock);
        status = nr == MIME_HC_FS_SET_REPARSE ? mime_fs_reparse_set(vm, fh, a[2])
                                              : mime_fs_reparse_delete(vm, fh, (uint32_t)a[2]);
        if (status == MIME_HC_STATUS_OK) {
            char fpath[MIME_PATH_MAX];
            if (fs_copy_path(vm, fh, fpath, sizeof(fpath)))
                mime_fswatch_self(fpath, MIME_FSWATCH_MODIFY);
        }
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_OBJECT_ID: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        pthread_mutex_lock(&vm->fs_lock);
        status = fh ? fs_object_id(vm, fh, a[2], a[3] != 0) : MIME_HC_STATUS_INVALID;
        pthread_mutex_unlock(&vm->fs_lock);
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_LINKS: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        status = fh ? mime_fs_links(vm, fh, a[2], a[3], &regs[1]) : MIME_HC_STATUS_INVALID;
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_MAP: {
        MimeFsHandle *fh = fs_handle_get(vm, a[1]);
        pthread_mutex_lock(WINDOW_LOCK(vm));
        status = fh && !fh->is_dir && !fh->is_link ? mime_window_map(vm, fh->fd, (a[2] & MIME_FS_MAP_WRITABLE) != 0, &regs[1])
                                    : MIME_HC_STATUS_INVALID;
        pthread_mutex_unlock(WINDOW_LOCK(vm));
        if (fh && status == MIME_HC_STATUS_OK && !fh->no_access_update)
            mime_fs_touch_access(fh, false);
        fs_handle_put(vm, fh);
        break;
    }
    case MIME_HC_FS_WARM:
#ifdef __linux__
        pthread_mutex_lock(WINDOW_LOCK(vm));
        mime_window_warm(vm, a[1]);
        pthread_mutex_unlock(WINDOW_LOCK(vm));
#endif
        break;
    case MIME_HC_FS_WINDOW_LOST:
#ifdef __linux__
        status = mime_window_lost(vm, a[1]);
#else
        status = MIME_HC_STATUS_UNSUPPORTED;
#endif
        break;
    case MIME_HC_FS_UNMAP:
        pthread_mutex_lock(WINDOW_LOCK(vm));
        status = mime_window_unmap(vm, a[1]);
        pthread_mutex_unlock(WINDOW_LOCK(vm));
        break;
    case MIME_HC_FS_DRIVES:
        status = mime_fs_drives(vm, a[1], a[2], &regs[1]);
        break;
    case MIME_HC_FS_SYNC: {
        /* flush guest writes to the disk beyond the host page cache, at shutdown or for a volume flush. Z: spans every mount. */
        if (a[1] == MIME_FS_VOLUME_HOST) {
            sync();
            break;
        }
        char root[MIME_PATH_MAX];
        if (!mime_fs_volume_root(vm, (uint32_t)a[1], root, sizeof(root))) {
            status = MIME_HC_STATUS_INVALID;
            break;
        }
        int fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) {
            status = errno_status(errno);
            break;
        }
#ifdef __linux__
        status = syncfs(fd) == 0 ? MIME_HC_STATUS_OK : errno_status(errno);
#else
        sync();
#endif
        close(fd);
        break;
    }
    case MIME_HC_FS_RING_SETUP:
#ifdef __linux__
        status = fs_ring_setup(vm, a[1], a[2]);
#else
        status = MIME_HC_STATUS_UNSUPPORTED;
#endif
        break;
    default:
        status = MIME_HC_STATUS_UNSUPPORTED;
        break;
    }
    return status;
}

void mime_fs_close_all(MimeVm *vm)
{
    mime_fs_ring_destroy(vm);
    mime_fswatch_stop();
    mime_fs_drives_stop();
    for (uint32_t i = 0; i < vm->fs_handle_slots; i++) {
        MimeFsHandle *fh = nullptr;
        pthread_mutex_lock(&vm->fs_lock);
        MimeFsHandle **slot = mime_fs_handle_slot(vm, i);
        fh = *slot;
        *slot = nullptr;
        if (fh)
            fh->delete_on_close = false;
        pthread_mutex_unlock(&vm->fs_lock);
        fs_handle_put(vm, fh);
    }
#ifdef __linux__
    int drive_c = __atomic_exchange_n(&vm->drive_c_fd_plus1, 0, __ATOMIC_ACQ_REL);
    if (drive_c > 0)
        close(drive_c - 1);
#endif
    pthread_mutex_lock(WINDOW_LOCK(vm));
    mime_window_unmap_all(vm);
    pthread_mutex_unlock(WINDOW_LOCK(vm));
}
