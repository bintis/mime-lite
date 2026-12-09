/*
 * Zero-copy host Vulkan WSI -> Wayland direct scanout (zwp_linux_dmabuf_v1 + wp_linux_drm_syncobj_v1 +
 * wp_viewporter + wp_tearing_control_v1), with a compact VkSwapchainKHR fallback for non-DMA-BUF
 * environments and OpenGL mvk_wsi_chain_* backbuffers.
 *
 * Guest swapchains allocate exportable VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT images whose modifiers are
 * intersected between compositor dmabuf feedback and vkGetPhysicalDeviceImageFormatProperties2. Each image
 * owns a persistent wl_buffer attached directly to ui.c's Wayland subsurface — zero GPU blits, zero second
 * host swapchain, zero presenting thread, zero per-frame readback copies.
 */
#include "mvk_host.h"
#include "display.h"
#include "../linux/wayland.h"
#include "viewporter.h"

#include <drm_fourcc.h>
#include <xf86drm.h>
#include <wayland-client.h>

typedef struct _XDisplay Display;
typedef unsigned long Window;
typedef unsigned long VisualID;
#include <vulkan/vulkan_wayland.h>
#include <vulkan/vulkan_xlib.h>

#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#define MAX_IMAGES 8
#define MAX_HOST_IMAGES 16
#define MAX_MODS 128
#define FRAMES 2
#define MAX_PRESENTERS 128
#define ACQUIRE_TIMEOUT_NS 100000000ull

const char *const mvk_wsi_instance_extensions[] = {
    VK_KHR_SURFACE_EXTENSION_NAME,
    VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME,
    VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME,
    VK_KHR_XLIB_SURFACE_EXTENSION_NAME,
    VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
    VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,
    VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME,
    nullptr,
};

const char *const mvk_wsi_host_device_extensions[] = {
    VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
    VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
    VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
    VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME,
    VK_KHR_BIND_MEMORY_2_EXTENSION_NAME,
    VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
    VK_KHR_MAINTENANCE_1_EXTENSION_NAME,
    VK_KHR_MAINTENANCE_2_EXTENSION_NAME,
    VK_KHR_SAMPLER_YCBCR_CONVERSION_EXTENSION_NAME,
    VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME,
    VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME,
    VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
    VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME,
    nullptr,
};

bool mvk_wsi_device_extension(const char *name)
{
    return !strcmp(name, VK_KHR_SWAPCHAIN_EXTENSION_NAME) || !strcmp(name, VK_EXT_HDR_METADATA_EXTENSION_NAME);
}

typedef struct Presenter Presenter;

/* Destroyed on the Wayland main thread so wl_buffer.release never races free(). */
typedef struct WlBuf {
    struct wl_buffer *buffer;
    _Atomic bool busy;
} WlBuf;

typedef struct Swapchain {
    struct Swapchain *next;
    uint64_t id;
    Presenter *presenter;
    VkFormat format;
    VkExtent2D extent;
    VkPresentModeKHR mode;
    uint32_t count, create_flags, drm_format;
    uint64_t modifier;
    VkImage images[MAX_IMAGES];
    uint64_t image_ids[MAX_IMAGES];
    VkDeviceMemory memory[MAX_IMAGES];
    VkSemaphore released[MAX_IMAGES];
    WlBuf *wl_bufs[MAX_IMAGES];
    bool pending[MAX_IMAGES], binary_pending[MAX_IMAGES], rel_pending[MAX_IMAGES];
    bool flip, premultiplied, external_image, dmabuf, explicit_sync, has_metadata;
    /* Explicit sync: OPAQUE_FD Vulkan timeline semaphores shared directly with drm_syncobj. */
    VkSemaphore acq_sem, rel_sem[MAX_IMAGES];
    struct wp_linux_drm_syncobj_timeline_v1 *wl_acq_tl, *wl_rel_tl[MAX_IMAGES];
    uint64_t acq_point, last_acq_point[MAX_IMAGES], rel_point[MAX_IMAGES];
    VkHdrMetadataEXT metadata;
} Swapchain;

typedef struct Frame {
    VkCommandBuffer cmd;
    VkFence fence;
    VkSemaphore acquired;
} Frame;

struct Presenter {
    uint32_t window, source, last_source, generation;
    MvkTarget placed; /* under g_presenters_lock. */
    MvkConnection *conn;
    int refs;
    pthread_mutex_t lock, info_lock;
    bool attached, has_native;
    MimeUiNative native; /* wl_surface & wl_viewport owned by ui.c VkLayer. */

    /* Wayland add-ons owned by this Presenter. */
    struct wp_linux_drm_syncobj_surface_v1 *syncobj_surf;
    struct wp_tearing_control_v1 *tearing;
    bool tearing_async, opaque_set;
    int32_t last_transform;

    /* Compact VkSwapchainKHR fallback (OpenGL chain / non-dmabuf / X11). */
    bool supported, srgb, premultiplied, stale;
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkExtent2D extent;
    VkPresentModeKHR wanted_mode;
    uint32_t checked_family, pool_family, count, frame;
    VkImage images[MAX_HOST_IMAGES];
    VkSemaphore done[MAX_HOST_IMAGES];
    VkCommandPool pool;
    Frame frames[FRAMES];

    /* Last presented guest image & lazily allocated on-demand readback buffer. */
    Swapchain *shown_from;
    uint32_t shown_index, last_family, info_width, info_height;
    VkExtent2D shown_extent;
    VkFormat shown_format;
    bool shown_flip, shown_alpha, info_valid, readback_coherent;
    MimeRect last_client, info_client;
    uint64_t last_serial, info_serial, readback_serial;
    VkQueue last_queue;
    uint32_t last_family;
    VkBuffer readback;
    VkDeviceMemory readback_memory;
    uint8_t *readback_map;
    VkDeviceSize readback_size;
    VkCommandBuffer pending_copy;
    VkFence pending_copy_fence;
};

typedef struct MvkWsi {
    pthread_mutex_t swapchains_lock;
    Swapchain *swapchains;
    int drm_fd;
    bool probed, has_dmabuf_ext, has_syncobj_ext;

    PFN_vkGetPhysicalDeviceProperties2 GetProps2;
    PFN_vkGetPhysicalDeviceFormatProperties2 GetFormatProps2;
    PFN_vkGetPhysicalDeviceImageFormatProperties2 GetImageFormatProps2;
    PFN_vkGetPhysicalDeviceExternalSemaphoreProperties GetExtSemProps;
    PFN_vkGetImageDrmFormatModifierPropertiesEXT GetImageModifier;
    PFN_vkGetMemoryFdKHR GetMemoryFd;
    PFN_vkGetSemaphoreFdKHR GetSemaphoreFd;
    PFN_vkSignalSemaphore SignalSemaphore;
    PFN_vkGetSemaphoreCounterValue GetSemaphoreCounter;

    PFN_vkDestroySurfaceKHR DestroySurface;
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR SurfaceSupport;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR SurfaceCapabilities;
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR SurfaceFormats;
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR SurfacePresentModes;
    PFN_vkCreateWaylandSurfaceKHR CreateWaylandSurface;
    PFN_vkCreateXlibSurfaceKHR CreateXlibSurface;
    PFN_vkCreateSwapchainKHR CreateSwapchain;
    PFN_vkDestroySwapchainKHR DestroySwapchain;
    PFN_vkGetSwapchainImagesKHR GetSwapchainImages;
    PFN_vkAcquireNextImageKHR AcquireNextImage;
    PFN_vkQueuePresentKHR QueuePresent;
    PFN_vkSetHdrMetadataEXT SetHdrMetadata;
} MvkWsi;

static pthread_mutex_t g_presenters_lock = PTHREAD_MUTEX_INITIALIZER;
#ifdef PTHREAD_RWLOCK_WRITER_NONRECURSIVE_INITIALIZER_NP
static pthread_rwlock_t g_swapchain_lock = PTHREAD_RWLOCK_WRITER_NONRECURSIVE_INITIALIZER_NP;
#else
static pthread_rwlock_t g_swapchain_lock = PTHREAD_RWLOCK_INITIALIZER;
#endif
static Presenter *g_presenters[MAX_PRESENTERS];
static _Atomic uint32_t g_captures;

/* ------------------------------------------------------------------ WSI init & helpers. */

static void wl_buf_release(void *data, struct wl_buffer *buffer)
{
    atomic_store_explicit(&((WlBuf *)data)->busy, false, memory_order_release);
}
static const struct wl_buffer_listener g_wl_buf_listener = {wl_buf_release};

static void wl_buf_destroy_main(void *arg)
{
    WlBuf *b = arg;
    if (b->buffer)
        wl_buffer_destroy(b->buffer);
    free(b);
}

static void wl_buf_destroy(WlBuf *b)
{
    if (b && mime_wl_display())
        mime_wl_post(wl_buf_destroy_main, b);
    else
        free(b);
}

static bool dev_has_ext(const VkExtensionProperties *list, uint32_t n, const char *name)
{
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(list[i].extensionName, name))
            return true;
    return false;
}

static int open_drm_node(dev_t want)
{
    char path[64];
    struct stat st;
    snprintf(path, sizeof(path), "/dev/dri/renderD%u", minor(want));
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd >= 0 && fstat(fd, &st) == 0 && st.st_rdev == want)
        return fd;
    if (fd >= 0)
        close(fd);
    for (unsigned m = 128; m < 144; m++) {
        snprintf(path, sizeof(path), "/dev/dri/renderD%u", m);
        if ((fd = open(path, O_RDWR | O_CLOEXEC)) >= 0) {
            if (fstat(fd, &st) == 0 && st.st_rdev == want)
                return fd;
            close(fd);
        }
    }
    return -1;
}

static void probe_device_caps(MvkConnection *c, MvkWsi *w)
{
    if (w->probed || !c->device || !c->physical_device)
        return;
    w->probed = true;
    uint32_t count = 0;
    c->fn.vkEnumerateDeviceExtensionProperties(c->physical_device, nullptr, &count, nullptr);
    VkExtensionProperties *list = calloc(count ? count : 1, sizeof(*list));
    if (list)
        c->fn.vkEnumerateDeviceExtensionProperties(c->physical_device, nullptr, &count, list);
    bool has_drm = list && dev_has_ext(list, count, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME);
    w->has_dmabuf_ext = list && dev_has_ext(list, count, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME) &&
                        dev_has_ext(list, count, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME) &&
                        dev_has_ext(list, count, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME) &&
                        w->GetImageModifier && w->GetMemoryFd && w->GetFormatProps2 && w->GetImageFormatProps2;
    bool has_sfd = list && dev_has_ext(list, count, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME);
    free(list);

    if (has_drm && w->GetProps2) {
        VkPhysicalDeviceDrmPropertiesEXT drm = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &drm};
        w->GetProps2(c->physical_device, &props);
        if (drm.hasRender)
            w->drm_fd = open_drm_node(makedev((unsigned)drm.renderMajor, (unsigned)drm.renderMinor));
    }
    if (w->drm_fd < 0)
        w->drm_fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    if (has_sfd && w->GetSemaphoreFd && w->GetExtSemProps && w->drm_fd >= 0 && c->timelines &&
        w->SignalSemaphore && w->GetSemaphoreCounter) {
        VkSemaphoreTypeCreateInfo st = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr,
                                        VK_SEMAPHORE_TYPE_TIMELINE, 0};
        VkPhysicalDeviceExternalSemaphoreInfo esi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO, &st,
                                                     VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT};
        VkExternalSemaphoreProperties esp = {VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
        w->GetExtSemProps(c->physical_device, &esi, &esp);
        w->has_syncobj_ext = (esp.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT) != 0;
    }
}

static MvkWsi *wsi_of(MvkConnection *c)
{
    if (c->wsi)
        return c->wsi;
    MvkWsi *w = calloc(1, sizeof(*w));
    if (!w)
        return nullptr;
    w->drm_fd = -1;
    pthread_mutex_init(&w->swapchains_lock, nullptr);
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)c->gipa(c->instance, "vkGetDeviceProcAddr");
#define PFN2(a, b) ((a) ? (a) : (b))
#define INST(f, n) w->f = (typeof(w->f))c->gipa(c->instance, n)
#define DEV(f, n) w->f = (typeof(w->f))(c->device && gdpa ? gdpa(c->device, n) : nullptr)
    w->GetProps2 = PFN2(c->fn.vkGetPhysicalDeviceProperties2, c->fn.vkGetPhysicalDeviceProperties2KHR);
    w->GetFormatProps2 = PFN2(c->fn.vkGetPhysicalDeviceFormatProperties2, c->fn.vkGetPhysicalDeviceFormatProperties2KHR);
    w->GetImageFormatProps2 =
        PFN2(c->fn.vkGetPhysicalDeviceImageFormatProperties2, c->fn.vkGetPhysicalDeviceImageFormatProperties2KHR);
    w->GetExtSemProps =
        PFN2(c->fn.vkGetPhysicalDeviceExternalSemaphoreProperties, c->fn.vkGetPhysicalDeviceExternalSemaphorePropertiesKHR);
    w->SignalSemaphore = PFN2(c->fn.vkSignalSemaphore, c->fn.vkSignalSemaphoreKHR);
    w->GetSemaphoreCounter = PFN2(c->fn.vkGetSemaphoreCounterValue, c->fn.vkGetSemaphoreCounterValueKHR);
    DEV(GetImageModifier, "vkGetImageDrmFormatModifierPropertiesEXT");
    DEV(GetMemoryFd, "vkGetMemoryFdKHR");
    DEV(GetSemaphoreFd, "vkGetSemaphoreFdKHR");
    INST(DestroySurface, "vkDestroySurfaceKHR");
    INST(SurfaceSupport, "vkGetPhysicalDeviceSurfaceSupportKHR");
    INST(SurfaceCapabilities, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    INST(SurfaceFormats, "vkGetPhysicalDeviceSurfaceFormatsKHR");
    INST(SurfacePresentModes, "vkGetPhysicalDeviceSurfacePresentModesKHR");
    INST(CreateWaylandSurface, "vkCreateWaylandSurfaceKHR");
    INST(CreateXlibSurface, "vkCreateXlibSurfaceKHR");
    DEV(CreateSwapchain, "vkCreateSwapchainKHR");
    DEV(DestroySwapchain, "vkDestroySwapchainKHR");
    DEV(GetSwapchainImages, "vkGetSwapchainImagesKHR");
    DEV(AcquireNextImage, "vkAcquireNextImageKHR");
    DEV(QueuePresent, "vkQueuePresentKHR");
    if (c->hdr_metadata)
        DEV(SetHdrMetadata, "vkSetHdrMetadataEXT");
#undef PFN2
#undef INST
#undef DEV
    c->wsi = w;
    probe_device_caps(c, w);
    return w;
}

static bool can_fallback(const MvkWsi *w)
{
    return w && w->DestroySurface && w->SurfaceSupport && w->SurfaceCapabilities && w->SurfaceFormats &&
           w->SurfacePresentModes && w->CreateSwapchain && w->DestroySwapchain && w->GetSwapchainImages &&
           w->AcquireNextImage && w->QueuePresent;
}

static int32_t memory_type(MvkConnection *c, uint32_t bits, VkMemoryPropertyFlags want)
{
    VkPhysicalDeviceMemoryProperties props;
    c->fn.vkGetPhysicalDeviceMemoryProperties(c->physical_device, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want)
            return (int32_t)i;
    return -1;
}

static VkQueue queue_family(MvkConnection *c, VkQueue queue, uint32_t *family)
{
    for (uint32_t i = 0; i < c->queue_count; i++)
        if (c->queues[i].queue == queue) {
            *family = c->queues[i].family;
            return queue;
        }
    return VK_NULL_HANDLE;
}

static VkSemaphore new_semaphore(MvkConnection *c)
{
    VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore s = VK_NULL_HANDLE;
    c->fn.vkCreateSemaphore(c->device, &info, nullptr, &s);
    return s;
}

static void barrier(MvkConnection *c, VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                    VkAccessFlags sa, VkAccessFlags da, VkPipelineStageFlags ss, VkPipelineStageFlags ds)
{
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, sa, da, from, to,
                              VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image,
                              {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS}};
    c->fn.vkCmdPipelineBarrier(cmd, ss, ds, 0, 0, nullptr, 0, nullptr, 1, &b);
}

static VkResult alloc_image_mem(MvkConnection *c, const VkImageCreateInfo *info, bool dmabuf, VkImage *img,
                                VkDeviceMemory *mem, VkSemaphore *sem)
{
    VkResult r = c->fn.vkCreateImage(c->device, info, nullptr, img);
    if (r != VK_SUCCESS)
        return r;
    VkMemoryRequirements req;
    c->fn.vkGetImageMemoryRequirements(c->device, *img, &req);
    int32_t type = memory_type(c, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0)
        type = memory_type(c, req.memoryTypeBits, 0);
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, *img};
    VkExportMemoryAllocateInfo exp = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &ded,
                                      VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, dmabuf ? &exp : nullptr, req.size,
                                  (uint32_t)type};
    r = type < 0 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : mvk_budget_allocate(c, &alloc, req.memoryTypeBits, mem);
    if (r == VK_SUCCESS)
        r = c->fn.vkBindImageMemory(c->device, *img, *mem, 0);
    if (r == VK_SUCCESS && !(*sem = new_semaphore(c)))
        r = VK_ERROR_OUT_OF_HOST_MEMORY;
    return r;
}

/* ------------------------------------------------------------------ DMA-BUF & explicit sync. */

static uint32_t vk_to_drm_format(VkFormat format, bool premul, uint32_t *alt)
{
    *alt = 0;
    switch (format) {
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
        *alt = premul ? 0 : DRM_FORMAT_ARGB8888;
        return premul ? DRM_FORMAT_ARGB8888 : DRM_FORMAT_XRGB8888;
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
        *alt = premul ? 0 : DRM_FORMAT_ABGR8888;
        return premul ? DRM_FORMAT_ABGR8888 : DRM_FORMAT_XBGR8888;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
        *alt = premul ? 0 : DRM_FORMAT_ABGR2101010;
        return premul ? DRM_FORMAT_ABGR2101010 : DRM_FORMAT_XBGR2101010;
#ifdef DRM_FORMAT_ABGR16161616F
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        *alt = premul ? 0 : DRM_FORMAT_ABGR16161616F;
        return premul ? DRM_FORMAT_ABGR16161616F : DRM_FORMAT_XBGR16161616F;
#endif
    default:
        return 0;
    }
}

static uint32_t modifier_planes(const VkDrmFormatModifierPropertiesEXT *p, uint32_t n, uint64_t mod)
{
    for (uint32_t i = 0; i < n; i++)
        if (p[i].drmFormatModifier == mod)
            return p[i].drmFormatModifierPlaneCount;
    return 0;
}

static bool make_syncobj_timeline(MvkConnection *c, MvkWsi *w, VkSemaphore *out_sem,
                                  struct wp_linux_drm_syncobj_timeline_v1 **out_tl)
{
    VkExportSemaphoreCreateInfo exp = {VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO, nullptr,
                                       VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT};
    VkSemaphoreTypeCreateInfo st = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, &exp, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkSemaphoreCreateInfo ci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &st};
    VkSemaphore sem = VK_NULL_HANDLE;
    int fd = -1;
    if (c->fn.vkCreateSemaphore(c->device, &ci, nullptr, &sem) != VK_SUCCESS)
        return false;
    VkSemaphoreGetFdInfoKHR gi = {VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR, nullptr, sem,
                                  VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT};
    if (w->GetSemaphoreFd(c->device, &gi, &fd) != VK_SUCCESS || fd < 0) {
        c->fn.vkDestroySemaphore(c->device, sem, nullptr);
        return false;
    }
    uint32_t probe = 0;
    bool valid = drmSyncobjFDToHandle(w->drm_fd, fd, &probe) == 0;
    if (valid)
        drmSyncobjDestroy(w->drm_fd, probe);
    struct wp_linux_drm_syncobj_timeline_v1 *tl = valid ? mime_wl_syncobj_import(fd) : nullptr;
    close(fd);
    if (!tl) {
        c->fn.vkDestroySemaphore(c->device, sem, nullptr);
        return false;
    }
    *out_sem = sem;
    *out_tl = tl;
    return true;
}

static void syncobj_cleanup(MvkConnection *c, Swapchain *s)
{
    if (s->wl_acq_tl)
        mime_wl_syncobj_timeline_destroy(s->wl_acq_tl);
    if (s->acq_sem)
        c->fn.vkDestroySemaphore(c->device, s->acq_sem, nullptr);
    s->wl_acq_tl = nullptr;
    s->acq_sem = VK_NULL_HANDLE;
    for (uint32_t i = 0; i < MAX_IMAGES; i++) {
        if (s->wl_rel_tl[i])
            mime_wl_syncobj_timeline_destroy(s->wl_rel_tl[i]);
        if (s->rel_sem[i])
            c->fn.vkDestroySemaphore(c->device, s->rel_sem[i], nullptr);
        s->wl_rel_tl[i] = nullptr;
        s->rel_sem[i] = VK_NULL_HANDLE;
    }
    s->explicit_sync = false;
}

static void unblock_releases(MvkConnection *c, Swapchain *s)
{
    MvkWsi *w = c->wsi;
    if (!s || !s->explicit_sync || !w || !w->GetSemaphoreCounter || !w->SignalSemaphore)
        return;
    for (uint32_t i = 0; i < s->count; i++) {
        uint64_t cur = 0;
        if (s->rel_sem[i] && s->rel_point[i] &&
            w->GetSemaphoreCounter(c->device, s->rel_sem[i], &cur) == VK_SUCCESS && cur < s->rel_point[i]) {
            VkSemaphoreSignalInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, nullptr, s->rel_sem[i], s->rel_point[i]};
            w->SignalSemaphore(c->device, &si);
        }
        s->rel_pending[i] = false;
    }
}

static void destroy_swapchain_images(MvkConnection *c, Swapchain *s)
{
    syncobj_cleanup(c, s);
    for (uint32_t i = 0; i < s->count; i++) {
        wl_buf_destroy(s->wl_bufs[i]);
        s->wl_bufs[i] = nullptr;
        if (s->images[i] && !s->external_image)
            c->fn.vkDestroyImage(c->device, s->images[i], nullptr);
        if (s->memory[i])
            c->fn.vkFreeMemory(c->device, s->memory[i], nullptr);
        if (s->released[i])
            c->fn.vkDestroySemaphore(c->device, s->released[i], nullptr);
        s->images[i] = VK_NULL_HANDLE;
        s->memory[i] = VK_NULL_HANDLE;
        s->released[i] = VK_NULL_HANDLE;
    }
}

static bool create_dmabuf_images(MvkConnection *c, MvkWsi *w, Swapchain *s, VkImageUsageFlags usage,
                                 VkImageCreateFlags img_flags, VkSharingMode sharing, uint32_t family_count,
                                 const uint32_t *families, const VkImageFormatListCreateInfo *fmt_list)
{
    uint32_t alt = 0, drm_format = vk_to_drm_format(s->format, s->premultiplied, &alt);
    if (!mime_wl_has_dmabuf() || !w || !w->has_dmabuf_ext || !s->extent.width || !s->extent.height || !drm_format)
        return false;

    VkDrmFormatModifierPropertiesListEXT drv_list = {VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT};
    VkFormatProperties2 fp2 = {VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &drv_list};
    w->GetFormatProps2(c->physical_device, s->format, &fp2);
    if (!drv_list.drmFormatModifierCount)
        return false;
    VkDrmFormatModifierPropertiesEXT *drv = calloc(drv_list.drmFormatModifierCount, sizeof(*drv));
    if (!drv)
        return false;
    drv_list.pDrmFormatModifierProperties = drv;
    w->GetFormatProps2(c->physical_device, s->format, &fp2);

    uint64_t valid[MAX_MODS], comp[MAX_MODS];
    uint32_t valid_n = 0;
    for (int pass = 0; pass < 2 && !valid_n; pass++) {
        if (pass == 1) {
            if (!alt)
                break;
            drm_format = alt;
        }
        uint32_t comp_n = mime_wl_dmabuf_modifiers(drm_format, comp, MAX_MODS);
        for (uint32_t i = 0; i < comp_n && valid_n < MAX_MODS; i++) {
            uint64_t mod = comp[i];
            bool dup = mod == DRM_FORMAT_MOD_INVALID;
            for (uint32_t j = 0; j < valid_n && !dup; j++)
                dup = valid[j] == mod;
            uint32_t pl = dup ? 0 : modifier_planes(drv, drv_list.drmFormatModifierCount, mod);
            if (!pl || pl > 4)
                continue;
            VkPhysicalDeviceImageDrmFormatModifierInfoEXT mi = {
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT, fmt_list, mod, sharing,
                sharing == VK_SHARING_MODE_CONCURRENT ? family_count : 0,
                sharing == VK_SHARING_MODE_CONCURRENT ? families : nullptr,
            };
            VkPhysicalDeviceExternalImageFormatInfo ei = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
                                                          &mi, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
            VkPhysicalDeviceImageFormatInfo2 fi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &ei,
                                                   s->format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
                                                   usage, img_flags};
            VkExternalImageFormatProperties ep = {VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
            VkImageFormatProperties2 fp = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &ep};
            if (w->GetImageFormatProps2(c->physical_device, &fi, &fp) == VK_SUCCESS &&
                (ep.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) &&
                s->extent.width <= fp.imageFormatProperties.maxExtent.width &&
                s->extent.height <= fp.imageFormatProperties.maxExtent.height)
                valid[valid_n++] = mod;
        }
    }
    if (!valid_n) {
        free(drv);
        return false;
    }

    VkImageDrmFormatModifierListCreateInfoEXT mod_ci = {
        VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT, fmt_list, valid_n, valid};
    VkExternalMemoryImageCreateInfo ext_img = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, &mod_ci,
                                               VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    VkImageCreateInfo info = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ext_img, img_flags, VK_IMAGE_TYPE_2D, s->format,
        {s->extent.width, s->extent.height, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
        usage, sharing, sharing == VK_SHARING_MODE_CONCURRENT ? family_count : 0,
        sharing == VK_SHARING_MODE_CONCURRENT ? families : nullptr, VK_IMAGE_LAYOUT_UNDEFINED,
    };
    static const VkImageAspectFlagBits PLANES[4] = {
        VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT, VK_IMAGE_ASPECT_MEMORY_PLANE_1_BIT_EXT,
        VK_IMAGE_ASPECT_MEMORY_PLANE_2_BIT_EXT, VK_IMAGE_ASPECT_MEMORY_PLANE_3_BIT_EXT,
    };

    bool ok = true;
    for (uint32_t i = 0; i < s->count && ok; i++) {
        VkImageDrmFormatModifierPropertiesEXT chosen = {VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES_EXT};
        int fd = -1, fds[4];
        uint32_t offsets[4], strides[4], planes = 0;
        ok = alloc_image_mem(c, &info, true, &s->images[i], &s->memory[i], &s->released[i]) == VK_SUCCESS &&
             w->GetImageModifier(c->device, s->images[i], &chosen) == VK_SUCCESS &&
             (planes = modifier_planes(drv, drv_list.drmFormatModifierCount, chosen.drmFormatModifier)) >= 1 &&
             planes <= 4;
        if (ok) {
            VkMemoryGetFdInfoKHR fi = {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, nullptr, s->memory[i],
                                       VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
            ok = w->GetMemoryFd(c->device, &fi, &fd) == VK_SUCCESS && fd >= 0;
        }
        if (ok) {
            for (uint32_t p = 0; p < planes; p++) {
                VkImageSubresource sub = {PLANES[p], 0, 0};
                VkSubresourceLayout lay = {};
                c->fn.vkGetImageSubresourceLayout(c->device, s->images[i], &sub, &lay);
                fds[p] = fd;
                offsets[p] = (uint32_t)lay.offset;
                strides[p] = (uint32_t)lay.rowPitch;
            }
            WlBuf *b = calloc(1, sizeof(*b));
            if (b)
                b->buffer = mime_wl_dmabuf_create_buffer(s->extent.width, s->extent.height, drm_format,
                                                         chosen.drmFormatModifier, planes, fds, offsets, strides);
            close(fd);
            ok = b && b->buffer;
            if (ok) {
                s->wl_bufs[i] = b;
                s->modifier = chosen.drmFormatModifier;
            } else {
                free(b);
            }
        }
    }
    free(drv);
    if (!ok) {
        destroy_swapchain_images(c, s);
        return false;
    }
    s->dmabuf = true;
    s->drm_format = drm_format;
    if (mime_wl_has_drm_syncobj() && w->drm_fd >= 0 && w->has_syncobj_ext) {
        bool sync_ok = make_syncobj_timeline(c, w, &s->acq_sem, &s->wl_acq_tl);
        for (uint32_t i = 0; i < s->count && sync_ok; i++)
            sync_ok = make_syncobj_timeline(c, w, &s->rel_sem[i], &s->wl_rel_tl[i]);
        if (sync_ok)
            s->explicit_sync = true;
        else
            syncobj_cleanup(c, s);
    }
    if (!s->explicit_sync)
        for (uint32_t i = 0; i < s->count; i++)
            wl_buffer_add_listener(s->wl_bufs[i]->buffer, &g_wl_buf_listener, s->wl_bufs[i]);
    return true;
}

/* ------------------------------------------------------------------ swapchain creation & HDR metadata. */

void mvk_wsi_create_swapchain(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    mvk_get_u64(d);
    uint64_t id = mvk_get_u64(d);
    uint32_t flags = mvk_get_u32(d);
    VkFormat format = (VkFormat)mvk_get_u32(d);
    (void)mvk_get_u32(d); /* colorSpace */
    VkExtent2D extent = {mvk_get_u32(d), mvk_get_u32(d)};
    uint32_t layers = mvk_get_u32(d);
    VkImageUsageFlags usage = mvk_get_u32(d);
    VkSharingMode sharing = (VkSharingMode)mvk_get_u32(d);
    uint32_t family_count = mvk_get_u32(d), families[16];
    for (uint32_t i = 0; i < family_count; i++) {
        uint32_t f = mvk_get_u32(d);
        if (i < 16)
            families[i] = f;
    }
    VkPresentModeKHR mode = (VkPresentModeKHR)mvk_get_u32(d);
    uint32_t view_count = mvk_get_u32(d);
    VkFormat views[16];
    for (uint32_t i = 0; i < view_count; i++) {
        VkFormat f = (VkFormat)mvk_get_u32(d);
        if (i < 16)
            views[i] = f;
    }
    uint32_t count = mvk_get_u32(d);
    uint64_t ids[MAX_IMAGES];
    for (uint32_t i = 0; i < count; i++) {
        uint64_t img = mvk_get_u64(d);
        if (i < MAX_IMAGES)
            ids[i] = img;
    }
    VkCompositeAlphaFlagBitsKHR composite = (VkCompositeAlphaFlagBitsKHR)mvk_get_u32(d);
    uint32_t create_flags = (size_t)(d->end - d->p) >= 4 ? mvk_get_u32(d) : 0;

    MvkEncoder *e = mvk_reply_begin(call);
    VkResult result = VK_ERROR_INITIALIZATION_FAILED;
    Swapchain *s = calloc(1, sizeof(*s));
    MvkWsi *w = wsi_of(c);
    if (!d->error && c->device && s && w && count && count <= MAX_IMAGES && family_count <= 16 && view_count <= 16) {
        *s = (Swapchain){
            .id = id, .format = format, .extent = extent, .mode = mode, .count = count, .create_flags = create_flags,
            .premultiplied = composite == VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
        };
        bool mutable = (flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) ||
                       (create_flags & MVK_SWAPCHAIN_FLAG_MUTABLE_FORMAT) || view_count > 0;
        VkFormatProperties fp;
        c->fn.vkGetPhysicalDeviceFormatProperties(c->physical_device, format, &fp);
        if (!mutable && !(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))
            usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
        VkImageUsageFlags img_usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        VkImageCreateFlags img_flags =
            mutable ? (VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT) : 0;
        VkImageFormatListCreateInfo list = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, nullptr, view_count, views};
        const VkImageFormatListCreateInfo *fmt_list = mutable && view_count ? &list : nullptr;

        if (layers <= 1 && create_dmabuf_images(c, w, s, img_usage, img_flags, sharing, family_count, families, fmt_list)) {
            result = VK_SUCCESS;
        } else {
            VkImageCreateInfo info = {
                VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, fmt_list, img_flags, VK_IMAGE_TYPE_2D, format,
                {extent.width, extent.height, 1}, 1, layers ? layers : 1, VK_SAMPLE_COUNT_1_BIT,
                VK_IMAGE_TILING_OPTIMAL, img_usage, sharing, sharing == VK_SHARING_MODE_CONCURRENT ? family_count : 0,
                sharing == VK_SHARING_MODE_CONCURRENT ? families : nullptr, VK_IMAGE_LAYOUT_UNDEFINED,
            };
            result = VK_SUCCESS;
            for (uint32_t i = 0; i < count && result == VK_SUCCESS; i++)
                result = alloc_image_mem(c, &info, false, &s->images[i], &s->memory[i], &s->released[i]);
        }
        if (result == VK_SUCCESS) {
            for (uint32_t i = 0; i < count; i++) {
                s->image_ids[i] = ids[i];
                mvk_bind(c, ids[i], (uint64_t)s->images[i]);
            }
            mvk_bind(c, id, (uint64_t)(uintptr_t)s);
            pthread_mutex_lock(&w->swapchains_lock);
            s->next = w->swapchains;
            w->swapchains = s;
            pthread_mutex_unlock(&w->swapchains_lock);
        } else {
            destroy_swapchain_images(c, s);
            mime_warn("vulkan: cannot make %ux%u swapchain (%d)", extent.width, extent.height, (int)result);
        }
    }
    if (result != VK_SUCCESS)
        free(s);
    mvk_put_u32(e, (uint32_t)result);
    mvk_reply_end(call);
}

void mvk_wsi_hdr_metadata(MvkCall *call)
{
    MvkDecoder *d = &call->in;
    Swapchain *s = (Swapchain *)(uintptr_t)mvk_get_handle(d, 0);
    float v[12];
    mvk_get_bytes(d, v, sizeof(v));
    if (d->error || !s)
        return;
    s->metadata = (VkHdrMetadataEXT){
        VK_STRUCTURE_TYPE_HDR_METADATA_EXT, nullptr,
        {v[0], v[1]}, {v[2], v[3]}, {v[4], v[5]}, {v[6], v[7]}, v[8], v[9], v[10], v[11],
    };
    s->has_metadata = v[8] > 0;
}

/* ------------------------------------------------------------------ presenters & window lifecycle. */

static uint64_t time_left(uint64_t deadline)
{
    uint64_t now = mime_now_ns();
    return deadline > now ? deadline - now : 0;
}

static bool lock_until(pthread_mutex_t *lock, uint64_t deadline)
{
    int status;
    while ((status = pthread_mutex_trylock(lock)) == EBUSY && time_left(deadline)) {
        const struct timespec pause = {0, 100000};
        nanosleep(&pause, nullptr);
    }
    return status == 0;
}

/* Keep a timed-out copy's resources alive until the GPU is done with them. */
static bool finish_copy(MvkConnection *c, Presenter *p, uint64_t timeout)
{
    if (!p->pending_copy_fence)
        return true;
    VkResult result = c->fn.vkWaitForFences(c->device, 1, &p->pending_copy_fence, VK_TRUE, timeout);
    if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST)
        return false;
    c->fn.vkDestroyFence(c->device, p->pending_copy_fence, nullptr);
    c->fn.vkFreeCommandBuffers(c->device, p->pool, 1, &p->pending_copy);
    p->pending_copy = VK_NULL_HANDLE;
    p->pending_copy_fence = VK_NULL_HANDLE;
    return result == VK_SUCCESS;
}

static void wait_frames(MvkConnection *c, Presenter *p)
{
    finish_copy(c, p, UINT64_MAX);
    for (uint32_t i = 0; i < FRAMES; i++)
        if (p->frames[i].fence)
            c->fn.vkWaitForFences(c->device, 1, &p->frames[i].fence, VK_TRUE, UINT64_MAX);
}

static bool ensure_pool(MvkConnection *c, Presenter *p, uint32_t family)
{
    if (p->pool && p->pool_family == family)
        return true;
    wait_frames(c, p);
    if (p->pool)
        c->fn.vkDestroyCommandPool(c->device, p->pool, nullptr);
    p->pool = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                  VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
    if (c->fn.vkCreateCommandPool(c->device, &ci, nullptr, &p->pool) != VK_SUCCESS)
        return false;
    p->pool_family = family;
    for (uint32_t i = 0; i < FRAMES; i++) {
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, p->pool,
                                          VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT};
        if (c->fn.vkAllocateCommandBuffers(c->device, &ai, &p->frames[i].cmd) != VK_SUCCESS ||
            (!p->frames[i].fence && c->fn.vkCreateFence(c->device, &fi, nullptr, &p->frames[i].fence) != VK_SUCCESS) ||
            (!p->frames[i].acquired && !(p->frames[i].acquired = new_semaphore(c))))
            return false;
    }
    return true;
}

static void drop_fallback(MvkConnection *c, Presenter *p, bool drop_vk_surface)
{
    wait_frames(c, p);
    for (uint32_t i = 0; i < p->count; i++) {
        if (p->done[i])
            c->fn.vkDestroySemaphore(c->device, p->done[i], nullptr);
        p->done[i] = VK_NULL_HANDLE;
    }
    if (p->swapchain && c->wsi && c->wsi->DestroySwapchain)
        c->wsi->DestroySwapchain(c->device, p->swapchain, nullptr);
    p->swapchain = VK_NULL_HANDLE;
    p->count = 0;
    if (drop_vk_surface && p->surface && c->wsi && c->wsi->DestroySurface) {
        c->wsi->DestroySurface(c->instance, p->surface, nullptr);
        p->surface = VK_NULL_HANDLE;
        p->checked_family = UINT32_MAX;
    }
}

static bool settle_pending_copy(MvkConnection *c, Presenter *p, uint64_t timeout_ns)
{
    if (!p->pending_copy_fence)
        return true;
    VkResult r = c->fn.vkWaitForFences(c->device, 1, &p->pending_copy_fence, VK_TRUE, timeout_ns);
    if (r == VK_TIMEOUT)
        return false;
    c->fn.vkDestroyFence(c->device, p->pending_copy_fence, nullptr);
    if (p->pending_copy && p->pool)
        c->fn.vkFreeCommandBuffers(c->device, p->pool, 1, &p->pending_copy);
    p->pending_copy_fence = VK_NULL_HANDLE;
    p->pending_copy = VK_NULL_HANDLE;
    return true;
}

static void drop_readback(MvkConnection *c, Presenter *p)
{
    (void)settle_pending_copy(c, p, UINT64_MAX);
    if (p->readback)
        c->fn.vkDestroyBuffer(c->device, p->readback, nullptr);
    if (p->readback_memory)
        c->fn.vkFreeMemory(c->device, p->readback_memory, nullptr);
    p->readback = VK_NULL_HANDLE;
    p->readback_memory = VK_NULL_HANDLE;
    p->readback_map = nullptr;
    p->readback_size = p->readback_serial = 0;
}

static void drop_wl_addons(Presenter *p)
{
    if (p->syncobj_surf)
        mime_wl_syncobj_surface_destroy(p->syncobj_surf);
    if (p->tearing)
        mime_wl_tearing_destroy(p->tearing);
    if (p->last_transform > 0 && p->has_native && !p->native.x11 && p->native.surface)
        wl_surface_set_buffer_transform(p->native.surface, WL_OUTPUT_TRANSFORM_NORMAL);
    p->syncobj_surf = nullptr;
    p->tearing = nullptr;
    p->tearing_async = p->opaque_set = false;
    p->last_transform = -1;
}

static void drop_surface(MvkConnection *c, Presenter *p)
{
    drop_fallback(c, p, true);
    drop_readback(c, p);
    drop_wl_addons(p);
    if (p->has_native && !p->native.x11 && p->native.display)
        wl_display_flush(p->native.display);
    p->has_native = false;
    p->native = (MimeUiNative){};
}

static Presenter *presenter_get(MvkConnection *c, uint32_t window, uint32_t source)
{
    pthread_mutex_lock(&g_presenters_lock);
    Presenter *p = nullptr, **slot = nullptr;
    for (int i = 0; i < MAX_PRESENTERS; i++) {
        if (g_presenters[i] && g_presenters[i]->window == window && g_presenters[i]->source == source)
            p = g_presenters[i];
        else if (!g_presenters[i] && !slot)
            slot = &g_presenters[i];
    }
    if (p && p->conn != c)
        p = nullptr;
    else if (!p && slot && (p = calloc(1, sizeof(*p)))) {
        p->window = window;
        p->source = source;
        p->conn = c;
        p->checked_family = p->pool_family = UINT32_MAX;
        p->last_transform = -1;
        pthread_mutex_init(&p->lock, nullptr);
        pthread_mutex_init(&p->info_lock, nullptr);
        *slot = p;
    }
    if (p)
        p->refs++;
    pthread_mutex_unlock(&g_presenters_lock);
    return p;
}

static void presenter_put(MvkConnection *c, Presenter *p)
{
    if (!p)
        return;
    pthread_mutex_lock(&g_presenters_lock);
    bool last = --p->refs == 0;
    if (last) {
        for (int i = 0; i < MAX_PRESENTERS; i++)
            if (g_presenters[i] == p)
                g_presenters[i] = nullptr;
        /* Let the owner release GPU resources after capture, never on the capture's caller. */
        while (p->captures)
            pthread_cond_wait(&g_capture_done, &g_presenters_lock);
    }
    pthread_mutex_unlock(&g_presenters_lock);
    if (!last)
        return;
    pthread_mutex_lock(&c->queue_lock);
    c->fn.vkDeviceWaitIdle(c->device);
    pthread_mutex_unlock(&c->queue_lock);
    pthread_mutex_lock(&p->lock);
    drop_surface(c, p);
    for (uint32_t i = 0; i < FRAMES; i++) {
        if (p->frames[i].fence)
            c->fn.vkDestroyFence(c->device, p->frames[i].fence, nullptr);
        if (p->frames[i].acquired)
            c->fn.vkDestroySemaphore(c->device, p->frames[i].acquired, nullptr);
    }
    if (p->pool)
        c->fn.vkDestroyCommandPool(c->device, p->pool, nullptr);
    bool attached = p->attached;
    pthread_mutex_unlock(&p->lock);
    pthread_mutex_destroy(&p->lock);
    pthread_mutex_destroy(&p->info_lock);
    if (attached)
        mime_ui_vk_detach(p->window, p->source);
    free(p);
}

static void unblock_presenter_swapchains(MvkConnection *c, Presenter *p)
{
    MvkWsi *w = c->wsi;
    if (!w)
        return;
    pthread_mutex_lock(&w->swapchains_lock);
    for (Swapchain *s = w->swapchains; s; s = s->next)
        if (s->presenter == p)
            unblock_releases(c, s);
    pthread_mutex_unlock(&w->swapchains_lock);
}

static void presenter_try_reshow(Presenter *p);

void mime_vk_window_lost(uint32_t id)
{
    pthread_mutex_lock(&g_presenters_lock);
    for (int i = 0; i < MAX_PRESENTERS; i++) {
        Presenter *p = g_presenters[i];
        if (!p || p->window != id)
            continue;
        pthread_mutex_lock(&p->lock);
        p->generation++;
        p->attached = false;
        p->shown_from = nullptr;
        unblock_presenter_swapchains(p->conn, p);
        if (p->surface || p->swapchain || p->readback || p->has_native) {
            pthread_mutex_lock(&p->conn->queue_lock);
            p->conn->fn.vkDeviceWaitIdle(p->conn->device);
            pthread_mutex_unlock(&p->conn->queue_lock);
            drop_surface(p->conn, p);
        }
        pthread_mutex_unlock(&p->lock);
    }
    pthread_mutex_unlock(&g_presenters_lock);
}

void mime_vk_window_hidden(uint32_t id)
{
    Presenter *to_hide[MAX_PRESENTERS];
    int count = 0;
    uint64_t until = mime_now_ns() + HIDE_NS;
    pthread_mutex_lock(&g_presenters_lock);
    for (int i = 0; i < MAX_PRESENTERS; i++) {
        Presenter *p = g_presenters[i];
        if (!p || p->window != id)
            continue;
        pthread_mutex_lock(&p->lock);
        p->shown_from = nullptr;
        unblock_presenter_swapchains(p->conn, p);
        if (p->swapchain || p->readback) {
            pthread_mutex_lock(&p->conn->queue_lock);
            p->conn->fn.vkDeviceWaitIdle(p->conn->device);
            pthread_mutex_unlock(&p->conn->queue_lock);
            drop_fallback(p->conn, p, false);
            drop_readback(p->conn, p);
        }
        pthread_mutex_unlock(&p->lock);
    }
    pthread_mutex_unlock(&g_presenters_lock);
    for (int i = 0; i < count; i++)
        presenter_hide_park(to_hide[i]->conn, to_hide[i]);
}

void mime_vk_window_shown(uint32_t id)
{
    Presenter *to_show[MAX_PRESENTERS];
    int count = 0;
    pthread_mutex_lock(&g_presenters_lock);
    for (int i = 0; i < MAX_PRESENTERS; i++) {
        Presenter *p = g_presenters[i];
        if (!p || p->window != id)
            continue;
        pthread_mutex_lock(&p->lock);
        p->hidden = false;
        if (p->needs_reshow && p->shown_from && p->last_queue) {
            p->refs++;
            to_show[count++] = p;
        }
        pthread_mutex_unlock(&p->lock);
    }
    pthread_mutex_unlock(&g_presenters_lock);
    for (int i = 0; i < count; i++) {
        presenter_try_reshow(to_show[i]);
        presenter_put(to_show[i]->conn, to_show[i]);
    }
}

static void presenter_attach(Presenter *p, MimeRect area, uint32_t order)
{
    pthread_mutex_lock(&p->lock);
    uint32_t gen = p->generation;
    bool need = !p->has_native;
    pthread_mutex_unlock(&p->lock);
    if (!need)
        return;
    MimeUiNative native = {};
    if (!mime_ui_vk_attach(p->window, p->source, area, order, &native))
        return;
    pthread_mutex_lock(&p->lock);
    if (p->attached)
        mime_ui_vk_detach(p->window, p->source);
    p->attached = true;
    if (p->generation == gen && !p->has_native && (native.x11 || native.surface)) {
        p->native = native;
        p->has_native = true;
        p->last_transform = -1;
    }
    pthread_mutex_unlock(&p->lock);
}

/* ------------------------------------------------------------------ zero-copy DMA-BUF & fallback present. */

typedef struct Waits {
    uint32_t count;
    VkSemaphore semaphores[32];
    VkPipelineStageFlags stages[32];
    uint64_t values[32];
} Waits;

static VkResult submit_locked(MvkConnection *c, VkQueue queue, const VkSubmitInfo *submit, VkFence fence)
{
    pthread_mutex_lock(&c->queue_lock);
    VkResult r = c->fn.vkQueueSubmit(queue, 1, submit, fence);
    pthread_mutex_unlock(&c->queue_lock);
    return r;
}

static void record_shown(Presenter *p, Swapchain *s, uint32_t index, VkQueue queue, uint32_t family, MimeRect client)
{
    p->shown_from = s;
    p->shown_index = index;
    p->shown_extent = s->extent;
    p->shown_format = s->format;
    p->shown_flip = s->flip;
    p->shown_alpha = s->premultiplied;
    p->last_client = client;
    p->last_queue = queue;
    p->last_family = family;
    p->last_serial++;
    pthread_mutex_lock(&p->info_lock);
    p->info_valid = true;
    p->info_width = s->extent.width;
    p->info_height = s->extent.height;
    p->info_client = client;
    p->info_serial = p->last_serial;
    pthread_mutex_unlock(&p->info_lock);
}

static void release_only(MvkConnection *c, VkQueue queue, const Waits *waits, Swapchain *s, uint32_t index)
{
    VkSubmitInfo sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, waits->count, waits->semaphores, waits->stages, 0,
                        nullptr, 1, &s->released[index]};
    if (submit_locked(c, queue, &sub, VK_NULL_HANDLE) == VK_SUCCESS) {
        s->pending[index] = s->binary_pending[index] = true;
        s->rel_pending[index] = false;
    }
}

static bool show_dmabuf(MvkConnection *c, Presenter *p, VkQueue queue, uint32_t family, const Waits *waits,
                        Swapchain *s, uint32_t index, const MimeUiFrame *frame, MimeRect client, uint32_t src_w,
                        uint32_t src_h)
{
    (void)src_w;
    (void)src_h;
    struct wl_surface *surf = p->native.surface;
    if (!p->has_native || p->native.x11 || !surf || !s->wl_bufs[index] || !frame->shown || !frame->pixel_width ||
        !frame->pixel_height)
        return false;
    if (p->surface || p->swapchain) {
        pthread_mutex_lock(&c->queue_lock);
        c->fn.vkQueueWaitIdle(queue);
        pthread_mutex_unlock(&c->queue_lock);
        drop_fallback(c, p, true);
    }

    /* Hold UiWindow.lock across the entire surface state + attach + syncobj + commit transaction so cut_layers
       cannot interleave wl_surface_commit between attach and set_acquire_point/set_release_point. */
    bool landing = mime_ui_vk_landing(frame, p->source);
    if (!landing && (frame->landing || (p->native.subsurface && p->native.viewport)))
        return false;

    if (s->explicit_sync) {
        if (!p->syncobj_surf && mime_wl_has_drm_syncobj())
            p->syncobj_surf = mime_wl_syncobj_surface(surf);
    } else if (p->syncobj_surf) {
        mime_wl_syncobj_surface_destroy(p->syncobj_surf);
        p->syncobj_surf = nullptr;
    }
    if (!p->tearing && mime_wl_has_tearing())
        p->tearing = mime_wl_tearing_surface(surf);

    bool use_explicit = s->explicit_sync && p->syncobj_surf != nullptr;
    uint64_t acq_pt = use_explicit ? ++s->acq_point : 0;
    VkSemaphore sig_sem = use_explicit ? s->acq_sem : s->released[index];
    VkTimelineSemaphoreSubmitInfo tsi = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, waits->count,
                                         waits->values, 1, &acq_pt};
    VkSubmitInfo sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO, use_explicit ? &tsi : nullptr, waits->count, waits->semaphores,
                        waits->stages, 0, nullptr, 1, &sig_sem};
    if (submit_locked(c, queue, &sub, VK_NULL_HANDLE) != VK_SUCCESS) {
        if (landing)
            mime_ui_vk_landed(frame);
        return false;
    }

    int32_t xform = s->flip ? WL_OUTPUT_TRANSFORM_FLIPPED_180 : WL_OUTPUT_TRANSFORM_NORMAL;
    if (p->last_transform != xform) {
        wl_surface_set_buffer_transform(surf, xform);
        p->last_transform = xform;
    }
    bool opaque = !s->premultiplied;
    if (opaque != p->opaque_set) {
        struct wl_region *reg = opaque && mime_wl_compositor() ? wl_compositor_create_region(mime_wl_compositor()) : nullptr;
        if (reg) {
            wl_region_add(reg, 0, 0, INT32_MAX, INT32_MAX);
            wl_surface_set_opaque_region(surf, reg);
            wl_region_destroy(reg);
            p->opaque_set = true;
        } else {
            wl_surface_set_opaque_region(surf, nullptr);
            p->opaque_set = false;
        }
    }
    if (p->tearing) {
        bool async = s->mode == VK_PRESENT_MODE_IMMEDIATE_KHR;
        if (async != p->tearing_async) {
            mime_wl_tearing_set_async(p->tearing, async);
            p->tearing_async = async;
        }
    }

    wl_surface_attach(surf, s->wl_bufs[index]->buffer, 0, 0);
    if (use_explicit) {
        uint64_t rel_pt = ++s->rel_point[index];
        mime_wl_syncobj_set_acquire(p->syncobj_surf, s->wl_acq_tl, acq_pt);
        mime_wl_syncobj_set_release(p->syncobj_surf, s->wl_rel_tl[index], rel_pt);
        s->last_acq_point[index] = acq_pt;
        s->rel_pending[index] = true;
        s->binary_pending[index] = false;
    } else {
        atomic_store_explicit(&s->wl_bufs[index]->busy, true, memory_order_release);
        s->rel_pending[index] = false;
        s->binary_pending[index] = true;
    }
    wl_surface_damage_buffer(surf, 0, 0, INT32_MAX, INT32_MAX);
    wl_surface_commit(surf);
    if (p->native.display)
        wl_display_flush(p->native.display);
    if (landing)
        mime_ui_vk_landed(frame);

    s->pending[index] = true;
    record_shown(p, s, index, queue, family, client);
    return true;
}

static bool make_fallback_swapchain(MvkConnection *c, Presenter *p, VkQueue queue, Swapchain *s, VkExtent2D want)
{
    MvkWsi *w = c->wsi;
    VkSurfaceCapabilitiesKHR caps;
    VkSurfaceFormatKHR fmts[64];
    VkPresentModeKHR modes[16];
    uint32_t nf = 64, nm = 16;
    if (w->SurfaceCapabilities(c->physical_device, p->surface, &caps) != VK_SUCCESS ||
        w->SurfaceFormats(c->physical_device, p->surface, &nf, fmts) < 0 || !nf)
        return false;
    VkExtent2D ext = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent : want;
    ext.width = MIME_MIN(MIME_MAX(ext.width, caps.minImageExtent.width), caps.maxImageExtent.width);
    ext.height = MIME_MIN(MIME_MAX(ext.height, caps.minImageExtent.height), caps.maxImageExtent.height);
    if (!ext.width || !ext.height || !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        return false;

    bool srgb = s->format == VK_FORMAT_B8G8R8A8_SRGB || s->format == VK_FORMAT_R8G8B8A8_SRGB;
    VkSurfaceFormatKHR fmt = fmts[0];
    const VkFormat pref[2] = {srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM,
                              srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM};
    for (int k = 0; k < 2; k++)
        for (uint32_t i = 0; i < nf; i++)
            if (fmts[i].format == pref[k] && fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                fmt = fmts[i];
                k = 2;
                break;
            }
    if (w->SurfacePresentModes(c->physical_device, p->surface, &nm, modes) < 0)
        nm = 0;
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    VkPresentModeKHR order[3] = {s->mode, s->mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? VK_PRESENT_MODE_MAILBOX_KHR
                                                                                   : VK_PRESENT_MODE_FIFO_KHR,
                                 VK_PRESENT_MODE_FIFO_KHR};
    for (int k = 0; k < 3; k++)
        for (uint32_t i = 0; i < nm; i++)
            if (modes[i] == order[k]) {
                mode = modes[i];
                k = 3;
                break;
            }

    uint32_t count = MIME_MIN(caps.minImageCount + 1, MAX_HOST_IMAGES);
    if (caps.maxImageCount && count > caps.maxImageCount)
        count = caps.maxImageCount;
    VkCompositeAlphaFlagBitsKHR alpha = (s->premultiplied && (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR))
                                            ? VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR
                                            : VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & alpha))
        alpha = (VkCompositeAlphaFlagBitsKHR)(caps.supportedCompositeAlpha & -caps.supportedCompositeAlpha);
    VkDeviceSize bytes = (VkDeviceSize)count * ext.width * ext.height * 4;
    if (p->swapchain && !mvk_budget_fits(c, bytes)) {
        pthread_mutex_lock(&c->queue_lock);
        c->fn.vkQueueWaitIdle(queue);
        pthread_mutex_unlock(&c->queue_lock);
        drop_fallback(c, p, false);
    }
    if (!p->swapchain && !mvk_budget_fits(c, bytes))
        return false;

    VkSwapchainCreateInfoKHR info = {
        VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, nullptr, 0, p->surface, count, fmt.format, fmt.colorSpace, ext, 1,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr, caps.currentTransform, alpha, mode,
        VK_TRUE, p->swapchain,
    };
    VkSwapchainKHR sc;
    pthread_rwlock_wrlock(&g_swapchain_lock);
    VkResult r = w->CreateSwapchain(c->device, &info, nullptr, &sc);
    pthread_rwlock_unlock(&g_swapchain_lock);
    if (p->swapchain) {
        pthread_mutex_lock(&c->queue_lock);
        c->fn.vkQueueWaitIdle(queue);
        pthread_mutex_unlock(&c->queue_lock);
        drop_fallback(c, p, false);
    }
    if (r != VK_SUCCESS)
        return false;
    p->swapchain = sc;
    p->count = MAX_HOST_IMAGES;
    w->GetSwapchainImages(c->device, sc, &p->count, p->images);
    for (uint32_t i = 0; i < p->count; i++)
        p->done[i] = new_semaphore(c);
    if (s->has_metadata && w->SetHdrMetadata)
        w->SetHdrMetadata(c->device, 1, &p->swapchain, &s->metadata);
    p->srgb = srgb;
    p->premultiplied = s->premultiplied;
    p->extent = ext;
    p->wanted_mode = s->mode;
    p->stale = false;
    return true;
}

static bool show_fallback(MvkConnection *c, Presenter *p, VkQueue queue, uint32_t family, const Waits *waits,
                          Swapchain *s, uint32_t index, const MimeUiFrame *frame, MimeRect client, uint32_t src_w,
                          uint32_t src_h)
{
    MvkWsi *w = c->wsi;
    if (!p->has_native || !frame->shown || !frame->pixel_width || !frame->pixel_height || !can_fallback(w))
        return false;
    if (!p->surface) {
        drop_wl_addons(p);
        VkResult r = VK_ERROR_EXTENSION_NOT_PRESENT;
        if (p->native.x11 && w->CreateXlibSurface) {
            VkXlibSurfaceCreateInfoKHR xi = {VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR, nullptr, 0,
                                             p->native.display, (Window)p->native.window};
            r = w->CreateXlibSurface(c->instance, &xi, nullptr, &p->surface);
        } else if (!p->native.x11 && p->native.surface && w->CreateWaylandSurface) {
            VkWaylandSurfaceCreateInfoKHR wi = {VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR, nullptr, 0,
                                                p->native.display, p->native.surface};
            r = w->CreateWaylandSurface(c->instance, &wi, nullptr, &p->surface);
        }
        if (r != VK_SUCCESS)
            return false;
        mvk_instance_presented(c);
    }
    if (p->checked_family != family) {
        VkBool32 ok = VK_FALSE;
        VkQueueFamilyProperties qf[32];
        uint32_t qn = 32;
        w->SurfaceSupport(c->physical_device, family, p->surface, &ok);
        c->fn.vkGetPhysicalDeviceQueueFamilyProperties(c->physical_device, &qn, qf);
        p->supported = ok && family < qn && (qf[family].queueFlags & VK_QUEUE_GRAPHICS_BIT);
        p->checked_family = family;
    }
    if (!p->supported || !ensure_pool(c, p, family))
        return false;

    VkExtent2D want = {frame->pixel_width, frame->pixel_height};
    bool srgb = s->format == VK_FORMAT_B8G8R8A8_SRGB || s->format == VK_FORMAT_R8G8B8A8_SRGB;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!p->swapchain || p->stale || p->srgb != srgb || p->wanted_mode != s->mode ||
            p->premultiplied != s->premultiplied || p->extent.width != want.width || p->extent.height != want.height) {
            wait_frames(c, p);
            if (!make_fallback_swapchain(c, p, queue, s, want))
                return false;
        }
        Frame *f = &p->frames[p->frame];
        c->fn.vkWaitForFences(c->device, 1, &f->fence, VK_TRUE, UINT64_MAX);
        uint32_t target = 0;
        VkResult r = w->AcquireNextImage(c->device, p->swapchain, ACQUIRE_TIMEOUT_NS, f->acquired, VK_NULL_HANDLE,
                                         &target);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            p->stale = true;
            continue;
        }
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
            return false;
        if (r == VK_SUBOPTIMAL_KHR)
            p->stale = true;
        p->frame = (p->frame + 1) % FRAMES;

        VkCommandBuffer cmd = f->cmd;
        VkImage dst = p->images[target], src = s->images[index];
        uint32_t cw = src_w && src_w <= s->extent.width ? src_w : s->extent.width;
        uint32_t ch = src_h && src_h <= s->extent.height ? src_h : s->extent.height;
        VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                       VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        c->fn.vkResetCommandBuffer(cmd, 0);
        c->fn.vkBeginCommandBuffer(cmd, &bi);
        barrier(c, cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        barrier(c, cmd, src, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0,
                VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkImageBlit reg = {
            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, s->flip ? (int32_t)ch : 0, 0}, {(int32_t)cw, s->flip ? 0 : (int32_t)ch, 1}},
            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int32_t)p->extent.width, (int32_t)p->extent.height, 1}},
        };
        c->fn.vkCmdBlitImage(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             1, &reg, (cw == p->extent.width && ch == p->extent.height) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
        barrier(c, cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_ACCESS_TRANSFER_READ_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        barrier(c, cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_ACCESS_TRANSFER_WRITE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        c->fn.vkEndCommandBuffer(cmd);

        Waits all = *waits;
        all.semaphores[all.count] = f->acquired;
        all.stages[all.count++] = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSemaphore sigs[2] = {p->done[target], s->released[index]};
        VkSubmitInfo sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, all.count, all.semaphores, all.stages, 1, &cmd, 2,
                            sigs};
        c->fn.vkResetFences(c->device, 1, &f->fence);
        bool landing = mime_ui_vk_landing(frame, p->source);
        pthread_mutex_lock(&c->queue_lock);
        if (c->fn.vkQueueSubmit(queue, 1, &sub, f->fence) != VK_SUCCESS) {
            VkSubmitInfo none = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
            c->fn.vkQueueSubmit(queue, 1, &none, f->fence);
            pthread_mutex_unlock(&c->queue_lock);
            if (landing)
                mime_ui_vk_landed(frame);
            return false;
        }
        s->pending[index] = s->binary_pending[index] = true;
        s->rel_pending[index] = false;
        VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 1, &p->done[target], 1, &p->swapchain,
                               &target, nullptr};
        pthread_rwlock_rdlock(&g_swapchain_lock);
        r = w->QueuePresent(queue, &pi);
        pthread_rwlock_unlock(&g_swapchain_lock);
        pthread_mutex_unlock(&c->queue_lock);
        if (landing)
            mime_ui_vk_landed(frame);
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR)
            p->stale = true;
        record_shown(p, s, index, queue, family, client);
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ present, acquire, teardown & OpenGL chain. */

static void present_one(MvkConnection *c, VkQueue queue, uint32_t family, const Waits *waits, Swapchain *s,
                        uint32_t index, const MvkTarget *t, uint32_t src_w, uint32_t src_h)
{
    uint32_t source = mime_ui_vk_layers() ? t->source : 0;
    if (s->presenter && (s->presenter->window != t->window || s->presenter->source != source)) {
        unblock_releases(c, s);
        presenter_put(c, s->presenter);
        s->presenter = nullptr;
    }
    if (!s->presenter && t->window && (s->dmabuf || can_fallback(c->wsi)))
        s->presenter = presenter_get(c, t->window, source);
    Presenter *p = s->presenter;
    bool shown = false;

    MvkTarget now = *t;
    int32_t width = t->client.right - t->client.left, height = t->client.bottom - t->client.top;
    if (p) {
        pthread_mutex_lock(&g_presenters_lock);
        if (now.stamp && p->placed.stamp && (int32_t)(p->placed.stamp - now.stamp) > 0) {
            now.client = p->placed.client;
            now.visible = p->placed.visible;
            now.order = p->placed.order;
            now.stamp = p->placed.stamp;
        }
        pthread_mutex_unlock(&g_presenters_lock);
        t = &now;
    }

    if (src_w > s->extent.width)
        src_w = s->extent.width;
    if (src_h > s->extent.height)
        src_h = s->extent.height;
    if (!src_w || !src_h)
        src_w = src_h = 0;

    MimeRect area = {MIME_MAX(t->visible.left, t->client.left), MIME_MAX(t->visible.top, t->client.top),
                     MIME_MIN(t->visible.right, t->client.right), MIME_MIN(t->visible.bottom, t->client.bottom)};
    if (area.right <= area.left || area.bottom <= area.top)
        area = (MimeRect){};
    if (p) {
        if (area.right > area.left || p->has_native)
            presenter_attach(p, area, t->order);
        MimeUiFrame frame = {};
        MimeUiPlace place = {
            .client = t->client, .visible = t->visible, .order = t->order, .stamp = t->stamp,
            .buf_width = s->dmabuf ? s->extent.width : 0, .buf_height = s->dmabuf ? s->extent.height : 0,
            .src_width = s->dmabuf ? src_w : 0, .src_height = s->dmabuf ? src_h : 0,
        };
        MimeRect image = {t->client.left, t->client.top, t->client.left + width, t->client.top + height};
        if (mime_ui_vk_frame(t->window, source, &place, image, &frame)) {
            pthread_mutex_lock(&p->lock);
            p->last_source = t->source;
            shown = (s->dmabuf && p->has_native && !p->native.x11 && p->native.surface)
                        ? show_dmabuf(c, p, queue, family, waits, s, index, &frame, t->client, src_w, src_h)
                        : show_fallback(c, p, queue, family, waits, s, index, &frame, t->client, src_w, src_h);
            pthread_mutex_unlock(&p->lock);
            if (frame.subsurface)
                mime_ui_vk_shown(t->window, source, frame.serial, shown);
        }
    }
    if (!shown)
        release_only(c, queue, waits, s, index);
}

void mvk_wsi_drain(MvkConnection *c)
{
    (void)c;
    if (mime_wl_display())
        wl_display_flush(mime_wl_display());
}

void mvk_wsi_present(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    VkQueue queue = (VkQueue)(uintptr_t)mvk_get_handle(d, 1);
    Waits waits = {};
    uint32_t wait_count = mvk_get_u32(d);
    for (uint32_t i = 0; i < wait_count; i++) {
        VkSemaphore sem = (VkSemaphore)mvk_get_handle(d, 0);
        if (sem && waits.count < 31) {
            waits.semaphores[waits.count] = sem;
            waits.stages[waits.count++] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        }
    }
    uint32_t count = mvk_get_u32(d), family = 0;
    if (d->error || !queue || !queue_family(c, queue, &family))
        return;
    wsi_of(c);

    if (waits.count && count > 1) {
        VkSubmitInfo sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, waits.count, waits.semaphores, waits.stages};
        submit_locked(c, queue, &sub, VK_NULL_HANDLE);
        pthread_mutex_lock(&c->queue_lock);
        c->fn.vkQueueWaitIdle(queue);
        pthread_mutex_unlock(&c->queue_lock);
        waits.count = 0;
    }

    for (uint32_t i = 0; i < count; i++) {
        Swapchain *s = (Swapchain *)(uintptr_t)mvk_get_handle(d, 0);
        uint32_t index = mvk_get_u32(d);
        MvkTarget t = {.window = mvk_get_u32(d)};
        t.client.left = (int32_t)mvk_get_u32(d);
        t.client.top = (int32_t)mvk_get_u32(d);
        t.client.right = (int32_t)mvk_get_u32(d);
        t.client.bottom = (int32_t)mvk_get_u32(d);
        t.source = mvk_get_u32(d);
        t.order = mvk_get_u32(d);
        t.visible.left = (int32_t)mvk_get_u32(d);
        t.visible.top = (int32_t)mvk_get_u32(d);
        t.visible.right = (int32_t)mvk_get_u32(d);
        t.visible.bottom = (int32_t)mvk_get_u32(d);
        t.stamp = mvk_get_u32(d);
        uint32_t src_w = mvk_get_u32(d), src_h = mvk_get_u32(d);
        if (d->error || !s || index >= s->count)
            break;
        if (s->pending[index]) {
            mime_warn("vulkan: image %u of a swapchain presented twice", index);
            continue;
        }
        present_one(c, queue, family, &waits, s, index, &t, src_w, src_h);
        waits.count = 0;
    }
}

void mvk_wsi_acquire(MvkCall *call)
{
    MvkConnection *c = call->conn;
    MvkDecoder *d = &call->in;
    Swapchain *s = (Swapchain *)(uintptr_t)mvk_get_handle(d, 0);
    uint32_t index = mvk_get_u32(d);
    VkSemaphore semaphore = (VkSemaphore)mvk_get_handle(d, 0);
    VkFence fence = (VkFence)mvk_get_handle(d, 0);
    if (d->error || !s || index >= s->count || !c->queue_count)
        return;

    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSemaphore wait_sem = VK_NULL_HANDLE;
    uint64_t wait_val = 0, sig_val = 0;
    bool wait_tl = false;

    if (s->binary_pending[index]) {
        wait_sem = s->released[index];
    } else if (s->rel_pending[index] && s->explicit_sync) {
        bool same_front = false;
        uint32_t clear_win = 0, clear_src = 0;
        if (s->presenter) {
            pthread_mutex_lock(&s->presenter->lock);
            if (s->presenter->shown_from == s && s->presenter->shown_index == index) {
                same_front = true;
                clear_win = s->presenter->window;
                clear_src = s->presenter->source;
                s->presenter->shown_from = nullptr;
            }
            pthread_mutex_unlock(&s->presenter->lock);
        }
        /* Detach the currently-shown buffer outside Presenter.lock so the compositor releases its syncobj point
           immediately instead of risking a conflicting release point on re-attach. */
        if (same_front && clear_win)
            mime_ui_vk_clear_surface(clear_win, clear_src);
        if (s->rel_sem[index] && s->rel_point[index]) {
            wait_sem = s->rel_sem[index];
            wait_val = s->rel_point[index];
            wait_tl = true;
        } else if (s->acq_sem && s->last_acq_point[index]) {
            wait_sem = s->acq_sem;
            wait_val = s->last_acq_point[index];
            wait_tl = true;
        }
        if (wait_tl && c->wsi && c->wsi->GetSemaphoreCounter) {
            uint64_t done_pt = 0;
            if (c->wsi->GetSemaphoreCounter(c->device, wait_sem, &done_pt) == VK_SUCCESS && done_pt >= wait_val) {
                wait_sem = VK_NULL_HANDLE;
                wait_tl = false;
            }
        }
    } else if (s->dmabuf && !s->explicit_sync && s->wl_bufs[index] &&
               atomic_load_explicit(&s->wl_bufs[index]->busy, memory_order_acquire)) {
        /* implicit-sync compositor: detach live frontbuffer if re-acquiring shown_index and wait briefly for release. */
        bool same_front = false;
        uint32_t clear_win = 0, clear_src = 0;
        if (s->presenter) {
            pthread_mutex_lock(&s->presenter->lock);
            if (s->presenter->shown_from == s && s->presenter->shown_index == index) {
                same_front = true;
                clear_win = s->presenter->window;
                clear_src = s->presenter->source;
                s->presenter->shown_from = nullptr;
            }
            pthread_mutex_unlock(&s->presenter->lock);
        }
        if (same_front && clear_win)
            mime_ui_vk_clear_surface(clear_win, clear_src);
        for (int tries = 0; tries < 80 && atomic_load_explicit(&s->wl_bufs[index]->busy, memory_order_acquire) &&
                            !atomic_load_explicit(&c->closing, memory_order_acquire);
             tries++) {
            struct timespec pause = {0, 100000};
            nanosleep(&pause, nullptr);
        }
    }

    if (!wait_sem && !semaphore && !fence) {
        s->pending[index] = s->binary_pending[index] = s->rel_pending[index] = false;
        return;
    }
    VkTimelineSemaphoreSubmitInfo tsi = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, wait_sem ? 1u : 0u,
                                         &wait_val, semaphore ? 1u : 0u, &sig_val};
    VkSubmitInfo sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO, wait_tl ? &tsi : nullptr, wait_sem ? 1u : 0u, &wait_sem, &stage,
                        0, nullptr, semaphore ? 1u : 0u, &semaphore};
    VkQueue q = (s->presenter && s->presenter->last_queue) ? s->presenter->last_queue : c->queues[0].queue;
    if (submit_locked(c, q, &sub, fence) == VK_SUCCESS)
        s->pending[index] = s->binary_pending[index] = s->rel_pending[index] = false;
}

static void free_swapchain(MvkConnection *c, Swapchain *s)
{
    uint32_t clear_win[MAX_PRESENTERS], clear_src[MAX_PRESENTERS];
    int clear_n = 0;
    pthread_mutex_lock(&g_presenters_lock);
    for (int i = 0; i < MAX_PRESENTERS; i++) {
        Presenter *p = g_presenters[i];
        if (!p || p->shown_from != s)
            continue;
        pthread_mutex_lock(&p->lock);
        if (p->shown_from == s) {
            if (s->dmabuf && p->has_native && !p->native.x11 && p->native.surface && clear_n < MAX_PRESENTERS) {
                clear_win[clear_n] = p->window;
                clear_src[clear_n] = p->source;
                clear_n++;
            }
            p->shown_from = nullptr;
        }
        pthread_mutex_unlock(&p->lock);
    }
    pthread_mutex_unlock(&g_presenters_lock);
    for (int i = 0; i < clear_n; i++)
        mime_ui_vk_clear_surface(clear_win[i], clear_src[i]);

    unblock_releases(c, s);
    pthread_mutex_lock(&c->queue_lock);
    c->fn.vkDeviceWaitIdle(c->device);
    pthread_mutex_unlock(&c->queue_lock);
    if (s->presenter)
        presenter_put(c, s->presenter);
    destroy_swapchain_images(c, s);
    free(s);
}

void mvk_wsi_destroy_swapchain(MvkCall *call)
{
    MvkConnection *c = call->conn;
    uint64_t id = mvk_get_u64(&call->in);
    Swapchain *s = (Swapchain *)(uintptr_t)mvk_lookup(c, id);
    if (!s || call->in.error)
        return;
    MvkWsi *w = c->wsi;
    if (w) {
        pthread_mutex_lock(&w->swapchains_lock);
        for (Swapchain **it = &w->swapchains; *it; it = &(*it)->next)
            if (*it == s) {
                *it = s->next;
                break;
            }
        pthread_mutex_unlock(&w->swapchains_lock);
    }
    for (uint32_t i = 0; i < s->count; i++)
        mvk_bind(c, s->image_ids[i], 0);
    mvk_bind(c, id, 0);
    free_swapchain(c, s);
}

void mvk_wsi_close(MvkConnection *c)
{
    MvkWsi *w = c->wsi;
    if (!w)
        return;
    while (atomic_load_explicit(&g_captures, memory_order_acquire) != 0) {
        struct timespec pause = {0, 100000};
        nanosleep(&pause, nullptr);
    }
    for (;;) {
        pthread_mutex_lock(&w->swapchains_lock);
        Swapchain *s = w->swapchains;
        if (s)
            w->swapchains = s->next;
        pthread_mutex_unlock(&w->swapchains_lock);
        if (!s)
            break;
        free_swapchain(c, s);
    }
    if (w->drm_fd >= 0)
        close(w->drm_fd);
    pthread_mutex_destroy(&w->swapchains_lock);
    free(w);
}

MvkImageChain *mvk_wsi_chain_create(MvkConnection *c, VkImage image, VkFormat format, VkExtent2D extent)
{
    if (!wsi_of(c))
        return nullptr;
    Swapchain *s = calloc(1, sizeof(*s));
    if (!s)
        return nullptr;
    *s = (Swapchain){.format = format, .extent = extent, .mode = VK_PRESENT_MODE_FIFO_KHR, .count = 1,
                     .images = {image}, .flip = true, .external_image = true, .released = {new_semaphore(c)}};
    if (!s->released[0]) {
        free(s);
        return nullptr;
    }
    return s;
}

void mvk_wsi_chain_present(MvkConnection *c, MvkImageChain *s, VkQueue queue, uint32_t family, VkSemaphore rendered,
                           const MvkTarget *target, bool sync)
{
    if (!wsi_of(c) || !s || s->pending[0])
        return;
    s->mode = sync ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_IMMEDIATE_KHR;
    Waits waits = rendered ? (Waits){1, {rendered}, {VK_PIPELINE_STAGE_ALL_COMMANDS_BIT}} : (Waits){};
    present_one(c, queue, family, &waits, s, 0, target, 0, 0);
}

VkSemaphore mvk_wsi_chain_acquire(MvkConnection *c, MvkImageChain *s)
{
    (void)c;
    if (!s || !s->pending[0])
        return VK_NULL_HANDLE;
    s->pending[0] = s->binary_pending[0] = false;
    return s->released[0];
}

void mvk_wsi_chain_destroy(MvkConnection *c, MvkImageChain *s)
{
    if (!s)
        return;
    s->images[0] = VK_NULL_HANDLE;
    free_swapchain(c, s);
}

/* ------------------------------------------------------------------ on-demand readback & layer notice. */

static uint8_t half_to_u8(uint16_t h)
{
    uint32_t sign = (h >> 15) & 1u, exp = (h >> 10) & 0x1Fu, mant = h & 0x3FFu;
    if (sign || exp == 31)
        return 0;
    float f;
    if (!exp) {
        f = ldexpf((float)mant, -24);
    } else {
        uint32_t bits = ((exp + 112u) << 23) | (mant << 13);
        memcpy(&f, &bits, 4);
    }
    if (f <= 0.0f)
        return 0;
    if (f >= 1.0f)
        return 255;
    float s = f <= 0.0031308f ? f * 12.92f : 1.055f * powf(f, 1.0f / 2.4f) - 0.055f;
    return (uint8_t)lroundf(MIME_MIN(MIME_MAX(s, 0.0f), 1.0f) * 255.0f);
}

static void convert_rows_bgra(void *pixels, uint32_t stride, const uint8_t *from, uint32_t w, uint32_t h,
                              VkFormat format, bool flip, bool alpha)
{
    uint32_t opaque = alpha ? 0 : 0xFF000000u;
    for (uint32_t y = 0; y < h; y++) {
        uint32_t sy = flip ? h - 1 - y : y;
        uint32_t *to = (uint32_t *)((uint8_t *)pixels + (size_t)y * stride);
        if (format == VK_FORMAT_R16G16B16A16_SFLOAT) {
            const uint16_t *in = (const uint16_t *)(from + (size_t)sy * w * 8);
            for (uint32_t x = 0; x < w; x++)
                to[x] = ((alpha ? (uint32_t)half_to_u8(in[x * 4 + 3]) : 255u) << 24) |
                        ((uint32_t)half_to_u8(in[x * 4 + 0]) << 16) | ((uint32_t)half_to_u8(in[x * 4 + 1]) << 8) |
                        (uint32_t)half_to_u8(in[x * 4 + 2]);
        } else if (format == VK_FORMAT_A2B10G10R10_UNORM_PACK32) {
            const uint32_t *in = (const uint32_t *)(from + (size_t)sy * w * 4);
            for (uint32_t x = 0; x < w; x++) {
                uint32_t v = in[x];
                to[x] = ((alpha ? ((v >> 30) & 3u) * 85u : 255u) << 24) | (((v & 0x3FFu) >> 2) << 16) |
                        ((((v >> 10) & 0x3FFu) >> 2) << 8) | (((v >> 20) & 0x3FFu) >> 2);
            }
        } else if (format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_R8G8B8A8_SRGB ||
                   format == VK_FORMAT_A8B8G8R8_UNORM_PACK32 || format == VK_FORMAT_A8B8G8R8_SRGB_PACK32) {
            const uint32_t *in = (const uint32_t *)(from + (size_t)sy * w * 4);
            for (uint32_t x = 0; x < w; x++)
                to[x] = (in[x] & 0xFF00FF00u) | ((in[x] & 0xFFu) << 16) | ((in[x] >> 16) & 0xFFu) | opaque;
        } else {
            const uint32_t *in = (const uint32_t *)(from + (size_t)sy * w * 4);
            for (uint32_t x = 0; x < w; x++)
                to[x] = in[x] | opaque;
        }
    }
}

static bool readback_copy_shown(MvkConnection *c, Presenter *p)
{
    Swapchain *s = p->shown_from;
    if (!s || !s->images[p->shown_index] || !p->last_queue || !ensure_pool(c, p, p->last_family))
        return false;
    if (!settle_pending_copy(c, p, 0))
        return false;
    VkCommandBuffer cmd;
    VkFence fence;
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, p->pool,
                                      VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (c->fn.vkAllocateCommandBuffers(c->device, &ai, &cmd) != VK_SUCCESS)
        return false;
    if (c->fn.vkCreateFence(c->device, &fi, nullptr, &fence) != VK_SUCCESS) {
        c->fn.vkFreeCommandBuffers(c->device, p->pool, 1, &cmd);
        return false;
    }
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                   VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VkImage src = s->images[p->shown_index];
    VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              .imageExtent = {p->shown_extent.width, p->shown_extent.height, 1}};
    c->fn.vkBeginCommandBuffer(cmd, &bi);
    barrier(c, cmd, src, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    c->fn.vkCmdCopyImageToBuffer(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, p->readback, 1, &copy);
    barrier(c, cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_ACCESS_TRANSFER_READ_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    c->fn.vkEndCommandBuffer(cmd);

    VkSubmitInfo sub = {VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd};
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 2;
    if (pthread_mutex_timedlock(&c->queue_lock, &until)) {
        c->fn.vkDestroyFence(c->device, fence, nullptr);
        c->fn.vkFreeCommandBuffers(c->device, p->pool, 1, &cmd);
        return false;
    }
    bool ok = c->fn.vkQueueSubmit(p->last_queue, 1, &sub, fence) == VK_SUCCESS;
    pthread_mutex_unlock(&c->queue_lock);
    VkResult waited = ok ? c->fn.vkWaitForFences(c->device, 1, &fence, VK_TRUE, 2000000000ull) : VK_SUCCESS;
    if (waited == VK_TIMEOUT) {
        /* keep timed-out copy fence & command buffer tracked so drop_readback/teardown waits safely without UAF. */
        p->pending_copy = cmd;
        p->pending_copy_fence = fence;
        return false;
    }
    c->fn.vkDestroyFence(c->device, fence, nullptr);
    c->fn.vkFreeCommandBuffers(c->device, p->pool, 1, &cmd);
    return ok && waited == VK_SUCCESS;
}

bool mvk_wsi_readback(uint32_t window, uint32_t source, void *pixels, uint32_t capacity_width, uint32_t capacity_height,
                      uint32_t stride, uint32_t *width, uint32_t *height, MimeRect *client, uint64_t *serial,
                      uint32_t *flags)
{
    atomic_fetch_add_explicit(&g_captures, 1, memory_order_acq_rel);
    bool layers = mime_ui_vk_layers();
    if (pixels)
        mime_vk_sync();
    if (pixels) {
        if (!lock_until(&g_presenters_lock, deadline))
            return false;
    } else {
        pthread_mutex_lock(&g_presenters_lock);
    }
    Presenter *p = nullptr;
    for (int i = 0; i < MAX_PRESENTERS; i++) {
        Presenter *q = g_presenters[i];
        if (q && q->window == window && (layers ? q->source == source : (!source || q->last_source == source))) {
            p = q;
            p->captures++;
            break;
        }
    }
    pthread_mutex_unlock(&g_presenters_lock);
    if (!p) {
        atomic_fetch_sub_explicit(&g_captures, 1, memory_order_acq_rel);
        return false;
    }

    MvkConnection *c = p->conn;
    bool ok = false;
    if (!pixels) {
        pthread_mutex_lock(&p->info_lock);
        if ((ok = p->info_valid)) {
            *width = p->info_width;
            *height = p->info_height;
            *client = p->info_client;
            *serial = p->info_serial;
        }
        pthread_mutex_unlock(&p->info_lock);
        presenter_put(c, p);
        atomic_fetch_sub_explicit(&g_captures, 1, memory_order_acq_rel);
        return ok;
    }

    pthread_mutex_lock(&p->lock);
    if (!p->shown_from || !p->shown_from->images[p->shown_index] || !p->last_queue)
        goto out;
    uint32_t w = p->shown_extent.width, h = p->shown_extent.height;
    *width = w;
    *height = h;
    *client = p->last_client;
    *serial = p->last_serial;
    *flags = p->shown_alpha ? MIME_READBACK_ALPHA : 0;
    if (w > capacity_width || h > capacity_height) {
        ok = true;
        goto out;
    }
    VkDeviceSize size = (VkDeviceSize)w * h * (p->shown_format == VK_FORMAT_R16G16B16A16_SFLOAT ? 8u : 4u);
    if (p->readback_serial == p->last_serial && p->readback_size >= size && p->readback_map) {
        convert_rows_bgra(pixels, stride, p->readback_map, w, h, p->shown_format, p->shown_flip, p->shown_alpha);
        ok = true;
        goto out;
    }
    if (p->readback_size < size) {
        drop_readback(c, p);
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, size,
                                 VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
        if (c->fn.vkCreateBuffer(c->device, &bi, nullptr, &p->readback) != VK_SUCCESS)
            goto out;
        VkMemoryRequirements req;
        c->fn.vkGetBufferMemoryRequirements(c->device, p->readback, &req);
        const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        int32_t type = memory_type(c, req.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        p->readback_coherent = type >= 0;
        if (type < 0)
            type = memory_type(c, req.memoryTypeBits, host);
        if (type < 0) {
            type = memory_type(c, req.memoryTypeBits,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            p->readback_coherent = true;
        }
        VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, (uint32_t)type};
        if (type < 0 || mvk_budget_allocate(c, &alloc, req.memoryTypeBits, &p->readback_memory) != VK_SUCCESS ||
            c->fn.vkBindBufferMemory(c->device, p->readback, p->readback_memory, 0) != VK_SUCCESS ||
            c->fn.vkMapMemory(c->device, p->readback_memory, 0, VK_WHOLE_SIZE, 0, (void **)&p->readback_map) != VK_SUCCESS)
            goto out;
        p->readback_size = size;
    }
    if (readback_copy_shown(c, p)) {
        if (!p->readback_coherent) {
            VkMappedMemoryRange range = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, p->readback_memory, 0,
                                         VK_WHOLE_SIZE};
            c->fn.vkInvalidateMappedMemoryRanges(c->device, 1, &range);
        }
        convert_rows_bgra(pixels, stride, p->readback_map, w, h, p->shown_format, p->shown_flip, p->shown_alpha);
        p->readback_serial = p->last_serial;
        ok = true;
    }
out:
    pthread_mutex_unlock(&p->lock);
    presenter_put(c, p);
    atomic_fetch_sub_explicit(&g_captures, 1, memory_order_acq_rel);
    return ok;
}

void mime_vk_layer(const MimeWinLayer *layer)
{
    if (!mime_ui_vk_layers())
        return;
    pthread_mutex_lock(&g_presenters_lock);
    Presenter *p = nullptr;
    for (int i = 0; i < MAX_PRESENTERS && !p; i++)
        if (g_presenters[i] && g_presenters[i]->window == layer->window_id && g_presenters[i]->source == layer->source)
            p = g_presenters[i];
    MvkTarget t = {layer->window_id, layer->source, layer->order, layer->client, layer->visible, layer->stamp};
    MimeRect area = shown_area(&t);
    bool visible = area.right > area.left;
    if (p) {
        p->refs++;
        p->placed = t;
        pthread_mutex_lock(&p->lock);
        if (!visible) {
            p->needs_reshow = true;
        } else if (p->shown_from) {
            MimeRect last = shown_area(&p->last_target);
            if (last.right <= last.left || memcmp(&area, &last, sizeof(area)) != 0 ||
                memcmp(&t.client, &p->last_target.client, sizeof(t.client)) != 0)
                p->needs_reshow = true;
        }
        pthread_mutex_unlock(&p->lock);
    }
    pthread_mutex_unlock(&g_presenters_lock);
    if (!p)
        return;
    MimeUiPlace place = {
        .client = t.client, .visible = t.visible, .order = t.order, .stamp = t.stamp,
        .follows = layer->follows != 0, .hidden = layer->hidden,
        .hidden_count = MIME_MIN(layer->hidden_count, MIME_LAYER_HIDDEN_MAX),
    };
    mime_ui_vk_place(t.window, t.source, &place);
    if (visible)
        presenter_try_reshow(p);
    presenter_put(p->conn, p);
}
