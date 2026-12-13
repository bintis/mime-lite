#include "../vulkan/display.h"
#include "../vulkan/gamma.h"
#include "ui_internal.h"
#include "wayland.h"

#include <linux/input-event-codes.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wayland-client.h>

#define MAX_WINDOWS 256
#define MAX_VK_LAYERS 8
#define GDI_META_MAGIC 0x47444931u
#define GDI_META_OPAQUE 1u
#ifndef MIME_GDI_HEADER_SIZE
#define MIME_GDI_HEADER_SIZE 4096ull
#endif
#ifndef MIME_GDI_MAX_SLOTS
#define MIME_GDI_MAX_SLOTS 1024u
#endif

extern void mime_wl_get_gdi_region(void **base, size_t *size);

/*
 * a surface for each window of the guest that presents, stacked above the window's zero-copy GDI surface in the
 * guest's paint order. while the window shrinks faster than a swapchain can resize, its viewport is cut at the window
 * edge until the next frame lands.
 */
typedef struct VkLayer {
    bool used;
    uint32_t source; /* the guest window it presents for. */
    uint32_t order;  /* place in the paint order of the window's tree, the front ones last. */
    struct wl_surface *surface;
    struct wl_subsurface *subsurface; /* none while nothing of it shows. */
    uint32_t users; /* presenters attached to it. one that goes may be detached after its successor attached. */
    struct wp_viewport *viewport;
    MimeRect place; /* where the subsurface is, in surface coordinates. */
    uint32_t frames;
    /* under the window's lock: viewport state for cutting the layer at the window edge while resizing. */
    int32_t next_at[2], next_size[2], next_pixels[2]; /* of the frame that was sized last, in surface coordinates and in pixels. */
    uint32_t next_buf[2], next_src[2];                /* optional DMA-BUF pixel dimensions & source crop (0 = legacy). */
    int32_t have_at[2], have_size[2], have_pixels[2]; /* of the frame the display has. */
    uint32_t have_buf[2], have_src[2];                /* DMA-BUF dimensions & source crop of the frame the display has. */
    int32_t cut_size[2];   /* what the frame the display has is cut to, 0 while it shows whole. */
} VkLayer;

typedef struct UiWindow {
    uint32_t id;
    bool used;
    MimeWlWindow *window;
    MimeWinConfig config;
    bool configured;
    bool shown;
    bool popup;          /* created as a popup of its owner. */
    struct wl_subsurface *panel; /* and as a subsurface of it, which the compositor stacks with the owner. */
    uint32_t owner;
    bool fullscreen;
    bool vk;       /* a Vulkan presenter shows the client area. */
    VkLayer vk_layers[MAX_VK_LAYERS];
    bool state_pending;
    uint32_t state_request;
    int state_command;
    uint32_t display;      /* the display last reported to the guest. */
    bool maximized;        /* the compositor has the window maximized. */
    bool says_maximized;   /* the compositor calls it maximized whatever its state, see set_maximized. */
    uint64_t shown_ms;     /* when the host window was last shown. */
    bool bogus_size;       /* the compositor gave a size no display could show, which is not acted on. */
    int geometry_w, geometry_h; /* the window geometry last given to the compositor, in surface coordinates. */
    int want_w, want_h;    /* the last size asked of the compositor, in surface coordinates. */
    uint64_t want_ms;      /* time of the last size request. */
    uint64_t fullscreen_ms; /* when the guest last asked for or left fullscreen. */
    uint64_t interactive_until; /* the compositor sizes the window under the pointer, as long as sizes come. */
    bool self_sized; /* its program sizes it under the pointer with no sizing frame, so the compositor may too. */
    bool size_recheck;     /* check the size after the guest request has had time to complete. */
    double popup_scale;    /* a popup is shown at the scale of its owner. */
    char want_app_id[200]; /* requested application id and the id currently on the toplevel. */
    char set_app_id[200];
    double wheel_x, wheel_y;
    double motion_x, motion_y; /* fractions of guest pixels moved, kept for the next motion. */

    pthread_mutex_t lock;
    /* zero-copy SLOT_GDI surface metadata (fast path: scanned out directly via Wayland wl_shm_pool). */
    bool gdi_valid;
    bool gdi_opaque;
    bool gdi_attached;
    bool gdi_full_damage;
    uint32_t gdi_offset, gdi_stride, gdi_slot;
    volatile uint32_t *gdi_busy;
    /* fallback copy buffer used only when a guest surface lies outside SLOT_GDI. */
    uint8_t *pixels;
    size_t pixels_room;
    bool content_due;   /* the guest took a size while a border is dragged, its pixels of that size are to come. */
    uint32_t drag_edge; /* the WMSZ_* edge the pointer drags, as the guest asked. */
    bool size_answered; /* the guest gave the window a size since it was last told one. */
    uint64_t commit_ms; /* when the window last drew a frame. */
    bool hold_timer;    /* a frame that waits for the guest is drawn without it once the wait is over. */
    bool drag_live;     /* the guest waits to be told that the drag of the border ended. */
    bool drag_seen;     /* the compositor said that it sizes the window. */
    uint64_t drag_ms;   /* when the drag was asked for. */
    uint32_t width, height;
    uint32_t pixel_width, pixel_height;
    int32_t logical_width, logical_height; /* the host window in surface coordinates. */
    MimeRect dirty;
    bool has_dirty;
    bool present_queued;
    MimeWinConfig pending_config;
    bool config_queued;
    MimeRect text_area; /* window-relative guest pixels from MIME_HC_IME_AREA. */
    int32_t text_cursor;
    bool has_text_area;
} UiWindow;

static UiWindow g_windows[MAX_WINDOWS];
/* guest processors take it, so the main thread never waits for the guest with it. */
static pthread_mutex_t g_windows_lock = PTHREAD_MUTEX_INITIALIZER;
static MimeUiInputSink g_sink;
static void *g_sink_ctx;
static bool g_video;          /* the compositor is there; without it the display is headless. */
static pthread_t g_main_thread;
static double g_scale = 1.0;  /* guest pixels per surface coordinate of the primary display, the system's. */
static MimeDisplayInfo g_display;
static void raise_window(UiWindow *w);
static bool g_says_maximized; /* the compositor calls every window maximized, see set_maximized. */

/* the displays of the host, the primary first, in the guest's virtual screen. */
typedef struct HostMonitor {
    uint32_t id;
    double scale;
    MimeRect logical; /* global Wayland coordinates, before the guest layout is applied. */
    MimeMonitor info;
} HostMonitor;

static HostMonitor g_monitors[MIME_MAX_MONITORS];
static uint32_t g_monitor_count;
static pthread_mutex_t g_monitor_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_cursor;
static bool g_stop;
static pthread_mutex_t g_stop_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_stop_cond = PTHREAD_COND_INITIALIZER;

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void emit(MimeInputEvent *ev)
{
    ev->time_ms = now_ms();
    if (g_sink)
        g_sink(g_sink_ctx, ev);
}

void mime_ui_emit(MimeInputEvent *ev)
{
    emit(ev);
}

bool mime_ui_has_video(void)
{
    return g_video;
}

/* runs fn on the main thread, at once when already there. */
static void on_main(void (*fn)(void *), void *arg)
{
    if (!g_video)
        return;
    if (pthread_equal(pthread_self(), g_main_thread)) {
        fn(arg);
        return;
    }
    mime_wl_post(fn, arg);
}

bool mime_ui_call_main(void (*fn)(void *), void *arg)
{
    if (!g_video)
        return false;
    on_main(fn, arg);
    return true;
}

static UiWindow *find_window(uint32_t id)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (g_windows[i].used && g_windows[i].id == id)
            return &g_windows[i];
    return nullptr;
}

static UiWindow *ui_of(const MimeWlWindow *window)
{
    return window ? find_window((uint32_t)(uintptr_t)mime_wl_window_user(window)) : nullptr;
}

static bool rect_empty(MimeRect r)
{
    return r.right <= r.left || r.bottom <= r.top;
}

/* visible rectangle relative to the guest window. */
static MimeRect visible_part(const MimeWinConfig *c)
{
    MimeRect v = c->visible;
    if (v.right <= v.left || v.bottom <= v.top)
        v = (MimeRect){0, 0, c->rect.right - c->rect.left, c->rect.bottom - c->rect.top};
    return v;
}

/* host window bounds: visible rectangle plus resize border. */
static MimeRect host_part(const MimeWinConfig *c)
{
    MimeRect v = visible_part(c), in = c->input;
    if (in.right <= in.left || in.bottom <= in.top)
        return v;
    return (MimeRect){MIME_MIN(v.left, in.left), MIME_MIN(v.top, in.top), MIME_MAX(v.right, in.right),
                      MIME_MAX(v.bottom, in.bottom)};
}

/*
 * maps guest window coordinates to surface coordinates with a scale and offset. ordinary windows use the display
 * scale. fullscreen windows preserve their aspect ratio and fill unused space with black, like a monitor
 * displaying a smaller mode.
 */
typedef struct Fit {
    double scale;
    double x, y;
} Fit;

/* guest pixels per surface coordinate, using the program's DPI. */
static double config_scale(const MimeWinConfig *c)
{
    return c->dpi ? c->dpi / 96.0 : g_scale;
}

/*
 * host pixels per surface pixel: a window that does not know the display's DPI draws at a lower one and is stretched,
 * as Windows' compositor does.
 */
static double surface_stretch(const MimeWinConfig *c)
{
    return c->surface_dpi && c->dpi && c->dpi > c->surface_dpi ? (double)c->dpi / c->surface_dpi : 1.0;
}

/*
 * a tiling compositor sizes a window below the smallest size its program accepts, which the guest refuses: the window
 * stays larger than its host window for good.
 */
static bool held_at_minimum(const UiWindow *w, double gw, double gh)
{
    const MimeWinConfig *c = &w->config;
    if (w->popup || (c->flags & MIME_WIN_MINIMIZED))
        return false;
    double scale = config_scale(c);
    bool larger = gw / scale > w->logical_width + 1 || gh / scale > w->logical_height + 1;
    bool smallest = (c->min_width > 0 && c->rect.right - c->rect.left <= c->min_width) ||
                    (c->min_height > 0 && c->rect.bottom - c->rect.top <= c->min_height);
    return larger && smallest;
}

static Fit window_fit(const UiWindow *w)
{
    Fit fit = {1.0 / config_scale(&w->config), 0, 0};
    if (w->popup && w->popup_scale > 0)
        fit.scale = w->popup_scale;
    if (w->popup || w->logical_width <= 0 || w->logical_height <= 0)
        return fit;
    MimeRect host = host_part(&w->config);
    double gw = host.right - host.left, gh = host.bottom - host.top;
    if (gw <= 0 || gh <= 0 || !(w->fullscreen || held_at_minimum(w, gw, gh)))
        return fit;
    fit.scale = fmin(w->logical_width / gw, w->logical_height / gh);
    fit.x = (w->logical_width - gw * fit.scale) / 2;
    fit.y = (w->logical_height - gh * fit.scale) / 2;
    return fit;
}

static bool point_outside(const UiWindow *w, float x, float y)
{
    return w->logical_width > 0 && (x < 0 || y < 0 || x >= (float)w->logical_width || y >= (float)w->logical_height);
}

/* converts host window coordinates to guest screen pixels. */
static void window_point_to_guest(UiWindow *w, float x, float y, int32_t *gx, int32_t *gy)
{
    MimeRect host = host_part(&w->config);
    Fit fit = window_fit(w);
    *gx = w->config.rect.left + host.left + (int32_t)lround((x - fit.x) / fit.scale);
    *gy = w->config.rect.top + host.top + (int32_t)lround((y - fit.y) / fit.scale);
}

/* last window that reported a text entry rectangle, for focus windows without one of their own. */
static uint32_t g_text_area_window;

static void apply_text_area_to(UiWindow *dst, const UiWindow *src)
{
    if (!dst || !dst->window || !src || !src->has_text_area)
        return;
    MimeRect host = host_part(&dst->config);
    Fit fit = window_fit(dst);
    int32_t dx = dst == src ? -host.left : src->config.rect.left - (dst->config.rect.left + host.left);
    int32_t dy = dst == src ? -host.top : src->config.rect.top - (dst->config.rect.top + host.top);
    MimeRect r = src->text_area;
    /* the caret is an offset from the left of the area. */
    int caret = (int)lround((src->text_cursor - r.left) * fit.scale);
    mime_wl_window_text_area(dst->window, (int)lround(fit.x + (r.left + dx) * fit.scale) + caret,
                             (int)lround(fit.y + (r.top + dy) * fit.scale), 1,
                             MIME_MAX(1, (int)lround((r.bottom - r.top) * fit.scale)));
}

static void apply_window_text_area(UiWindow *w)
{
    if (!w || !w->window)
        return;
    if (w->has_text_area) {
        apply_text_area_to(w, w);
        return;
    }
    UiWindow *src = g_text_area_window ? find_window(g_text_area_window) : nullptr;
    if (src && src->has_text_area)
        apply_text_area_to(w, src);
}

static void reapply_text_area(UiWindow *w)
{
    if (!w || !w->window)
        return;
    if (w->has_text_area) {
        apply_text_area_to(w, w);
        UiWindow *focus = ui_of(mime_wl_keyboard_focus());
        if (focus && focus->window && focus != w && !focus->has_text_area && g_text_area_window == w->id)
            apply_text_area_to(focus, w);
    } else if (w == ui_of(mime_wl_keyboard_focus())) {
        apply_window_text_area(w);
    }
}

/* the scale of a buffer the compositor shows as is: whole, since a drag icon has no fractional scale. */
int mime_ui_buffer_scale(void)
{
    return g_scale >= 1.5 ? (int)lround(g_scale) : 1;
}

void mime_ui_set_text_area(uint32_t id, MimeRect r, int32_t cursor)
{
    UiWindow *w = find_window(id);
    if (!w || !w->window)
        return;
    w->text_area = r;
    w->text_cursor = cursor;
    w->has_text_area = true;
    g_text_area_window = id;
    UiWindow *focus = ui_of(mime_wl_keyboard_focus());
    if (focus && focus->window && focus != w)
        apply_text_area_to(focus, w);
    apply_text_area_to(w, w);
}

void mime_ui_clear_composition(uint32_t id)
{
    mime_wl_text_reset();
}

uint32_t mime_ui_modifiers(void)
{
    /* the bits of MIME_WL_MOD_* are those of MIME_MOD_*. */
    return mime_wl_mods();
}

void *mime_ui_window_surface(uint32_t id)
{
    UiWindow *w = find_window(id);
    if (!w || !w->window)
        return nullptr;
    return mime_wl_window_surface(w->window);
}

bool mime_ui_surface_point(void *surface, double x, double y, uint32_t *window, int32_t *gx, int32_t *gy)
{
    for (int i = 0; i < MAX_WINDOWS; i++) {
        UiWindow *w = &g_windows[i];
        if (!w->used || !w->window || !w->shown)
            continue;
        void *main_surface = mime_wl_window_surface(w->window);
        double ox = 0, oy = 0;
        if (surface == main_surface) {
        } else {
            const VkLayer *layer = nullptr;
            for (int k = 0; k < MAX_VK_LAYERS; k++)
                if (w->vk_layers[k].used && surface == (void *)w->vk_layers[k].surface)
                    layer = &w->vk_layers[k];
            if (!layer)
                continue;
            ox = layer->place.left;
            oy = layer->place.top;
        }
        *window = w->id;
        window_point_to_guest(w, (float)(x + ox), (float)(y + oy), gx, gy);
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ display. */

typedef struct Box {
    int x, y, w, h;
} Box;

typedef struct Placed {
    uint32_t id;
    Box bounds, usable; /* in the compositor's coordinates. */
    double scale;
    int32_t width, height; /* guest pixels. */
    int32_t x, y;
    bool placed;
    float refresh;
    char name[32];
    bool hdr;
    MimeMonitorColor color;
    uint32_t width_mm, height_mm;
} Placed;

static int compare_position(const void *a, const void *b)
{
    const Placed *l = a, *r = b;
    if (l->bounds.x != r->bounds.x)
        return l->bounds.x < r->bounds.x ? -1 : 1;
    return l->bounds.y == r->bounds.y ? 0 : l->bounds.y < r->bounds.y ? -1 : 1;
}

/*
 * arranges displays in guest pixels. each logical size is multiplied by its scale. touching displays stay
 * adjacent, with offsets along their shared edge using the first display's scale. disconnected displays use
 * their own scale for placement.
 */
static void layout_monitors(Placed *d, uint32_t count)
{
    d[0].x = d[0].y = 0;
    d[0].placed = true;
    for (bool progress = true; progress;) {
        progress = false;
        for (uint32_t i = 1; i < count; i++) {
            if (d[i].placed)
                continue;
            for (uint32_t j = 0; j < count && !d[i].placed; j++) {
                const Placed *p = &d[j];
                if (!p->placed)
                    continue;
                Box *m = &d[i].bounds;
                const Box *r = &p->bounds;
                bool vertical = m->y < r->y + r->h && r->y < m->y + m->h;
                bool horizontal = m->x < r->x + r->w && r->x < m->x + m->w;
                if (m->x == r->x + r->w && vertical) {
                    d[i].x = p->x + p->width;
                    d[i].y = p->y + (int32_t)lround((m->y - r->y) * p->scale);
                } else if (m->x + m->w == r->x && vertical) {
                    d[i].x = p->x - d[i].width;
                    d[i].y = p->y + (int32_t)lround((m->y - r->y) * p->scale);
                } else if (m->y == r->y + r->h && horizontal) {
                    d[i].y = p->y + p->height;
                    d[i].x = p->x + (int32_t)lround((m->x - r->x) * p->scale);
                } else if (m->y + m->h == r->y && horizontal) {
                    d[i].y = p->y - d[i].height;
                    d[i].x = p->x + (int32_t)lround((m->x - r->x) * p->scale);
                } else {
                    continue;
                }
                d[i].placed = true;
                progress = true;
            }
        }
    }
    for (uint32_t i = 1; i < count; i++) {
        if (!d[i].placed) {
            d[i].x = (int32_t)lround(d[i].bounds.x * d[i].scale);
            d[i].y = (int32_t)lround(d[i].bounds.y * d[i].scale);
        }
    }
}

static void displays_changed(void *arg);

static void color_changed(void)
{
    on_main(displays_changed, nullptr);
}

static void display_color(struct wl_output *output, Placed *m)
{
    mime_color_output(mime_wl_display(), output, m->name, &m->hdr, &m->color);
}

static void update_display(void)
{
    MimeWlOutput outputs[MIME_MAX_MONITORS];
    uint32_t count = mime_wl_outputs(outputs, MIME_MAX_MONITORS);
    Placed d[MIME_MAX_MONITORS];
    for (uint32_t i = 0; i < count; i++) {
        const MimeWlOutput *o = &outputs[i];
        Placed *m = &d[i];
        memset(m, 0, sizeof(*m));
        m->id = o->id;
        int usable_w = o->work_width > 0 && o->work_width < o->width ? o->work_width : o->width;
        int usable_h = o->work_height > 0 && o->work_height < o->height ? o->work_height : o->height;
        m->bounds = (Box){o->x, o->y, o->width, o->height};
        m->usable = (Box){o->x, o->y, usable_w, usable_h};
        m->scale = o->scale;
        m->width = (int32_t)lround(m->bounds.w * m->scale);
        m->height = (int32_t)lround(m->bounds.h * m->scale);
        m->refresh = (float)o->refresh;
        m->width_mm = o->width_mm > 0 ? (uint32_t)o->width_mm : 0;
        m->height_mm = o->height_mm > 0 ? (uint32_t)o->height_mm : 0;
        strncpy(m->name, o->name, sizeof(m->name) - 1);
        display_color(o->output, m);
    }
    if (!count)
        return;
    /* the primary first, then left to right. */
    qsort(d + 1, count - 1, sizeof(Placed), compare_position);
    layout_monitors(d, count);

    HostMonitor monitors[MIME_MAX_MONITORS];
    memset(monitors, 0, sizeof(monitors));
    for (uint32_t i = 0; i < count; i++) {
        HostMonitor *h = &monitors[i];
        const Placed *m = &d[i];
        h->id = m->id;
        h->scale = m->scale;
        h->logical = (MimeRect){m->bounds.x, m->bounds.y, m->bounds.x + m->bounds.w, m->bounds.y + m->bounds.h};
        MimeMonitor *o = &h->info;
        o->flags = i == 0 ? MIME_MONITOR_PRIMARY : 0;
        if (m->hdr)
            o->flags |= MIME_MONITOR_HDR;
        o->color = m->color;
        o->dpi = (uint32_t)lround(96.0 * m->scale);
        o->refresh_hz = m->refresh > 0 ? (uint32_t)lround(m->refresh) : 60;
        o->width_mm = m->width_mm;
        o->height_mm = m->height_mm;
        o->rect = (MimeRect){m->x, m->y, m->x + m->width, m->y + m->height};
        o->work = (MimeRect){m->x + (int32_t)lround((m->usable.x - m->bounds.x) * m->scale),
                             m->y + (int32_t)lround((m->usable.y - m->bounds.y) * m->scale),
                             m->x + (int32_t)lround((m->usable.x + m->usable.w - m->bounds.x) * m->scale),
                             m->y + (int32_t)lround((m->usable.y + m->usable.h - m->bounds.y) * m->scale)};
        mime_utf8_to_utf16(o->name, 31, m->name);
    }
    pthread_mutex_lock(&g_monitor_lock);
    memcpy(g_monitors, monitors, sizeof(monitors));
    g_monitor_count = count;
    pthread_mutex_unlock(&g_monitor_lock);

    const MimeMonitor *p = &monitors[0].info;
    g_scale = monitors[0].scale;
    g_display.width = (uint32_t)(p->rect.right - p->rect.left);
    g_display.height = (uint32_t)(p->rect.bottom - p->rect.top);
    g_display.work_x = (uint32_t)(p->work.left - p->rect.left);
    g_display.work_y = (uint32_t)(p->work.top - p->rect.top);
    g_display.work_width = (uint32_t)(p->work.right - p->work.left);
    g_display.work_height = (uint32_t)(p->work.bottom - p->work.top);
    g_display.dpi = p->dpi;
    g_display.refresh_hz = p->refresh_hz;
    g_display.flags = MIME_DISPLAY_STRETCH | (mime_wl_can_minimize() ? 0 : MIME_DISPLAY_NO_MINIMIZE);
}

bool mime_ui_desktop_point(int32_t x, int32_t y, int32_t *gx, int32_t *gy)
{
    bool found = false;
    pthread_mutex_lock(&g_monitor_lock);
    for (uint32_t i = 0; i < g_monitor_count; ++i) {
        const HostMonitor *m = &g_monitors[i];
        const MimeRect *r = &m->logical;
        if (x >= r->left && x < r->right && y >= r->top && y < r->bottom) {
            *gx = m->info.rect.left + (int32_t)lround((x - r->left) * m->scale);
            *gy = m->info.rect.top + (int32_t)lround((y - r->top) * m->scale);
            found = true;
            break;
        }
    }
    pthread_mutex_unlock(&g_monitor_lock);
    return found;
}

void mime_ui_get_display(MimeDisplayInfo *info)
{
    if (!g_display.width) {
        g_display = (MimeDisplayInfo){.width = 1920, .height = 1080, .work_width = 1920, .work_height = 1032,
                                      .dpi = 96, .refresh_hz = 60};
        if (g_video)
            update_display();
    }
    *info = g_display;
    info->flags |= MIME_DISPLAY_STRETCH;
    if (g_video && !mime_wl_can_minimize())
        info->flags |= MIME_DISPLAY_NO_MINIMIZE;
}

uint32_t mime_ui_get_monitors(MimeMonitor *monitors, uint32_t capacity)
{
    MimeDisplayInfo ignored;
    mime_ui_get_display(&ignored);
    pthread_mutex_lock(&g_monitor_lock);
    uint32_t count = g_monitor_count;
    for (uint32_t i = 0; i < count && i < capacity; i++)
        monitors[i] = g_monitors[i].info;
    if (!count && capacity) {
        /* no video: the one display the boot information describes. */
        memset(monitors, 0, sizeof(*monitors));
        monitors->flags = MIME_MONITOR_PRIMARY;
        monitors->dpi = g_display.dpi;
        monitors->refresh_hz = g_display.refresh_hz;
        monitors->rect = (MimeRect){0, 0, (int32_t)g_display.width, (int32_t)g_display.height};
        monitors->work = (MimeRect){(int32_t)g_display.work_x, (int32_t)g_display.work_y,
                                    (int32_t)(g_display.work_x + g_display.work_width),
                                    (int32_t)(g_display.work_y + g_display.work_height)};
        count = 1;
    }
    pthread_mutex_unlock(&g_monitor_lock);
    return count < capacity ? count : capacity;
}

/* returns the display with the largest overlap. */
static uint32_t display_of_rect(const MimeRect *r)
{
    uint32_t best = 0;
    int64_t best_area = -1;
    pthread_mutex_lock(&g_monitor_lock);
    for (uint32_t i = 0; i < g_monitor_count; i++) {
        const MimeRect *m = &g_monitors[i].info.rect;
        int64_t w = (int64_t)MIME_MIN(r->right, m->right) - MIME_MAX(r->left, m->left);
        int64_t h = (int64_t)MIME_MIN(r->bottom, m->bottom) - MIME_MAX(r->top, m->top);
        int64_t area = w > 0 && h > 0 ? w * h : 0;
        if (area > best_area) {
            best_area = area;
            best = g_monitors[i].id;
        }
    }
    pthread_mutex_unlock(&g_monitor_lock);
    return best;
}

/* returns -1 when the display is absent from the guest list. */
static int monitor_index(uint32_t id)
{
    int index = -1;
    pthread_mutex_lock(&g_monitor_lock);
    for (uint32_t i = 0; i < g_monitor_count; i++)
        if (g_monitors[i].id == id)
            index = (int)i;
    pthread_mutex_unlock(&g_monitor_lock);
    return index;
}

/* ------------------------------------------------------------------ keyboard. */

typedef struct KeyMap {
    uint8_t vk;
    uint16_t scan; /* set 1, 0x100 marks extended keys. */
} KeyMap;

/* by the key code of linux/input-event-codes.h. */
#define KEY_CODES 256
static const KeyMap g_keymap[KEY_CODES] = {
    [KEY_A] = {'A', 0x1E}, [KEY_B] = {'B', 0x30}, [KEY_C] = {'C', 0x2E},
    [KEY_D] = {'D', 0x20}, [KEY_E] = {'E', 0x12}, [KEY_F] = {'F', 0x21},
    [KEY_G] = {'G', 0x22}, [KEY_H] = {'H', 0x23}, [KEY_I] = {'I', 0x17},
    [KEY_J] = {'J', 0x24}, [KEY_K] = {'K', 0x25}, [KEY_L] = {'L', 0x26},
    [KEY_M] = {'M', 0x32}, [KEY_N] = {'N', 0x31}, [KEY_O] = {'O', 0x18},
    [KEY_P] = {'P', 0x19}, [KEY_Q] = {'Q', 0x10}, [KEY_R] = {'R', 0x13},
    [KEY_S] = {'S', 0x1F}, [KEY_T] = {'T', 0x14}, [KEY_U] = {'U', 0x16},
    [KEY_V] = {'V', 0x2F}, [KEY_W] = {'W', 0x11}, [KEY_X] = {'X', 0x2D},
    [KEY_Y] = {'Y', 0x15}, [KEY_Z] = {'Z', 0x2C},
    [KEY_1] = {'1', 0x02}, [KEY_2] = {'2', 0x03}, [KEY_3] = {'3', 0x04},
    [KEY_4] = {'4', 0x05}, [KEY_5] = {'5', 0x06}, [KEY_6] = {'6', 0x07},
    [KEY_7] = {'7', 0x08}, [KEY_8] = {'8', 0x09}, [KEY_9] = {'9', 0x0A},
    [KEY_0] = {'0', 0x0B},
    [KEY_ENTER] = {0x0D, 0x1C}, [KEY_ESC] = {0x1B, 0x01},
    [KEY_BACKSPACE] = {0x08, 0x0E}, [KEY_TAB] = {0x09, 0x0F},
    [KEY_SPACE] = {0x20, 0x39}, [KEY_MINUS] = {0xBD, 0x0C},
    [KEY_EQUAL] = {0xBB, 0x0D}, [KEY_LEFTBRACE] = {0xDB, 0x1A},
    [KEY_RIGHTBRACE] = {0xDD, 0x1B}, [KEY_BACKSLASH] = {0xDC, 0x2B},
    [KEY_SEMICOLON] = {0xBA, 0x27},
    [KEY_APOSTROPHE] = {0xDE, 0x28}, [KEY_GRAVE] = {0xC0, 0x29},
    [KEY_COMMA] = {0xBC, 0x33}, [KEY_DOT] = {0xBE, 0x34},
    [KEY_SLASH] = {0xBF, 0x35}, [KEY_CAPSLOCK] = {0x14, 0x3A},
    [KEY_F1] = {0x70, 0x3B}, [KEY_F2] = {0x71, 0x3C}, [KEY_F3] = {0x72, 0x3D},
    [KEY_F4] = {0x73, 0x3E}, [KEY_F5] = {0x74, 0x3F}, [KEY_F6] = {0x75, 0x40},
    [KEY_F7] = {0x76, 0x41}, [KEY_F8] = {0x77, 0x42}, [KEY_F9] = {0x78, 0x43},
    [KEY_F10] = {0x79, 0x44}, [KEY_F11] = {0x7A, 0x57}, [KEY_F12] = {0x7B, 0x58},
    [KEY_F13] = {0x7C, 0x64}, [KEY_F14] = {0x7D, 0x65}, [KEY_F15] = {0x7E, 0x66},
    [KEY_F16] = {0x7F, 0x67}, [KEY_F17] = {0x80, 0x68}, [KEY_F18] = {0x81, 0x69},
    [KEY_F19] = {0x82, 0x6A}, [KEY_F20] = {0x83, 0x6B}, [KEY_F21] = {0x84, 0x6C},
    [KEY_F22] = {0x85, 0x6D}, [KEY_F23] = {0x86, 0x6E}, [KEY_F24] = {0x87, 0x76},
    [KEY_SYSRQ] = {0x2C, 0x137}, [KEY_SCROLLLOCK] = {0x91, 0x46},
    [KEY_PAUSE] = {0x13, 0x45}, [KEY_INSERT] = {0x2D, 0x152},
    [KEY_HOME] = {0x24, 0x147}, [KEY_PAGEUP] = {0x21, 0x149},
    [KEY_DELETE] = {0x2E, 0x153}, [KEY_END] = {0x23, 0x14F},
    [KEY_PAGEDOWN] = {0x22, 0x151}, [KEY_RIGHT] = {0x27, 0x14D},
    [KEY_LEFT] = {0x25, 0x14B}, [KEY_DOWN] = {0x28, 0x150}, [KEY_UP] = {0x26, 0x148},
    [KEY_NUMLOCK] = {0x90, 0x145}, [KEY_KPSLASH] = {0x6F, 0x135},
    [KEY_KPASTERISK] = {0x6A, 0x37}, [KEY_KPMINUS] = {0x6D, 0x4A},
    [KEY_KPPLUS] = {0x6B, 0x4E}, [KEY_KPENTER] = {0x0D, 0x11C},
    [KEY_KP1] = {0x61, 0x4F}, [KEY_KP2] = {0x62, 0x50}, [KEY_KP3] = {0x63, 0x51},
    [KEY_KP4] = {0x64, 0x4B}, [KEY_KP5] = {0x65, 0x4C}, [KEY_KP6] = {0x66, 0x4D},
    [KEY_KP7] = {0x67, 0x47}, [KEY_KP8] = {0x68, 0x48}, [KEY_KP9] = {0x69, 0x49},
    [KEY_KP0] = {0x60, 0x52}, [KEY_KPDOT] = {0x6E, 0x53},
    [KEY_102ND] = {0xE2, 0x56}, [KEY_COMPOSE] = {0x5D, 0x15D},
    [KEY_LEFTCTRL] = {0xA2, 0x1D}, [KEY_LEFTSHIFT] = {0xA0, 0x2A}, [KEY_LEFTALT] = {0xA4, 0x38},
    [KEY_LEFTMETA] = {0x5B, 0x15B}, [KEY_RIGHTCTRL] = {0xA3, 0x11D}, [KEY_RIGHTSHIFT] = {0xA1, 0x36},
    [KEY_RIGHTALT] = {0xA5, 0x138}, [KEY_RIGHTMETA] = {0x5C, 0x15C},
};

/*
 * virtual keys windows' layouts give keys that are not letters or digits, by scan code, where they differ from the US
 * positions: kbdfr for AZERTY, kbdgr for QWERTZ and kbduk.
 */
typedef struct LayoutKey {
    uint8_t scan, vk;
} LayoutKey;

static const LayoutKey g_azerty[] = {
    {0x29, 0xDE}, {0x0C, 0xDB}, {0x0D, 0xBB}, {0x1A, 0xDD}, {0x1B, 0xBA}, {0x28, 0xC0},
    {0x2B, 0xDC}, {0x32, 0xBC}, {0x33, 0xBE}, {0x34, 0xBF}, {0x35, 0xDF}, {0x56, 0xE2},
};
static const LayoutKey g_qwertz[] = {
    {0x0C, 0xDB}, {0x0D, 0xDD}, {0x1A, 0xBA}, {0x1B, 0xBB}, {0x27, 0xC0},
    {0x28, 0xDE}, {0x29, 0xDC}, {0x2B, 0xBF}, {0x35, 0xBD}, {0x56, 0xE2},
};
static const LayoutKey g_uk[] = {{0x28, 0xC0}, {0x29, 0xDF}, {0x2B, 0xDE}, {0x56, 0xDC}};

static MimeKeyboardLayout g_layout;
static bool g_layout_known;

/* the character a key types at a level of the layout, 0 for none. */
static uint16_t layout_char(uint32_t code, int level)
{
    uint32_t c = mime_wl_key_char(code, level);
    return c < 0x20 || c == 0x7F || c > 0xFFFF ? 0 : (uint16_t)c;
}

static bool lower_letter(uint16_t c)
{
    return c >= 'a' && c <= 'z';
}

/* reads the layout of the host from the compositor's keymap, and tells the guest when it changed. */
static void update_layout(void)
{
    MimeKeyboardLayout l = {};
    l.language = 0x0409;
    uint32_t by_scan[MIME_KEYBOARD_KEYS] = {};
    for (uint32_t code = 0; code < KEY_CODES; code++) {
        const KeyMap *k = &g_keymap[code];
        if (!k->vk || k->scan >= MIME_KEYBOARD_KEYS || by_scan[k->scan])
            continue;
        by_scan[k->scan] = code;
        l.vk[k->scan] = k->vk;
        l.chars[k->scan][0] = layout_char(code, 0);
        l.chars[k->scan][1] = layout_char(code, 1);
        l.chars[k->scan][2] = layout_char(code, 2);
        if (l.chars[k->scan][2] == l.chars[k->scan][0])
            l.chars[k->scan][2] = 0;
    }
    if (!by_scan[0x10] || !l.chars[0x10][0])
        return;
    const LayoutKey *keys = nullptr;
    size_t count = 0;
    uint16_t (*c)[3] = l.chars;
    if (c[0x10][0] == 'a' && c[0x11][0] == 'z') {
        keys = g_azerty;
        count = MIME_ARRAY_COUNT(g_azerty);
        l.language = c[0x28][0] == 0xF9 ? 0x040C : 0x080C;
    } else if (c[0x15][0] == 'z' && c[0x2C][0] == 'y') {
        keys = g_qwertz;
        count = MIME_ARRAY_COUNT(g_qwertz);
        l.language = 0x0407;
    } else if (c[0x2B][0] == '#' && c[0x03][1] == '"') {
        keys = g_uk;
        count = MIME_ARRAY_COUNT(g_uk);
        l.language = 0x0809;
    }
    for (size_t i = 0; i < count; i++)
        l.vk[keys[i].scan] = keys[i].vk;
    /* a letter key is the virtual key of its letter wherever the layout puts it, like windows layouts. */
    for (int scan = 0; scan < MIME_KEYBOARD_KEYS; scan++) {
        uint16_t ch = c[scan][0];
        if (lower_letter(ch))
            l.vk[scan] = (uint8_t)(ch - 32);
        else if (l.vk[scan] >= 'A' && l.vk[scan] <= 'Z')
            l.vk[scan] = ch == ',' ? 0xBC : ch == '.' ? 0xBE : ch == '-' ? 0xBD : ch == '=' || ch == '+' ? 0xBB : 0xDF;
    }
    if (g_layout_known && !memcmp(&l, &g_layout, sizeof(l)))
        return;
    g_layout = l;
    g_layout_known = true;
    MimeInputEvent ev = {.type = MIME_INPUT_KEYMAP};
    emit(&ev);
}

/* plasma keeps the count for its programs in kdeglobals, three when it is not written. gnome has none. */
uint32_t mime_ui_wheel_lines(void)
{
    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    if (!desktop || !strstr(desktop, "KDE"))
        return 0;
    char path[1024];
    const char *config = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    if (config && *config)
        snprintf(path, sizeof(path), "%s/kdeglobals", config);
    else
        snprintf(path, sizeof(path), "%s/.config/kdeglobals", home ? home : "");
    FILE *f = fopen(path, "r");
    if (!f)
        return 3;
    char line[512];
    bool group = false;
    long lines = 3;
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '[')
            group = !strncmp(line, "[KDE]", 5);
        else if (group && !strncmp(line, "WheelScrollLines=", 17))
            lines = strtol(line + 17, nullptr, 10);
    }
    fclose(f);
    return lines >= 1 && lines <= 100 ? (uint32_t)lines : 3;
}

bool mime_ui_get_keyboard(MimeKeyboardLayout *out)
{
    if (!g_layout_known)
        return false;
    *out = g_layout;
    return true;
}

/* pending Alt character, discarded if the next event supplies typed text. */
static MimeInputEvent g_alt_char;
static bool g_alt_char_pending;

static void alt_char_flush(void)
{
    if (g_alt_char_pending) {
        g_alt_char_pending = false;
        emit(&g_alt_char);
    }
}

static void emit_key(UiWindow *w, uint32_t key, bool down, bool repeat)
{
    if (key >= KEY_CODES || !g_keymap[key].vk)
        return;
    const KeyMap *k = &g_keymap[key];
    uint32_t mods = mime_wl_mods();
    MimeInputEvent ev = {};
    ev.type = down ? MIME_INPUT_KEY_DOWN : MIME_INPUT_KEY_UP;
    ev.window_id = w->id;
    ev.vk = k->vk;
    /* letter keys take the virtual key of the letter they type in the host layout, like windows layouts do. */
    if (g_layout_known && k->scan < MIME_KEYBOARD_KEYS)
        ev.vk = g_layout.vk[k->scan];
    ev.scancode = k->scan;
    ev.modifiers = mods;
    if (repeat)
        ev.flags = 2;
    emit(&ev);
    /*
     * no text is typed while Alt is held. Windows uses WM_SYSCHAR for Alt+Space and Alt+letter menus. a layout may
     * have its third level on Alt, so the character waits until the next event tells whether text follows.
     */
    if (down && (mods & MIME_MOD_ALT) && !(mods & (MIME_MOD_CONTROL | MIME_MOD_WIN))) {
        uint32_t code = mime_wl_key_char(key, mods & MIME_MOD_SHIFT ? 1 : 0);
        if (code >= 0x20 && code < 0x7F) {
            alt_char_flush();
            g_alt_char = (MimeInputEvent){.type = MIME_INPUT_CHAR, .window_id = w->id, .ch = code,
                                          .modifiers = ev.modifiers, .scancode = ev.scancode};
            g_alt_char_pending = true;
        }
    }
}

static void emit_text(UiWindow *w, const char *text)
{
    uint16_t buf[64];
    size_t n = mime_utf8_to_utf16(buf, MIME_ARRAY_COUNT(buf), text);
    for (size_t i = 0; i < n; i++) {
        MimeInputEvent ev = {};
        ev.type = MIME_INPUT_CHAR;
        ev.window_id = w->id;
        ev.ch = buf[i];
        emit(&ev);
    }
}

/* ------------------------------------------------------------------ mouse. */

static void emit_mouse(UiWindow *w, double x, double y, uint32_t type, uint32_t button)
{
    MimeInputEvent ev = {};
    ev.type = type;
    ev.window_id = w->id;
    window_point_to_guest(w, (float)x, (float)y, &ev.x, &ev.y);
    ev.button = button;
    ev.modifiers = mime_wl_mods();
    if (w->window && mime_wl_pointer_locked(w->window))
        ev.flags |= 4;
    if (point_outside(w, (float)x, (float)y))
        ev.flags |= 8;
    emit(&ev);
}

static bool g_pointer_known;
static int32_t g_pointer_x, g_pointer_y;

/* motion in guest pixels; locked, the device's own counts, as raw input reports them. */
static void emit_motion(UiWindow *w, double x, double y, double dx, double dy)
{
    MimeInputEvent ev = {};
    ev.type = MIME_INPUT_MOUSE_MOVE;
    ev.window_id = w->id;
    ev.modifiers = mime_wl_mods();
    double scale = 1.0;
    if (w->window && mime_wl_pointer_locked(w->window))
        ev.flags |= 4;
    else {
        window_point_to_guest(w, (float)x, (float)y, &ev.x, &ev.y);
        scale = window_fit(w).scale;
        if (point_outside(w, (float)x, (float)y))
            ev.flags |= 8;
    }
    w->motion_x += dx / scale;
    w->motion_y += dy / scale;
    ev.dx = (int32_t)w->motion_x;
    ev.dy = (int32_t)w->motion_y;
    w->motion_x -= ev.dx;
    w->motion_y -= ev.dy;
    if ((ev.flags & 4) && !ev.dx && !ev.dy)
        return;
    /* a window that appears under a pointer at rest reports it again, which is no move, as Windows posts none. */
    if (!(ev.flags & 4)) {
        if (g_pointer_known && ev.x == g_pointer_x && ev.y == g_pointer_y)
            return;
        g_pointer_known = true;
        g_pointer_x = ev.x;
        g_pointer_y = ev.y;
    }
    emit(&ev);
}

static uint32_t mouse_button(uint32_t button)
{
    switch (button) {
    case BTN_LEFT: return MIME_MOUSE_LEFT;
    case BTN_RIGHT: return MIME_MOUSE_RIGHT;
    case BTN_MIDDLE: return MIME_MOUSE_MIDDLE;
    case BTN_SIDE: return MIME_MOUSE_X1;
    case BTN_EXTRA: return MIME_MOUSE_X2;
    default: return 0;
    }
}

/* in notches, up and right positive. */
static void emit_wheel(UiWindow *w, double x, double y, double wheel_x, double wheel_y)
{
    MimeInputEvent ev = {};
    ev.type = MIME_INPUT_MOUSE_WHEEL;
    ev.window_id = w->id;
    window_point_to_guest(w, (float)x, (float)y, &ev.x, &ev.y);
    ev.modifiers = mime_wl_mods();
    /* fractions of a notch from smooth scrolling add up to whole wheel deltas of 120 per notch. */
    w->wheel_y += wheel_y * 120.0;
    w->wheel_x += wheel_x * 120.0;
    int32_t dy = (int32_t)w->wheel_y, dx = (int32_t)w->wheel_x;
    w->wheel_y -= dy;
    w->wheel_x -= dx;
    if (dy) {
        ev.wheel = dy;
        emit(&ev);
    }
    if (dx) {
        ev.wheel = dx;
        ev.flags = 1;
        emit(&ev);
    }
}

/* ------------------------------------------------------------------ windows. */

/*
 * a size past twice the largest display, or past 16384, is none a window should have. kwin gave such sizes, 100000
 * pixels more than the window, while the window geometry was left to the extent of the surfaces, see set_geometry.
 * a buffer of that size is tens of gigabytes, and the host runs out within a second.
 */
static int sane_limit(void)
{
    MimeWlOutput outputs[MIME_MAX_MONITORS];
    uint32_t count = mime_wl_outputs(outputs, MIME_MAX_MONITORS);
    int largest = 0;
    for (uint32_t i = 0; i < count; i++)
        largest = MIME_MAX(largest, (int)lround(MIME_MAX(outputs[i].width, outputs[i].height) * outputs[i].scale));
    return MIME_MIN(MIME_MAX(largest * 2, 4096), 16384);
}

static bool sane_size(int width, int height)
{
    int limit = sane_limit();
    return width <= limit && height <= limit;
}

/*
 * a host window tells the compositor its own rectangle. without it the window is the extent of the surface and its
 * subsurfaces, and a layer that reaches past the window would make the compositor configure it larger. it lands with
 * the next commit.
 */
static void set_geometry(UiWindow *w)
{
    if (!w->window)
        return;
    int width = 0, height = 0;
    mime_wl_window_get_size(w->window, &width, &height);
    if (width <= 0 || height <= 0 || !sane_size(width, height) || (width == w->geometry_w && height == w->geometry_h))
        return;
    w->geometry_w = width;
    w->geometry_h = height;
    mime_wl_window_geometry(w->window, width, height);
}

static void update_pixel_size(UiWindow *w)
{
    int width = 0, height = 0, logical_width = 0, logical_height = 0;
    if (w->window) {
        mime_wl_window_get_pixels(w->window, &width, &height);
        mime_wl_window_get_size(w->window, &logical_width, &logical_height);
    }
    bool bogus = !sane_size(width, height);
    w->bogus_size = bogus;
    if (bogus)
        return;
    set_geometry(w);
    pthread_mutex_lock(&w->lock);
    w->pixel_width = (uint32_t)MIME_MAX(width, 0);
    w->pixel_height = (uint32_t)MIME_MAX(height, 0);
    w->logical_width = logical_width;
    w->logical_height = logical_height;
    pthread_mutex_unlock(&w->lock);
}

/* shows the host window, which is a new one to the compositor each time. */
static void show_host(UiWindow *w)
{
    mime_wl_window_show(w->window);
    w->geometry_w = w->geometry_h = 0;
    set_geometry(w);
}

static void destroy_layers(UiWindow *w);

static bool has_open_popup(const UiWindow *w)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (g_windows[i].used && g_windows[i].popup && g_windows[i].window && g_windows[i].shown &&
            g_windows[i].owner == w->id)
            return true;
    return false;
}

/* releases an unattached SLOT_GDI busy claim so the guest allocator can reclaim the slot; call with w->lock held. */
static void release_unattached_gdi(UiWindow *w)
{
    if (w->gdi_valid && !w->gdi_attached && w->gdi_busy) {
        __atomic_store_n(w->gdi_busy, 0u, __ATOMIC_RELEASE);
        w->gdi_attached = true;
    }
}

static void clear_layers(UiWindow *w);

static void destroy_host_window(UiWindow *w)
{
    bool had_vk = w->vk;
    if (had_vk) {
        mime_vk_window_lost(w->id);
        destroy_layers(w);
        w->vk = false;
        mime_gpu_teardown_enter();
    }
    MimeWlWindow *window = w->window;
    w->window = nullptr;
    if (w->panel) {
        wl_subsurface_destroy(w->panel);
        w->panel = nullptr;
    }
    if (window)
        mime_wl_window_destroy(window);
    mime_gpu_teardown_leave();
    pthread_mutex_lock(&w->lock);
    release_unattached_gdi(w);
    pthread_mutex_unlock(&w->lock);
    w->display = 0;
}

/* where a popup goes in its owner's host window, which shows the owner through its fit. */
static void popup_place(const UiWindow *owner, const MimeWinConfig *cfg, int *x, int *y)
{
    MimeRect host = host_part(cfg), oh = host_part(&owner->config);
    Fit fit = window_fit(owner);
    *x = (int)lround(fit.x + (cfg->rect.left + host.left - owner->config.rect.left - oh.left) * fit.scale);
    *y = (int)lround(fit.y + (cfg->rect.top + host.top - owner->config.rect.top - oh.top) * fit.scale);
}

static UiWindow *popup_anchor(MimeWlWindow *focus, const UiWindow *w, const MimeRect *rect, bool inside)
{
    UiWindow *a = ui_of(focus);
    while (a && a->popup)
        a = a->owner ? find_window(a->owner) : nullptr;
    if (!a || a == w || !a->window || !a->shown || (a->config.flags & MIME_WIN_MINIMIZED))
        return nullptr;
    const MimeRect *r = &a->config.rect;
    if (inside && (rect->left >= r->right || rect->right <= r->left || rect->top >= r->bottom || rect->bottom <= r->top))
        return nullptr;
    return a;
}

/*
 * the window a popup hangs from, none for a window that is no popup. a wayland compositor places a window with no
 * parent where it likes, a tiling one in a tile, and a program whose windows are owned by a hidden one, or by none,
 * has its menus and tips land there. such a popup hangs from the window it is over, the one the pointer is in first.
 */
static UiWindow *popup_owner(const UiWindow *w, const MimeWinConfig *cfg)
{
    /*
     * a program that draws its own menus and lists has them in bare topmost windows it owns, with none of the tool
     * styles. a wayland compositor would place such a top level window itself, hyprland in the middle of the screen.
     */
    bool bare = cfg->owner_id && (cfg->flags & (MIME_WIN_BARE | MIME_WIN_FULLSCREEN)) == MIME_WIN_BARE;
    bool menu = bare && (cfg->flags & MIME_WIN_TOPMOST);
    if (!(cfg->flags & MIME_WIN_TOOL) && !bare)
        return nullptr;
    UiWindow *owner = cfg->owner_id ? find_window(cfg->owner_id) : nullptr;
    if (owner && owner->window && owner->shown)
        return owner;
    /*
     * a bare window that is not topmost is a panel its program lays on its owner, as the command line of AutoCAD. one
     * whose owner does not show is a window of its own, as the borderless main form of a VCL program.
     */
    if (!(cfg->flags & MIME_WIN_TOOL) && !menu)
        return nullptr;
    /* the one found first is kept. */
    UiWindow *kept = w->popup && w->window && w->owner ? find_window(w->owner) : nullptr;
    if (kept && kept->window && kept->shown)
        return kept;
    MimeWlWindow *mouse = mime_wl_pointer_focus(), *keys = mime_wl_keyboard_focus();
    UiWindow *a = popup_anchor(mouse, w, &cfg->rect, true);
    if (!a)
        a = popup_anchor(keys, w, &cfg->rect, true);
    if (!a)
        a = popup_anchor(mouse, w, &cfg->rect, false);
    if (!a)
        a = popup_anchor(keys, w, &cfg->rect, false);
    return a;
}

static struct wl_surface *host_surface(const UiWindow *w)
{
    return mime_wl_window_surface(w->window);
}

/*
 * a bare window that is not topmost is a panel its program lays on its owner, as the command line of AutoCAD. windows
 * keeps an owned window right over its owner in the order of the screen and under the windows over the owner
 * (ZOrderByOwner in win32kfull). a compositor has its popups over every window, and places a top level window itself:
 * a subsurface is the one surface that is placed by its program and stacked with its parent.
 */
static bool is_panel(const MimeWinConfig *cfg, const UiWindow *owner)
{
    if (!owner || owner->id != cfg->owner_id ||
        (cfg->flags & (MIME_WIN_BARE | MIME_WIN_FULLSCREEN | MIME_WIN_TOPMOST | MIME_WIN_TOOL | MIME_WIN_NOINPUT)) !=
            MIME_WIN_BARE)
        return false;
    return mime_wl_subcompositor() != nullptr;
}

static void place_panel(UiWindow *w, const UiWindow *owner, const MimeWinConfig *cfg)
{
    int x, y;
    popup_place(owner, cfg, &x, &y);
    wl_subsurface_set_position(w->panel, x, y);
    /* the position lands with the owner's next commit. */
    mime_wl_window_commit_state(owner->window);
}

/* menus and tooltips become owner-relative popups on Wayland; other windows become toplevels. */
static bool create_host_window(UiWindow *w, const MimeWinConfig *cfg, UiWindow *owner, bool panel)
{
    MimeRect host = host_part(cfg);
    double scale = config_scale(cfg);
    bool popup = owner != nullptr;
    w->popup_scale = popup ? window_fit(owner).scale : 0;
    double shown = popup ? w->popup_scale : 1.0 / scale;
    int width = MIME_MAX(1, (int)lround((host.right - host.left) * shown));
    int height = MIME_MAX(1, (int)lround((host.bottom - host.top) * shown));
    void *user = (void *)(uintptr_t)w->id;
    if (panel) {
        /* a surface with no role, drawn on and read for its mouse like any other. */
        w->window = mime_wl_window_create(MIME_WL_BARE, nullptr, 0, 0, width, height, user);
        struct wl_surface *surface = w->window ? host_surface(w) : nullptr, *under = host_surface(owner);
        if (surface && under)
            w->panel = wl_subcompositor_get_subsurface(mime_wl_subcompositor(), surface, under);
        if (w->window && !w->panel) {
            mime_wl_window_destroy(w->window);
            w->window = nullptr;
        }
        if (w->panel) {
            wl_subsurface_set_desync(w->panel);
            place_panel(w, owner, cfg);
        }
    } else if (popup) {
        int x, y;
        popup_place(owner, cfg, &x, &y);
        /* neither takes the keyboard: it stays with the window the compositor gave it to, and so does its text input. */
        w->window = mime_wl_window_create((cfg->flags & MIME_WIN_NOINPUT) ? MIME_WL_TOOLTIP : MIME_WL_POPUP, owner->window,
                                          x, y, width, height, user);
    } else {
        w->window = mime_wl_window_create(MIME_WL_TOPLEVEL, nullptr, 0, 0, width, height, user);
    }
    if (!w->window) {
        mime_warn("cannot create a host window");
        return false;
    }
    w->popup = popup;
    w->says_maximized = g_says_maximized && !popup;
    w->owner = popup ? owner->id : cfg->owner_id;
    update_pixel_size(w);
    UiWindow *parent = !popup && cfg->owner_id ? find_window(cfg->owner_id) : nullptr;
    if (parent && parent->window)
        mime_wl_window_parent(w->window, parent->window);
    return true;
}

/* the whole of the window's pixels is to be drawn again, with its lock. */
static void mark_dirty(UiWindow *w)
{
    pthread_mutex_lock(&w->lock);
    w->dirty = (MimeRect){0, 0, (int32_t)w->width, (int32_t)w->height};
    w->has_dirty = w->gdi_valid || w->pixels != nullptr;
    if (w->gdi_valid)
        w->gdi_full_damage = true;
    pthread_mutex_unlock(&w->lock);
}

static void cut_layers(UiWindow *w);

/*
 * whether the pixels of the guest are of the size the guest told for the window, with the window's lock. the pixels
 * come from the processor that painted them and the size through the main thread, one a moment before the other.
 */
static bool pixels_fit(const UiWindow *w)
{
    const MimeWinConfig *c = &w->config;
    double stretch = surface_stretch(c);
    return (w->gdi_valid || w->pixels) &&
           labs(lround((c->rect.right - c->rect.left) / stretch) - (long)w->width) <= 1 &&
           labs(lround((c->rect.bottom - c->rect.top) / stretch) - (long)w->height) <= 1;
}

/* whether the guest window has the size the host window is drawn at. */
static bool host_fit(const UiWindow *w)
{
    const MimeWinConfig *c = &w->config;
    MimeRect host = host_part(c);
    double shown = 1.0 / config_scale(c);
    double gw = host.right - host.left, gh = host.bottom - host.top;
    return held_at_minimum(w, gw, gh) || (labs(lround(gw * shown) - (long)w->logical_width) <= 1 &&
                                         labs(lround(gh * shown) - (long)w->logical_height) <= 1);
}

static void draw(UiWindow *w);

static void hold_main(void *arg)
{
    pthread_mutex_lock(&g_windows_lock);
    UiWindow *w = find_window((uint32_t)(uintptr_t)arg);
    pthread_mutex_unlock(&g_windows_lock);
    if (!w)
        return;
    w->hold_timer = false;
    if (w->shown)
        draw(w);
}

/* how long a frame waits for the guest to have drawn itself at the size of a border that is dragged. */
#define HOLD_MS 100

/* submits the guest window surface directly from SLOT_GDI (zero-copy) or via the fallback copy buffer. */
static void draw(UiWindow *w)
{
    if (!w->window || w->bogus_size)
        return;
    /* the size may be newer than the one the window was last told of: its rectangle goes with the buffer of that size. */
    update_pixel_size(w);
    if (w->bogus_size)
        return;
    MimeWlFrame frame;
    pthread_mutex_lock(&w->lock);
    bool drawn = w->gdi_valid || w->pixels != nullptr;
    bool fallback = !w->gdi_valid && w->pixels != nullptr;
    /*
     * while a border is dragged a frame of a new size waits for the guest to have taken that size and drawn itself
     * at it, as windows holds the frame of a window between GreWindowResizeStarted and GreWindowResizeComplete of
     * each step of its drag loop (xxxDrawDragRectEx), and for no longer than a timer: a guest that does not answer,
     * or answers with another size, is shown as it is.
     */
    bool torn = drawn && mime_wl_window_resizing(w->window) &&
                (!pixels_fit(w) || (!w->size_answered && !host_fit(w))) && now_ms() - w->commit_ms < HOLD_MS;
    if (torn)
        w->present_queued = false;
    pthread_mutex_unlock(&w->lock);
    if (torn) {
        if (!w->hold_timer) {
            w->hold_timer = true;
            mime_wl_timer(HOLD_MS, hold_main, (void *)(uintptr_t)w->id);
        }
        return;
    }
    w->commit_ms = now_ms();
    /* only pre-allocate fallback SHM buffers when a surface lies outside SLOT_GDI. */
    if (fallback)
        mime_wl_window_ready(w->window);
    pthread_mutex_lock(&w->lock);
    w->present_queued = false;
    if (!w->gdi_valid && !w->pixels) {
        pthread_mutex_unlock(&w->lock);
        /* a window the guest draws nothing in, such as a popup its GPU process fills, is clear, not black. */
        if (!mime_wl_window_attached(w->window) && !mime_wl_window_commit_clear(w->window) &&
            mime_wl_window_frame(w->window, nullptr, &frame)) {
            memset(frame.pixels, 0, (size_t)frame.stride * (size_t)frame.height);
            mime_wl_window_opaque(w->window, &frame, nullptr, nullptr, 0);
            mime_wl_window_commit(w->window, &frame, nullptr);
        } else {
            mime_wl_window_commit_state(w->window);
        }
        return;
    }
    MimeRect host = host_part(&w->config), vis = visible_part(&w->config);
    double stretch = surface_stretch(&w->config);
    int32_t src_x = (int32_t)floor(host.left / stretch);
    int32_t src_y = (int32_t)floor(host.top / stretch);
    int32_t src_r = (int32_t)ceil(host.right / stretch);
    int32_t src_b = (int32_t)ceil(host.bottom / stretch);
    if (src_x < 0)
        src_x = 0;
    if (src_y < 0)
        src_y = 0;
    if (src_r > (int32_t)w->width)
        src_r = (int32_t)w->width;
    if (src_b > (int32_t)w->height)
        src_b = (int32_t)w->height;
    int32_t src_w = src_r - src_x;
    int32_t src_h = src_b - src_y;
    if (src_w <= 0 || src_h <= 0) {
        src_x = 0;
        src_y = 0;
        src_w = (int32_t)w->width;
        src_h = (int32_t)w->height;
    }
    if (w->gdi_valid) {
        bool need_attach = !w->gdi_attached || w->gdi_full_damage || !mime_wl_window_attached(w->window);
        if (!need_attach && !w->has_dirty) {
            if (w->vk)
                cut_layers(w);
            pthread_mutex_unlock(&w->lock);
            mime_wl_window_commit_state(w->window);
            return;
        }
        void *gdi_base = nullptr;
        size_t gdi_size = 0;
        mime_wl_get_gdi_region(&gdi_base, &gdi_size);
        if (!gdi_base || w->gdi_offset < MIME_GDI_HEADER_SIZE ||
            (uint64_t)w->gdi_offset + (uint64_t)(w->height - 1u) * (uint64_t)w->gdi_stride +
                    (uint64_t)w->width * 4u >
                gdi_size) {
            w->gdi_valid = false;
            w->gdi_attached = false;
            w->gdi_busy = nullptr;
            w->gdi_slot = 0;
            pthread_mutex_unlock(&w->lock);
            mime_wl_window_commit_state(w->window);
            return;
        }
        uint32_t prev_busy = 1u;
        if (w->gdi_slot && w->gdi_busy) {
            prev_busy = __atomic_exchange_n(w->gdi_busy, 1u, __ATOMIC_ACQ_REL);
            const volatile uint32_t *meta =
                (const volatile uint32_t *)(const void *)((const uint8_t *)gdi_base + w->gdi_offset - 4096u);
            if (__atomic_load_n(&meta[0], __ATOMIC_ACQUIRE) != GDI_META_MAGIC ||
                __atomic_load_n(&meta[1], __ATOMIC_RELAXED) != w->gdi_slot) {
                if (!prev_busy)
                    __atomic_store_n(w->gdi_busy, 0u, __ATOMIC_RELEASE);
                w->gdi_valid = false;
                w->gdi_attached = false;
                w->gdi_busy = nullptr;
                w->gdi_slot = 0;
                pthread_mutex_unlock(&w->lock);
                mime_wl_window_commit_state(w->window);
                return;
            }
        }
        uint32_t sub_offset = w->gdi_offset + (uint32_t)src_y * w->gdi_stride + (uint32_t)src_x * 4u;
        bool has_border = vis.left > host.left || vis.top > host.top || vis.right < host.right || vis.bottom < host.bottom;
        bool opaque = w->gdi_opaque && !has_border;
        MimeRect dmg = {};
        if (w->has_dirty)
            dmg = (MimeRect){MIME_MAX(w->dirty.left - src_x, 0), MIME_MAX(w->dirty.top - src_y, 0),
                             MIME_MIN(w->dirty.right - src_x, src_w), MIME_MIN(w->dirty.bottom - src_y, src_h)};
        bool full = w->gdi_full_damage || !mime_wl_window_attached(w->window) || !w->has_dirty || rect_empty(dmg);
        if (w->vk)
            cut_layers(w);
        bool ok = mime_wl_window_attach_gdi(w->window, sub_offset, src_w, src_h, (int)w->gdi_stride, opaque,
                                            full ? nullptr : &dmg, w->gdi_busy);
        if (ok) {
            w->gdi_attached = true;
            w->has_dirty = false;
            w->gdi_full_damage = false;
        } else if (!prev_busy && w->gdi_attached && w->gdi_busy) {
            __atomic_store_n(w->gdi_busy, 0u, __ATOMIC_RELEASE);
        }
        pthread_mutex_unlock(&w->lock);
        return;
    }
    /* fallback copy path for surfaces outside SLOT_GDI. */
    if (!w->has_dirty && mime_wl_window_attached(w->window)) {
        if (w->vk)
            cut_layers(w);
        pthread_mutex_unlock(&w->lock);
        mime_wl_window_commit_state(w->window);
        return;
    }
    MimeRect dmg = {};
    if (w->has_dirty)
        dmg = (MimeRect){MIME_MAX(w->dirty.left - src_x, 0), MIME_MAX(w->dirty.top - src_y, 0),
                         MIME_MIN(w->dirty.right - src_x, src_w), MIME_MIN(w->dirty.bottom - src_y, src_h)};
    bool all = !mime_wl_window_attached(w->window) || !w->has_dirty || rect_empty(dmg);
    if (!mime_wl_window_frame(w->window, all ? nullptr : &dmg, &frame)) {
        pthread_mutex_unlock(&w->lock);
        return;
    }
    if (w->vk)
        cut_layers(w);
    MimeRect part = frame.stale;
    if (all) {
        mime_wl_window_stale(w->window);
        part = (MimeRect){0, 0, frame.width, frame.height};
    }
    if (src_w == frame.width && src_h == frame.height && src_x + src_w <= (int32_t)w->width &&
        src_y + src_h <= (int32_t)w->height) {
        int y0 = MIME_MAX(part.top, 0), y1 = MIME_MIN(part.bottom, frame.height);
        int x0 = MIME_MAX(part.left, 0), x1 = MIME_MIN(part.right, frame.width);
        for (int y = y0; y < y1 && x0 < x1; y++)
            memcpy(frame.pixels + (size_t)y * (size_t)frame.stride + (size_t)x0 * 4u,
                   w->pixels + ((size_t)(src_y + y) * (size_t)w->width + (size_t)(src_x + x0)) * 4u,
                   (size_t)(x1 - x0) * 4u);
    } else {
        for (int y = 0; y < frame.height; y++) {
            int sy = src_y + (int)((int64_t)y * src_h / MIME_MAX(frame.height, 1));
            sy = MIME_MIN(MIME_MAX(sy, 0), (int)w->height - 1);
            uint32_t *dst = (uint32_t *)(void *)(frame.pixels + (size_t)y * (size_t)frame.stride);
            const uint32_t *src_row = (const uint32_t *)(const void *)(w->pixels + (size_t)sy * (size_t)w->width * 4u);
            for (int x = 0; x < frame.width; x++) {
                int sx = src_x + (int)((int64_t)x * src_w / MIME_MAX(frame.width, 1));
                sx = MIME_MIN(MIME_MAX(sx, 0), (int)w->width - 1);
                dst[x] = src_row[sx];
            }
        }
        all = true;
    }
    w->has_dirty = false;
    pthread_mutex_unlock(&w->lock);
    mime_wl_window_commit(w->window, &frame, all ? nullptr : &part);
}

/*
 * while a border is dragged a frame of the window is of the size the guest has, once the guest has drawn itself at
 * that size: the size and the pixels come one after the other, and a frame between the two would show the window cut.
 */
static void content_sync(UiWindow *w)
{
    if (!w->content_due || !w->window)
        return;
    const MimeWinConfig *c = &w->config;
    pthread_mutex_lock(&w->lock);
    bool drawn = pixels_fit(w);
    pthread_mutex_unlock(&w->lock);
    if (!drawn)
        return;
    MimeRect host = host_part(c);
    double shown = 1.0 / config_scale(c);
    w->content_due = false;
    mime_wl_window_content(w->window, MIME_MAX(1, (int)lround((host.right - host.left) * shown)),
                           MIME_MAX(1, (int)lround((host.bottom - host.top) * shown)));
    update_pixel_size(w);
}

static void present_main(void *arg)
{
    pthread_mutex_lock(&g_windows_lock);
    UiWindow *w = find_window((uint32_t)(uintptr_t)arg);
    pthread_mutex_unlock(&g_windows_lock);
    if (w && w->shown) {
        content_sync(w);
        draw(w);
    }
}

/*
 * a window with no sizing frame that can be maximized has a program that draws its frame and sizes the window itself.
 * the compositor may size it as well: sdl keeps a window that cannot be sized at the size asked, cut in a smaller tile.
 */
static bool can_size(const UiWindow *w, const MimeWinConfig *cfg)
{
    return (cfg->flags & MIME_WIN_RESIZABLE) || w->self_sized ||
           (cfg->flags & (MIME_WIN_BARE | MIME_WIN_MAXIMIZABLE)) == (MIME_WIN_BARE | MIME_WIN_MAXIMIZABLE);
}

static void request_window_state(UiWindow *w, int command)
{
    if (w->state_pending && w->state_command == command)
        return;
    if (++w->state_request == 0)
        ++w->state_request;
    w->state_pending = true;
    w->state_command = command;
    MimeInputEvent ev = {.type = MIME_INPUT_WINDOW_STATE, .window_id = w->id, .x = command,
                         .state_request = w->state_request};
    emit(&ev);
}

/* converts a guest size limit to surface coordinates; 0 means no limit. */
static int limit_of(int32_t limit, int outside, double scale)
{
    return limit > 0 ? MIME_MAX(1, (int)lround((limit - outside) / scale)) : 0;
}

static void unminimize(UiWindow *w, bool activate);
static void size_recheck_main(void *arg);

/*
 * hyprland tells every window it is maximized, tiled or floating, so that none draws shadows. the state says nothing
 * there. hyprland also takes either request as a toggle: unset_maximized on a window that is not maximized maximizes
 * it. such a window is asked only for a change of the state asked before. it drops either request on a surface that
 * has no buffer yet, which the next one would then toggle the wrong way, so a frame goes first.
 */
static void set_maximized(UiWindow *w, bool maximized)
{
    if (w->says_maximized) {
        draw(w);
        w->maximized = maximized;
    }
    mime_wl_window_maximize(w->window, maximized);
}

static void apply_config(UiWindow *w, const MimeWinConfig *given)
{
    if (w->state_pending) {
        if (given->state_request != w->state_request)
            return;
        w->state_pending = false;
    }
    /*
     * a window with no size shows nothing on windows, as the one a VCL program keeps for its application. a host
     * window cannot be empty, and a compositor would give it a size of its own: a clear window over the others that
     * takes their clicks.
     */
    MimeWinConfig sized = *given;
    const MimeWinConfig *cfg = &sized;
    if (!(sized.flags & MIME_WIN_MINIMIZED) &&
        (sized.rect.right <= sized.rect.left || sized.rect.bottom <= sized.rect.top))
        sized.flags &= ~(uint32_t)(MIME_WIN_VISIBLE | MIME_WIN_PREPARE);
    /* a popup sits on its owner from its creation: another owner or kind makes a new window. */
    UiWindow *owner = popup_owner(w, cfg);
    bool panel = is_panel(cfg, owner);
    /* a popup hangs from a window of the compositor, which a panel is not. */
    while (owner && !panel && owner->panel)
        owner = owner->owner ? find_window(owner->owner) : nullptr;
    bool want_popup = owner != nullptr;
    bool prepare_popup = (cfg->flags & MIME_WIN_PREPARE) && want_popup && !panel;
    if (w->window &&
        (want_popup != w->popup || (w->popup && w->owner != owner->id) || panel != (w->panel != nullptr))) {
        destroy_host_window(w);
        /* the new host window is not shown yet. */
        w->shown = false;
        w->fullscreen = false;
    }
    bool moved = w->configured && (w->config.rect.left != cfg->rect.left || w->config.rect.top != cfg->rect.top ||
                                   host_part(&w->config).left != host_part(cfg).left ||
                                   host_part(&w->config).top != host_part(cfg).top);
    bool size_changed = !w->configured || w->config.dpi != cfg->dpi || w->config.surface_dpi != cfg->surface_dpi || host_part(&w->config).right - host_part(&w->config).left !=
                                                  host_part(cfg).right - host_part(cfg).left ||
                        host_part(&w->config).bottom - host_part(&w->config).top !=
                            host_part(cfg).bottom - host_part(cfg).top;
    bool limits_changed = !w->configured || w->config.min_width != cfg->min_width ||
                          w->config.min_height != cfg->min_height || w->config.max_width != cfg->max_width ||
                          w->config.max_height != cfg->max_height || w->config.dpi != cfg->dpi ||
                          can_size(w, &w->config) != can_size(w, cfg) ||
                          host_part(&w->config).right - host_part(&w->config).left != host_part(cfg).right - host_part(cfg).left ||
                          host_part(&w->config).bottom - host_part(&w->config).top != host_part(cfg).bottom - host_part(cfg).top;
    pthread_mutex_lock(&w->lock);
    w->config = *cfg;
    pthread_mutex_unlock(&w->lock);
    if (size_changed)
        w->size_answered = true;
    w->configured = true;
    if (!w->window && !(cfg->flags & MIME_WIN_VISIBLE) && !prepare_popup)
        return;
    bool fresh = !w->window;
    if (fresh && !create_host_window(w, cfg, owner, panel))
        return;
    if (fresh)
        set_geometry(w);

    char title[1024];
    mime_utf16_to_utf8(title, sizeof(title), cfg->title, MIME_MIN(cfg->title_chars, 256u));
    mime_wl_window_title(w->window, title);
    MimeRect host = host_part(cfg);
    double scale = config_scale(cfg);
    /*
     * during interactive resizing, use the compositor's size rather than the last size reported to the guest. a
     * minimized window keeps its size: the guest's is that of its icon, and kwin would place it elsewhere on restore.
     */
    bool minimized = (cfg->flags & MIME_WIN_MINIMIZED) != 0;
    double shown = 1.0 / scale;
    if (w->popup) {
        shown = window_fit(owner).scale;
        size_changed = size_changed || shown != w->popup_scale;
        w->popup_scale = shown;
    }
    if (size_changed && w->interactive_until <= now_ms() && !minimized) {
        w->want_w = MIME_MAX(1, (int)lround((host.right - host.left) * shown));
        w->want_h = MIME_MAX(1, (int)lround((host.bottom - host.top) * shown));
        w->want_ms = now_ms();
        w->content_due = false;
        mime_wl_window_size(w->window, w->want_w, w->want_h);
    } else if (size_changed && !minimized && !w->popup) {
        /* a border is dragged: the frames of the window are of the size the guest has taken. */
        /*
         * a border is dragged. the compositor keeps the corner across from it in place by the size of the buffer, so
         * with the left or the top border the buffer has the size the guest has taken, not the one the compositor
         * asked: the window would sit in a buffer of another size, its far corner off by the difference. with the
         * right or the bottom border alone the window sits at the start of the buffer anyway.
         */
        bool leading = w->drag_edge == 1 || w->drag_edge == 3 || w->drag_edge == 4 || w->drag_edge == 5 ||
                       w->drag_edge == 7;
        w->content_due = leading && mime_wl_window_resizing(w->window);
        content_sync(w);
    }
    /*
     * a compositor that tiles the window keeps its size and sends no event: the guest is told of the size kept, which
     * new limits may let it take.
     */
    if ((size_changed || limits_changed) && !fresh && !w->popup && !minimized && !w->size_recheck) {
        w->size_recheck = true;
        mime_wl_timer(260, size_recheck_main, (void *)(uintptr_t)w->id);
    }
    if (!w->popup && (limits_changed || fresh) && !minimized) {
        /* the compositor sizes a window the guest lets be sized, within the limits of its program. */
        int dw = (cfg->rect.right - cfg->rect.left) - (host.right - host.left);
        int dh = (cfg->rect.bottom - cfg->rect.top) - (host.bottom - host.top);
        int min_w = limit_of(cfg->min_width, dw, scale), min_h = limit_of(cfg->min_height, dh, scale);
        int max_w = limit_of(cfg->max_width, dw, scale), max_h = limit_of(cfg->max_height, dh, scale);
        /* no window is let grow past what a display could show, whatever the compositor proposes. */
        double density = mime_wl_window_scale(w->window);
        int cap = (int)(sane_limit() / (density > 1.0 ? density : 1.0));
        max_w = max_w > 0 ? MIME_MIN(max_w, cap) : cap;
        max_h = max_h > 0 ? MIME_MIN(max_h, cap) : cap;
        min_w = MIME_MIN(min_w, max_w);
        min_h = MIME_MIN(min_h, max_h);
        mime_wl_window_limits(w->window, min_w, min_h, max_w, max_h, can_size(w, cfg));
    }
    if (w->panel) {
        place_panel(w, owner, cfg);
    } else if (w->popup) {
        int x, y;
        popup_place(owner, cfg, &x, &y);
        mime_wl_window_position(w->window, x, y);
    }
    /* the compositor places a top level window itself, and stacks it. */

    if (cfg->flags & MIME_WIN_MINIMIZED) {
        if (cfg->flags & MIME_WIN_VISIBLE) {
            bool opening = !w->shown;
            mime_wl_window_minimize(w->window);
            if (opening) {
                w->geometry_w = w->geometry_h = 0;
                set_geometry(w);
            }
        } else {
            mime_wl_window_hide(w->window);
            pthread_mutex_lock(&w->lock);
            release_unattached_gdi(w);
            pthread_mutex_unlock(&w->lock);
        }
        w->shown = (cfg->flags & MIME_WIN_VISIBLE) != 0;
        clear_layers(w);
        mime_vk_window_hidden(w->id);
        if (w->shown)
            mark_dirty(w);
        return;
    }
    if (cfg->flags & MIME_WIN_VISIBLE) {
        bool opening = !w->shown;
        bool was_minimized = mime_wl_window_minimized(w->window);
        if (opening) {
            mark_dirty(w);
            /* a window that opens maximized is told so before the compositor sizes it. */
            if (!w->says_maximized && !w->popup)
                mime_wl_window_maximize(w->window, (cfg->flags & (MIME_WIN_MAXIMIZED | MIME_WIN_FULLSCREEN)) ==
                                                       MIME_WIN_MAXIMIZED);
            show_host(w);
            w->shown_ms = now_ms();
        }
        if (was_minimized)
            unminimize(w, (cfg->flags & MIME_WIN_ACTIVATE) != 0);
        else if (cfg->flags & MIME_WIN_ACTIVATE)
            raise_window(w);
        w->shown = true;
    } else if (prepare_popup) {
        mime_wl_window_prepare(w->window);
    } else {
        bool was_shown = w->shown;
        mime_wl_window_hide(w->window);
        pthread_mutex_lock(&w->lock);
        release_unattached_gdi(w);
        pthread_mutex_unlock(&w->lock);
        w->shown = false;
        /* the window that shows again is a new one to the compositor. */
        if (w->says_maximized)
            w->maximized = false;
        clear_layers(w);
        mime_vk_window_hidden(w->id);
    }
    bool fullscreen = (cfg->flags & (MIME_WIN_FULLSCREEN | MIME_WIN_VISIBLE)) == (MIME_WIN_FULLSCREEN | MIME_WIN_VISIBLE);
    /* matches the guest's maximized state on the window's monitor. */
    bool maximize = !fullscreen && !w->popup && (cfg->flags & (MIME_WIN_MAXIMIZED | MIME_WIN_VISIBLE)) ==
                                                    (MIME_WIN_MAXIMIZED | MIME_WIN_VISIBLE);
    if (maximize && !w->maximized)
        set_maximized(w, true);
    else if (!maximize && w->maximized && !w->popup && !fullscreen)
        set_maximized(w, false);
    bool fs_changed = fullscreen != w->fullscreen && !w->popup;
    if (fs_changed) {
        w->fullscreen = fullscreen;
        w->fullscreen_ms = now_ms();
        if (fullscreen) {
            /* a window that covers a monitor goes fullscreen on that one. */
            uint32_t display = display_of_rect(&cfg->rect);
            mime_wl_window_fullscreen(w->window, true, display != mime_wl_window_output(w->window) ? display : 0);
        } else {
            mime_wl_window_fullscreen(w->window, false, 0);
        }
    }
    if (fresh || size_changed || moved || fs_changed)
        reapply_text_area(w);
    if (w->shown)
        draw(w);
}

/* a notification click token is consumed by the first window raised within a few seconds. */
static char g_activation_token[128];
static uint64_t g_activation_token_ms;
static pthread_mutex_t g_token_lock = PTHREAD_MUTEX_INITIALIZER;

void mime_ui_set_activation_token(const char *token)
{
    pthread_mutex_lock(&g_token_lock);
    mime_strlcpy(g_activation_token, token, sizeof(g_activation_token));
    g_activation_token_ms = now_ms();
    pthread_mutex_unlock(&g_token_lock);
}

static void raise_window(UiWindow *w)
{
    char token[128] = "";
    pthread_mutex_lock(&g_token_lock);
    if (g_activation_token[0] && now_ms() - g_activation_token_ms < 5000)
        mime_strlcpy(token, g_activation_token, sizeof(token));
    g_activation_token[0] = 0;
    pthread_mutex_unlock(&g_token_lock);
    struct wl_surface *surface = mime_wl_window_surface(w->window);
    if (token[0] && mime_activation_activate(mime_wl_display(), surface, token))
        return;
    /* the compositor gives the keyboard to a window whose program had the last input. */
    MimeWlWindow *focus = mime_wl_keyboard_focus();
    mime_activation_raise(mime_wl_display(), surface, mime_wl_seat(), mime_wl_serial(),
                          focus ? mime_wl_window_surface(focus) : nullptr, w->want_app_id);
}

static bool fresh_token(void)
{
    pthread_mutex_lock(&g_token_lock);
    bool fresh = g_activation_token[0] && now_ms() - g_activation_token_ms < 5000;
    pthread_mutex_unlock(&g_token_lock);
    return fresh;
}

static void apply_app_id(UiWindow *w);
static void commit_parent(UiWindow *w);

/*
 * xdg-shell has no way to unminimize: a window comes back when it is activated. kwin grants activation to the active
 * window's client, to the latest input or to a token the shell handed out, and otherwise only marks the window as
 * demanding attention, which left it minimized while the guest showed it. windows restores a window it does not
 * activate all the same, so such a window is mapped again: kwin shows a new window, if not on top.
 */
static void unminimize(UiWindow *w, bool activate)
{
    if (activate && (fresh_token() || mime_wl_keyboard_focus())) {
        raise_window(w);
        return;
    }
    bool maximized = w->maximized;
    mime_wl_window_hide(w->window);
    /* a hidden window keeps its minimized state for the next show, this drops it. */
    mime_wl_window_unminimize(w->window);
    if (!w->says_maximized)
        mime_wl_window_maximize(w->window, maximized);
    mark_dirty(w);
    show_host(w);
    if (maximized && w->says_maximized)
        set_maximized(w, true);
    w->set_app_id[0] = 0;
    apply_app_id(w);
    commit_parent(w);
}

static void apply_app_id(UiWindow *w)
{
    if (!w->window || !w->want_app_id[0] || !strcmp(w->want_app_id, w->set_app_id))
        return;
    mime_wl_window_app_id(w->window, w->want_app_id);
    mime_strlcpy(w->set_app_id, w->want_app_id, sizeof(w->set_app_id));
}

typedef struct AppIdCall {
    uint32_t window;
    char app_id[200];
} AppIdCall;

static void app_id_main(void *arg)
{
    AppIdCall *call = arg;
    pthread_mutex_lock(&g_windows_lock);
    UiWindow *w = find_window(call->window);
    if (w) {
        mime_strlcpy(w->want_app_id, call->app_id, sizeof(w->want_app_id));
        apply_app_id(w);
    }
    pthread_mutex_unlock(&g_windows_lock);
    free(call);
}

void mime_ui_window_app_id(uint32_t window, const char *app_id)
{
    if (!g_video)
        return;
    AppIdCall *call = mime_xmalloc(sizeof(*call));
    call->window = window;
    mime_strlcpy(call->app_id, app_id, sizeof(call->app_id));
    on_main(app_id_main, call);
}

typedef struct FlashCall {
    uint32_t window, mode;
} FlashCall;

static void flash_main(void *arg)
{
    FlashCall *call = arg;
    pthread_mutex_lock(&g_windows_lock);
    UiWindow *w = find_window(call->window);
    /* windows go on this thread alone, so w stays while the lock is let go for the compositor's roundtrips. */
    pthread_mutex_unlock(&g_windows_lock);
    /* nothing takes a request for attention back: the compositor drops it when the window gets the keyboard. */
    if (w && w->window && call->mode != 0)
        mime_activation_attention(mime_wl_display(), mime_wl_window_surface(w->window), w->want_app_id);
    free(call);
}

void mime_ui_window_flash(uint32_t window, uint32_t mode)
{
    if (!g_video)
        return;
    FlashCall *call = mime_xmalloc(sizeof(*call));
    call->window = window;
    call->mode = mode;
    on_main(flash_main, call);
}

static void config_main(void *arg)
{
    uint32_t id = (uint32_t)(uintptr_t)arg;
    MimeWinConfig cfg;
    bool have = false;
    pthread_mutex_lock(&g_windows_lock);
    UiWindow *w = find_window(id);
    if (w) {
        pthread_mutex_lock(&w->lock);
        if (w->config_queued) {
            cfg = w->pending_config;
            w->config_queued = false;
            have = true;
        }
        pthread_mutex_unlock(&w->lock);
    }
    pthread_mutex_unlock(&g_windows_lock);
    if (have) {
        apply_config(w, &cfg);
        apply_app_id(w);
    }
}

void mime_ui_window_config(const MimeWinConfig *cfg)
{
    mime_launcher_window_seen(cfg->window_id, cfg->process_id, cfg->image_path, cfg->image_chars);
    mime_presence_window(cfg->window_id, cfg->process_id, cfg->image_path, cfg->image_chars);
    bool queue = false;
    pthread_mutex_lock(&g_windows_lock);
    UiWindow *w = find_window(cfg->window_id);
    if (w) {
        pthread_mutex_lock(&w->lock);
        uint32_t activate = w->config_queued ? w->pending_config.flags & MIME_WIN_ACTIVATE : 0;
        w->pending_config = *cfg;
        w->pending_config.flags |= activate;
        queue = !w->config_queued;
        w->config_queued = true;
        pthread_mutex_unlock(&w->lock);
    }
    pthread_mutex_unlock(&g_windows_lock);
    if (queue)
        on_main(config_main, (void *)(uintptr_t)cfg->window_id);
}

void mime_ui_window_create(uint32_t id)
{
    pthread_mutex_lock(&g_windows_lock);
    if (!find_window(id)) {
        for (int i = 0; i < MAX_WINDOWS; i++) {
            if (!g_windows[i].used) {
                memset(&g_windows[i], 0, sizeof(g_windows[i]));
                g_windows[i].used = true;
                g_windows[i].id = id;
                pthread_mutex_init(&g_windows[i].lock, nullptr);
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_windows_lock);
}

static void destroy_main(void *arg)
{
    pthread_mutex_lock(&g_windows_lock);
    UiWindow *w = find_window((uint32_t)(uintptr_t)arg);
    if (!w) {
        pthread_mutex_unlock(&g_windows_lock);
        return;
    }
    /* popups go first: they cannot outlive the window they hang from. */
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (g_windows[i].used && g_windows[i].popup && g_windows[i].owner == w->id) {
            destroy_host_window(&g_windows[i]);
            g_windows[i].shown = false;
        }
    destroy_host_window(w);
    if (g_text_area_window == w->id)
        g_text_area_window = 0;
    pthread_mutex_lock(&w->lock);
    release_unattached_gdi(w);
    w->gdi_valid = false;
    w->gdi_attached = false;
    w->gdi_busy = nullptr;
    w->gdi_slot = 0;
    free(w->pixels);
    w->pixels = nullptr;
    w->pixels_room = 0;
    pthread_mutex_unlock(&w->lock);
    pthread_mutex_destroy(&w->lock);
    w->used = false;
    pthread_mutex_unlock(&g_windows_lock);
}

void mime_ui_window_destroy(uint32_t id)
{
    mime_launcher_window_gone(id);
    mime_presence_window_gone(id);
    if (!g_video) {
        pthread_mutex_lock(&g_windows_lock);
        UiWindow *w = find_window(id);
        if (w)
            w->used = false;
        pthread_mutex_unlock(&g_windows_lock);
        return;
    }
    on_main(destroy_main, (void *)(uintptr_t)id);
}

void mime_ui_process_exit(uint32_t process_id)
{
    mime_launcher_process_gone(process_id);
    mime_presence_process_gone(process_id);
}

typedef struct WindowIcon {
    uint32_t window_id, width, height;
    uint8_t pixels[];
} WindowIcon;

static void icon_main(void *arg)
{
    WindowIcon *icon = arg;
    UiWindow *w = find_window(icon->window_id);
    if (w && w->window && icon->width && icon->height)
        mime_wl_window_icon(w->window, icon->pixels, (int)icon->width, (int)icon->height);
    free(icon);
}

void mime_ui_window_icon(uint32_t id, const void *pixels, uint32_t width, uint32_t height, uint32_t stride)
{
    if (!g_video || width > 1024 || height > 1024 || stride < width * 4 || (!pixels && width && height))
        return;
    WindowIcon *icon = mime_xmalloc(sizeof(*icon) + (size_t)width * height * 4);
    *icon = (WindowIcon){.window_id = id, .width = width, .height = height};
    for (uint32_t y = 0; y < height; y++)
        memcpy(icon->pixels + (size_t)y * width * 4, (const uint8_t *)pixels + (size_t)y * stride, (size_t)width * 4);
    on_main(icon_main, icon);
}

/* zero-copy SLOT_GDI present fast path, with staging-buffer fallback for surfaces outside SLOT_GDI. */
void mime_ui_window_present(uint32_t id, const void *pixels, uint32_t width, uint32_t height, uint32_t stride,
                            MimeRect dirty)
{
    if (!pixels || !width || !height || stride < width * 4u)
        return;
    void *gdi_base = nullptr;
    size_t gdi_size = 0;
    mime_wl_get_gdi_region(&gdi_base, &gdi_size);
    bool in_gdi = false;
    uint32_t gdi_offset = 0;
    uint32_t gdi_slot = 0;
    bool gdi_opaque = false;
    volatile uint32_t *busy_word = nullptr;
    if (gdi_base && gdi_size > MIME_GDI_HEADER_SIZE) {
        uintptr_t base_addr = (uintptr_t)gdi_base;
        uintptr_t ptr_addr = (uintptr_t)pixels;
        uint64_t bytes = (uint64_t)(height - 1u) * (uint64_t)stride + (uint64_t)width * 4u;
        if (ptr_addr >= base_addr + MIME_GDI_HEADER_SIZE && ptr_addr < base_addr + gdi_size &&
            (uint64_t)(ptr_addr - base_addr) + bytes <= gdi_size) {
            in_gdi = true;
            gdi_offset = (uint32_t)(ptr_addr - base_addr);
            if (gdi_offset >= MIME_GDI_HEADER_SIZE + 4096u) {
                const volatile uint32_t *meta =
                    (const volatile uint32_t *)(const void *)((const uint8_t *)gdi_base + gdi_offset - 4096u);
                if (__atomic_load_n(&meta[0], __ATOMIC_ACQUIRE) == GDI_META_MAGIC) {
                    uint32_t slot = __atomic_load_n(&meta[1], __ATOMIC_RELAXED);
                    uint32_t flags = __atomic_load_n(&meta[2], __ATOMIC_RELAXED);
                    if (slot > 0 && slot < MIME_GDI_MAX_SLOTS) {
                        gdi_slot = slot;
                        busy_word = ((volatile uint32_t *)gdi_base) + slot;
                        gdi_opaque = (flags & GDI_META_OPAQUE) != 0;
                    }
                }
            }
        }
    }
    if (!g_video) {
        if (busy_word)
            __atomic_store_n(busy_word, 0u, __ATOMIC_RELEASE);
        return;
    }
    pthread_mutex_lock(&g_windows_lock);
    UiWindow *w = find_window(id);
    if (!w) {
        pthread_mutex_unlock(&g_windows_lock);
        if (busy_word)
            __atomic_store_n(busy_word, 0u, __ATOMIC_RELEASE);
        return;
    }
    pthread_mutex_lock(&w->lock);
    pthread_mutex_unlock(&g_windows_lock);
    int32_t left = MIME_MAX(dirty.left, 0), top = MIME_MAX(dirty.top, 0);
    int32_t right = MIME_MIN(dirty.right, (int32_t)width), bottom = MIME_MIN(dirty.bottom, (int32_t)height);
    if (in_gdi) {
        if (w->pixels) {
            free(w->pixels);
            w->pixels = nullptr;
            w->pixels_room = 0;
        }
        if (w->gdi_valid && !w->gdi_attached && w->gdi_busy && w->gdi_busy != busy_word)
            __atomic_store_n(w->gdi_busy, 0u, __ATOMIC_RELEASE);
        bool changed = !w->gdi_valid || w->gdi_offset != gdi_offset || w->gdi_stride != stride ||
                       w->width != width || w->height != height || w->gdi_opaque != gdi_opaque;
        w->gdi_valid = true;
        w->gdi_offset = gdi_offset;
        w->gdi_stride = stride;
        w->gdi_opaque = gdi_opaque;
        w->gdi_slot = gdi_slot;
        w->gdi_busy = busy_word;
        w->gdi_attached = false;
        w->width = width;
        w->height = height;
        if (busy_word)
            __atomic_store_n(busy_word, 1u, __ATOMIC_RELEASE);
        if (changed) {
            w->gdi_full_damage = true;
            w->dirty = (MimeRect){0, 0, (int32_t)width, (int32_t)height};
            w->has_dirty = true;
        } else if (left < right && top < bottom) {
            if (w->has_dirty)
                w->dirty = (MimeRect){MIME_MIN(w->dirty.left, left), MIME_MIN(w->dirty.top, top),
                                      MIME_MAX(w->dirty.right, right), MIME_MAX(w->dirty.bottom, bottom)};
            else
                w->dirty = (MimeRect){left, top, right, bottom};
            w->has_dirty = true;
        }
        bool queue = !w->present_queued;
        w->present_queued = true;
        pthread_mutex_unlock(&w->lock);
        if (queue)
            on_main(present_main, (void *)(uintptr_t)id);
        return;
    }
    release_unattached_gdi(w);
    w->gdi_valid = false;
    w->gdi_attached = false;
    w->gdi_busy = nullptr;
    w->gdi_slot = 0;
    if (!w->pixels || w->width != width || w->height != height) {
        size_t need = (size_t)width * height * 4;
        if (!w->pixels || need > w->pixels_room || need < w->pixels_room / 2) {
            free(w->pixels);
            w->pixels_room = need + need / 4;
            w->pixels = malloc(w->pixels_room);
        }
        w->width = width;
        w->height = height;
        left = 0;
        top = 0;
        right = (int32_t)width;
        bottom = (int32_t)height;
        w->has_dirty = false;
    }
    if (!w->pixels) {
        pthread_mutex_unlock(&w->lock);
        return;
    }
    for (int32_t y = top; y < bottom && left < right; y++)
        memcpy(w->pixels + ((size_t)y * width + (size_t)left) * 4,
               (const uint8_t *)pixels + (size_t)y * stride + (size_t)left * 4, (size_t)(right - left) * 4);
    if (left < right && top < bottom) {
        if (w->has_dirty)
            w->dirty = (MimeRect){MIME_MIN(w->dirty.left, left), MIME_MIN(w->dirty.top, top),
                                  MIME_MAX(w->dirty.right, right), MIME_MAX(w->dirty.bottom, bottom)};
        else
            w->dirty = (MimeRect){left, top, right, bottom};
        w->has_dirty = true;
    }
    bool queue = !w->present_queued;
    w->present_queued = true;
    pthread_mutex_unlock(&w->lock);
    if (queue)
        on_main(present_main, (void *)(uintptr_t)id);
}

/* ------------------------------------------------------------------ Vulkan presentation. */

/* a rectangle of the window's own pixels in the pixels of the guest's screen, which differ for a window that is stretched. */
static MimeRect physical_rect(const UiWindow *w, MimeRect r)
{
    double k = surface_stretch(&w->config);
    if (k == 1.0)
        return r;
    return (MimeRect){(int32_t)lround(r.left * k), (int32_t)lround(r.top * k), (int32_t)lround(r.right * k),
                      (int32_t)lround(r.bottom * k)};
}

/*
 * a rectangle of the window's own pixels in surface coordinates. the guest gives it in the pixels of the program,
 * which a window that is not aware of the display's dpi has fewer of: the image is shown over the whole rectangle,
 * stretched as the rest of the window is.
 */
static MimeRect client_in_window(UiWindow *w, MimeRect client)
{
    MimeRect host = host_part(&w->config);
    Fit fit = window_fit(w);
    client = physical_rect(w, client);
    return (MimeRect){(int32_t)lround(fit.x + (client.left - host.left) * fit.scale),
                      (int32_t)lround(fit.y + (client.top - host.top) * fit.scale),
                      (int32_t)lround(fit.x + (client.right - host.left) * fit.scale),
                      (int32_t)lround(fit.y + (client.bottom - host.top) * fit.scale)};
}

static VkLayer *find_layer(UiWindow *w, uint32_t source)
{
    for (int i = 0; i < MAX_VK_LAYERS; i++)
        if (w->vk_layers[i].used && w->vk_layers[i].source == source)
            return &w->vk_layers[i];
    return nullptr;
}

static void drop_subsurface(VkLayer *l)
{
    if (l->subsurface)
        wl_subsurface_destroy(l->subsurface);
    l->subsurface = nullptr;
}

static void destroy_layer(UiWindow *w, VkLayer *l)
{
    pthread_mutex_lock(&w->lock);
    if (l->viewport)
        mime_wl_viewport_destroy(l->viewport);
    drop_subsurface(l);
    if (l->surface)
        wl_surface_destroy(l->surface);
    *l = (VkLayer){};
    pthread_mutex_unlock(&w->lock);
}

static void clear_layer_locked(VkLayer *l)
{
    memset(l->have_at, 0, sizeof(l->have_at));
    memset(l->have_size, 0, sizeof(l->have_size));
    memset(l->have_pixels, 0, sizeof(l->have_pixels));
    memset(l->have_buf, 0, sizeof(l->have_buf));
    memset(l->have_src, 0, sizeof(l->have_src));
    memset(l->cut_size, 0, sizeof(l->cut_size));
    if (l->surface) {
        wl_surface_attach(l->surface, nullptr, 0, 0);
        wl_surface_commit(l->surface);
    }
}

static void clear_layers(UiWindow *w)
{
    if (!w || !w->vk)
        return;
    bool cleared = false;
    pthread_mutex_lock(&w->lock);
    for (int i = 0; i < MAX_VK_LAYERS; i++)
        if (w->vk_layers[i].used && w->vk_layers[i].surface) {
            clear_layer_locked(&w->vk_layers[i]);
            cleared = true;
        }
    pthread_mutex_unlock(&w->lock);
    if (cleared && mime_wl_display())
        wl_display_flush(mime_wl_display());
}

static void destroy_layers(UiWindow *w)
{
    for (int i = 0; i < MAX_VK_LAYERS; i++)
        if (w->vk_layers[i].used)
            destroy_layer(w, &w->vk_layers[i]);
}

static bool has_layers(const UiWindow *w)
{
    for (int i = 0; i < MAX_VK_LAYERS; i++)
        if (w->vk_layers[i].used)
            return true;
    return false;
}

static struct wl_surface *parent_surface(UiWindow *w)
{
    return w->window ? mime_wl_window_surface(w->window) : nullptr;
}

/* a change of the parent's stack or of a position lands with the parent's next commit. */
static void commit_parent(UiWindow *w)
{
    /* a frame that changes nothing of the pixels is a commit of the state alone, see draw. */
    if (w->window && w->shown)
        draw(w);
    else if (w->window)
        mime_wl_window_commit_state(w->window);
}

/* stacks all Vulkan layers above the window surface from back of the guest's paint order to front. */
static void restack_layers(UiWindow *w)
{
    struct wl_surface *parent = parent_surface(w);
    if (!parent)
        return;
    struct wl_surface *next = parent;
    bool done[MAX_VK_LAYERS] = {};
    for (int n = 0; n < MAX_VK_LAYERS; n++) {
        int best = -1;
        for (int k = 0; k < MAX_VK_LAYERS; k++) {
            const VkLayer *l = &w->vk_layers[k];
            if (!l->used || !l->subsurface || done[k])
                continue;
            if (best < 0 || l->order < w->vk_layers[best].order)
                best = k;
        }
        if (best < 0)
            break;
        done[best] = true;
        wl_subsurface_place_above(w->vk_layers[best].subsurface, next);
        next = w->vk_layers[best].surface;
    }
}

/* places a layer over the area; the position lands with the window's next frame. */
static void place_layer(UiWindow *w, VkLayer *l, MimeRect area, uint32_t order)
{
    MimeRect r = client_in_window(w, area);
    bool restack = l->order != order;
    l->order = order;
    if (r.right <= r.left || r.bottom <= r.top) {
        /*
         * nothing of it shows: its subsurface goes, which unmaps it at once. the surface is the driver's, and a commit
         * of ours between its sync points and its buffer ends the connection with an error of the compositor, so it
         * can neither lose its buffer nor shrink. it once moved 100000 pixels away instead, and kwin, which draws a
         * window offscreen at the extent of all its surfaces for its animations, took buffers of tens of gigabytes
         * from system memory for it until the host ran out.
         */
        l->place = r;
        if (l->subsurface) {
            drop_subsurface(l);
            commit_parent(w);
        }
        return;
    }
    bool fresh = !l->subsurface;
    if (fresh) {
        struct wl_surface *parent = parent_surface(w);
        l->subsurface = parent ? wl_subcompositor_get_subsurface(mime_wl_subcompositor(), l->surface, parent) : nullptr;
        if (!l->subsurface)
            return;
        wl_subsurface_set_desync(l->subsurface);
        restack = true;
    }
    if (!restack && !memcmp(&r, &l->place, sizeof(r)))
        return;
    if (fresh || memcmp(&r, &l->place, sizeof(r))) {
        l->place = r;
        wl_subsurface_set_position(l->subsurface, r.left, r.top);
    }
    if (restack)
        restack_layers(w);
    commit_parent(w);
}

/*
 * cuts the layers over the window where the frame of it that is about to be drawn ends, with the window's lock. the
 * surface of a layer is the driver's, and a commit of ours among those of a frame it hands over would end the
 * connection: the presenter holds the window's lock for as long as that takes, see mime_ui_vk_landing.
 */
/* where the part of the window that shows ends in the host window as it is now, in surface coordinates. */
static void window_end(const UiWindow *w, int32_t end[2])
{
    MimeRect vis = visible_part(&w->config), host = host_part(&w->config);
    Fit fit = window_fit(w);
    /* a host window that is smaller than the guest has it yet ends where its own border for sizing starts. */
    end[0] = MIME_MIN((int32_t)lround(fit.x + (vis.right - host.left) * fit.scale),
                      w->logical_width - (int32_t)lround((host.right - vis.right) * fit.scale));
    end[1] = MIME_MIN((int32_t)lround(fit.y + (vis.bottom - host.top) * fit.scale),
                      w->logical_height - (int32_t)lround((host.bottom - vis.bottom) * fit.scale));
}

/* what a frame of a size that starts at a place shows of itself inside the window. false when nothing or all of it. */
static bool layer_cut(const UiWindow *w, int32_t left, int32_t top, const int32_t size[2], int32_t want[2])
{
    int32_t end[2];
    window_end(w, end);
    want[0] = MIME_MIN(end[0] - left, size[0]);
    want[1] = MIME_MIN(end[1] - top, size[1]);
    if (want[0] <= 0 || want[1] <= 0) {
        memcpy(want, size, 2 * sizeof(int32_t));
        return false;
    }
    return want[0] != size[0] || want[1] != size[1];
}

/*
 * sets wp_viewport source/destination for a Vulkan layer. when DMA-BUF dimensions (buf[0..1]) are known, strictly
 * clamps source coordinates to <= buf so shrinking a window never triggers WP_VIEWPORT_ERROR_OUT_OF_BUFFER.
 */
static void apply_layer_viewport(struct wp_viewport *viewport, const int32_t size[2], const int32_t want[2], bool cut,
                                 const int32_t pixels[2], const uint32_t buf[2], const uint32_t src[2])
{
    if (buf[0] > 0 && buf[1] > 0) {
        double max_w = (double)buf[0], max_h = (double)buf[1];
        double base_w = (src[0] > 0 && src[0] <= buf[0]) ? (double)src[0] : max_w;
        double base_h = (src[1] > 0 && src[1] <= buf[1]) ? (double)src[1] : max_h;
        if (cut) {
            double sw = base_w * want[0] / size[0];
            double sh = base_h * want[1] / size[1];
            if (sw > max_w)
                sw = max_w;
            if (sh > max_h)
                sh = max_h;
            if (sw < 1.0 / 256.0)
                sw = 1.0 / 256.0;
            if (sh < 1.0 / 256.0)
                sh = 1.0 / 256.0;
            mime_wl_viewport_part(viewport, sw, sh, want[0], want[1]);
        } else if (base_w < max_w || base_h < max_h) {
            mime_wl_viewport_part(viewport, base_w, base_h, size[0], size[1]);
        } else {
            mime_wl_viewport_whole(viewport, size[0], size[1]);
        }
        return;
    }
    if (cut) {
        double sw = (double)pixels[0] * want[0] / size[0];
        double sh = (double)pixels[1] * want[1] / size[1];
        if (sw > (double)pixels[0])
            sw = (double)pixels[0];
        if (sh > (double)pixels[1])
            sh = (double)pixels[1];
        if (sw < 1.0 / 256.0)
            sw = 1.0 / 256.0;
        if (sh < 1.0 / 256.0)
            sh = 1.0 / 256.0;
        mime_wl_viewport_part(viewport, sw, sh, want[0], want[1]);
    } else {
        mime_wl_viewport_whole(viewport, size[0], size[1]);
    }
}

static bool layer_cuts(const VkLayer *l)
{
    return l->subsurface && l->viewport && l->have_size[0] > 0 && l->have_size[1] > 0 &&
           ((l->have_buf[0] > 0 && l->have_buf[1] > 0) || (l->have_pixels[0] > 0 && l->have_pixels[1] > 0));
}

static void cut_layers(UiWindow *w)
{
    for (int i = 0; i < MAX_VK_LAYERS; i++) {
        VkLayer *l = &w->vk_layers[i];
        if (!l->used || !layer_cuts(l))
            continue;
        int32_t want[2], now[2];
        bool cut = layer_cut(w, l->have_at[0], l->have_at[1], l->have_size, want);
        for (int k = 0; k < 2; k++)
            now[k] = l->cut_size[0] ? l->cut_size[k] : l->have_size[k];
        if (want[0] == now[0] && want[1] == now[1])
            continue;
        apply_layer_viewport(l->viewport, l->have_size, want, cut, l->have_pixels, l->have_buf, l->have_src);
        l->cut_size[0] = cut ? want[0] : 0;
        l->cut_size[1] = cut ? want[1] : 0;
        wl_surface_commit(l->surface);
    }
}

static VkLayer *make_layer(UiWindow *w, struct wl_surface *parent, uint32_t source, MimeRect area, uint32_t order)
{
    VkLayer *l = nullptr;
    for (int i = 0; i < MAX_VK_LAYERS && !l; i++)
        if (!w->vk_layers[i].used)
            l = &w->vk_layers[i];
    if (!l)
        return nullptr;
    struct wl_surface *surface = wl_compositor_create_surface(mime_wl_compositor());
    struct wl_subsurface *subsurface =
        surface ? wl_subcompositor_get_subsurface(mime_wl_subcompositor(), surface, parent) : nullptr;
    if (!subsurface) {
        if (surface)
            wl_surface_destroy(surface);
        return nullptr;
    }
    wl_subsurface_set_desync(subsurface);
    /* the mouse goes through, to the window. */
    struct wl_region *empty = wl_compositor_create_region(mime_wl_compositor());
    wl_surface_set_input_region(surface, empty);
    wl_region_destroy(empty);
    pthread_mutex_lock(&w->lock);
    *l = (VkLayer){.used = true, .source = source, .surface = surface, .subsurface = subsurface, .order = ~order};
    l->viewport = mime_wl_viewport(l->surface);
    wl_surface_commit(l->surface);
    pthread_mutex_unlock(&w->lock);
    place_layer(w, l, area, order);
    return l;
}

typedef struct MoveSize {
    uint32_t window, edge;
    uint64_t status;
    bool done;
    _Atomic uint32_t refs;
    pthread_mutex_t lock;
    pthread_cond_t cond;
} MoveSize;

static void movesize_put(MoveSize *m)
{
    if (atomic_fetch_sub(&m->refs, 1) == 1) {
        pthread_mutex_destroy(&m->lock);
        pthread_cond_destroy(&m->cond);
        free(m);
    }
}

/* xdg_toplevel's resize edges for the guest's WMSZ_* ones. */
static uint32_t xdg_edge(uint32_t edge)
{
    static const uint32_t edges[] = {0, 4, 8, 1, 5, 9, 2, 6, 10};
    return edge < sizeof(edges) / sizeof(edges[0]) ? edges[edge] : 0;
}

/* the window whose border the compositor drags for the guest, 0 for none. */
static uint32_t g_drag_window;

static void drag_ended(UiWindow *w)
{
    if (!w->drag_live)
        return;
    w->drag_live = false;
    if (g_drag_window == w->id)
        g_drag_window = 0;
    MimeInputEvent ev = {.type = MIME_INPUT_WINDOW_SIZE, .window_id = w->id, .flags = 1};
    emit(&ev);
}

/*
 * the pointer is ours again. a compositor that says when it sizes a window says when it stops too, one that does not
 * has ended its drag by the time the pointer is back.
 */
static void drag_pointer_back(void)
{
    UiWindow *w = g_drag_window ? find_window(g_drag_window) : nullptr;
    if (!w) {
        g_drag_window = 0;
        return;
    }
    if (w->window && mime_wl_window_resizing(w->window))
        w->drag_seen = true;
    else if (w->drag_seen || now_ms() - w->drag_ms > 300)
        drag_ended(w);
}

static void movesize_main(void *arg)
{
    MoveSize *m = arg;
    UiWindow *w = find_window(m->window);
    void *seat;
    uint32_t serial;
    m->status = MIME_HC_STATUS_UNSUPPORTED;
    if (w && w->window && w->shown && !w->popup && !w->fullscreen && m->edge <= 8 &&
        mime_ui_pointer_press(&seat, &serial)) {
        bool ok;
        if (!m->edge) {
            ok = mime_wl_window_move(w->window, serial);
        } else {
            if (!can_size(w, &w->config)) {
                w->self_sized = true;
                mime_wl_window_resizable(w->window, true);
            }
            ok = mime_wl_window_resize(w->window, serial, xdg_edge(m->edge));
            if (ok) {
                w->interactive_until = now_ms() + 3000;
                w->drag_edge = m->edge;
                w->drag_live = true;
                w->drag_seen = false;
                w->drag_ms = now_ms();
                g_drag_window = w->id;
            }
        }
        if (ok)
            m->status = MIME_HC_STATUS_OK;
    }
    pthread_mutex_lock(&m->lock);
    m->done = true;
    pthread_cond_signal(&m->cond);
    pthread_mutex_unlock(&m->lock);
    movesize_put(m);
}

uint64_t mime_ui_window_movesize(uint32_t window, uint32_t edge)
{
    if (!g_video)
        return MIME_HC_STATUS_UNSUPPORTED;
    MoveSize *m = calloc(1, sizeof(*m));
    if (!m)
        return MIME_HC_STATUS_UNSUPPORTED;
    m->window = window;
    m->edge = edge;
    atomic_init(&m->refs, 2);
    pthread_mutex_init(&m->lock, nullptr);
    pthread_cond_init(&m->cond, nullptr);
    if (!mime_ui_call_main(movesize_main, m)) {
        movesize_put(m);
        movesize_put(m);
        return MIME_HC_STATUS_UNSUPPORTED;
    }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 2;
    pthread_mutex_lock(&m->lock);
    while (!m->done && pthread_cond_timedwait(&m->cond, &m->lock, &ts) == 0)
        ;
    bool done = m->done;
    uint64_t status = m->status;
    pthread_mutex_unlock(&m->lock);
    movesize_put(m);
    return done ? status : MIME_HC_STATUS_UNSUPPORTED;
}

typedef struct VkAttach {
    uint32_t id, source, order;
    MimeRect area;
    MimeUiNative native;
    bool ok, done, abandoned;
    _Atomic uint32_t refs;
    pthread_mutex_t lock;
    pthread_cond_t cond;
} VkAttach;

static void vk_attach_put(VkAttach *a)
{
    if (atomic_fetch_sub(&a->refs, 1) == 1) {
        pthread_mutex_destroy(&a->lock);
        pthread_cond_destroy(&a->cond);
        free(a);
    }
}

bool mime_ui_vk_layers(void)
{
    return g_video;
}

static void attach_main(void *arg)
{
    VkAttach *a = arg;
    pthread_mutex_lock(&a->lock);
    bool abandoned = a->abandoned;
    pthread_mutex_unlock(&a->lock);
    if (!abandoned) {
        pthread_mutex_lock(&g_windows_lock);
        UiWindow *w = find_window(a->id);
        if (w && w->window) {
            a->native = (MimeUiNative){0};
            struct wl_surface *parent = mime_wl_window_surface(w->window);
            VkLayer *layer = nullptr;
            if (parent && mime_wl_subcompositor() &&
                ((layer = find_layer(w, a->source)) || (layer = make_layer(w, parent, a->source, a->area, a->order)))) {
                layer->users++;
                a->native.display = mime_wl_display();
                a->native.surface = layer->surface;
                a->native.viewport = layer->viewport;
                a->native.subsurface = true;
                a->ok = true;
            }
            if (a->ok) {
                w->vk = true;
                update_pixel_size(w);
            }
        }
        pthread_mutex_unlock(&g_windows_lock);
    }
    pthread_mutex_lock(&a->lock);
    a->done = true;
    bool late = a->abandoned && a->ok;
    pthread_cond_signal(&a->cond);
    pthread_mutex_unlock(&a->lock);
    if (late) {
        pthread_mutex_lock(&g_windows_lock);
        UiWindow *w = find_window(a->id);
        if (w) {
            VkLayer *layer = find_layer(w, a->source);
            if (layer && layer->users > 0)
                layer->users--;
        }
        pthread_mutex_unlock(&g_windows_lock);
    }
    vk_attach_put(a);
}

bool mime_ui_vk_attach(uint32_t id, uint32_t source, MimeRect area, uint32_t order, MimeUiNative *native)
{
    if (!g_video)
        return false;
    VkAttach *a = calloc(1, sizeof(*a));
    if (!a)
        return false;
    *a = (VkAttach){.id = id, .source = source, .order = order, .area = area};
    atomic_init(&a->refs, 2);
    pthread_mutex_init(&a->lock, nullptr);
    pthread_cond_init(&a->cond, nullptr);
    if (!mime_ui_call_main(attach_main, a)) {
        vk_attach_put(a);
        vk_attach_put(a);
        return false;
    }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 5;
    pthread_mutex_lock(&a->lock);
    while (!a->done && pthread_cond_timedwait(&a->cond, &a->lock, &ts) == 0)
        ;
    bool done = a->done, ok = a->ok;
    if (done && ok && native)
        *native = a->native;
    if (!done)
        a->abandoned = true;
    pthread_mutex_unlock(&a->lock);
    vk_attach_put(a);
    return done && ok;
}

typedef struct VkDetach {
    uint32_t id, source;
} VkDetach;

static void detach_main(void *arg)
{
    VkDetach *d = arg;
    pthread_mutex_lock(&g_windows_lock);
    UiWindow *w = find_window(d->id);
    bool wait = false;
    if (w && w->vk) {
        VkLayer *layer = find_layer(w, d->source);
        if (layer && layer->users > 1) {
            layer->users--;
            pthread_mutex_unlock(&g_windows_lock);
            free(d);
            return;
        }
        if (layer)
            destroy_layer(w, layer);
        if (!has_layers(w)) {
            w->vk = false;
            mark_dirty(w);
        } else {
            restack_layers(w);
        }
    }
    pthread_mutex_unlock(&g_windows_lock);
    if (w && w->shown)
        draw(w);
    free(d);
}

void mime_ui_vk_detach(uint32_t id, uint32_t source)
{
    VkDetach *d = malloc(sizeof(*d));
    if (!d)
        return;
    *d = (VkDetach){id, source};
    on_main(detach_main, d);
}

typedef struct VkPlace {
    uint32_t id, source, order;
    MimeRect area;
} VkPlace;

static void place_main(void *arg)
{
    VkPlace *p = arg;
    pthread_mutex_lock(&g_windows_lock);
    UiWindow *w = find_window(p->id);
    VkLayer *layer = w && w->vk ? find_layer(w, p->source) : nullptr;
    if (layer)
        place_layer(w, layer, p->area, p->order);
    pthread_mutex_unlock(&g_windows_lock);
    free(p);
}

/* the area of a layer over the window: what shows of it. */
static MimeRect area_over(const MimeUiPlace *place)
{
    return rect_empty(place->visible) ? (MimeRect){} : place->visible;
}

bool mime_ui_vk_frame(uint32_t id, uint32_t source, const MimeUiPlace *place, MimeRect image, MimeUiFrame *frame)
{
    (void)image;
    pthread_mutex_lock(&g_windows_lock);
    UiWindow *w = find_window(id);
    if (!w || !w->vk) {
        pthread_mutex_unlock(&g_windows_lock);
        return false;
    }
    pthread_mutex_lock(&w->lock);
    pthread_mutex_unlock(&g_windows_lock);
    frame->host = host_part(&w->config);
    frame->visible = visible_part(&w->config);
    frame->opaque = (MimeRect){};
    /* guest window bounds in host pixels. */
    Fit fit = window_fit(w);
    double density = w->logical_width > 0 ? (double)w->pixel_width / w->logical_width : 1.0;
    frame->scale = fit.scale * density;
    frame->origin_x = fit.x * density;
    frame->origin_y = fit.y * density;
    frame->surface_width = (w->gdi_valid || w->pixels) ? w->width : 0;
    frame->surface_height = (w->gdi_valid || w->pixels) ? w->height : 0;
    frame->shown = w->shown && !(w->config.flags & MIME_WIN_MINIMIZED);
    frame->subsurface = true;
    MimeRect area = area_over(place);
    frame->client = physical_rect(w, place->client);
    frame->area = physical_rect(w, area);
    VkLayer *layer = find_layer(w, source);
    if (!layer) {
        pthread_mutex_unlock(&w->lock);
        return false;
    }
    frame->serial = ++layer->frames;
    /* the layer's area at the window's density. */
    MimeRect r = client_in_window(w, area);
    frame->pixel_width = (uint32_t)MIME_MAX(lround((r.right - r.left) * density), 0);
    frame->pixel_height = (uint32_t)MIME_MAX(lround((r.bottom - r.top) * density), 0);
    bool moved = memcmp(&r, &layer->place, sizeof(r)) != 0 || layer->order != place->order;
    /* the size the display shows the buffer at is state of the surface, and lands with the buffer. */
    if (layer->viewport && frame->pixel_width && frame->pixel_height && r.right > r.left && r.bottom > r.top) {
        layer->next_at[0] = r.left;
        layer->next_at[1] = r.top;
        layer->next_size[0] = r.right - r.left;
        layer->next_size[1] = r.bottom - r.top;
        layer->next_pixels[0] = (int32_t)frame->pixel_width;
        layer->next_pixels[1] = (int32_t)frame->pixel_height;
        layer->next_buf[0] = place->buf_width;
        layer->next_buf[1] = place->buf_height;
        layer->next_src[0] = place->src_width;
        layer->next_src[1] = place->src_height;
        frame->landing = w;
    }
    pthread_mutex_unlock(&w->lock);
    if (moved) {
        VkPlace *p = malloc(sizeof(*p));
        if (p) {
            *p = (VkPlace){id, source, place->order, area};
            on_main(place_main, p);
        }
    }
    return true;
}

void mime_ui_vk_place(uint32_t id, uint32_t source, const MimeUiPlace *place)
{
    if (!g_video)
        return;
    pthread_mutex_lock(&g_windows_lock);
    UiWindow *w = find_window(id);
    if (!w || !w->vk) {
        pthread_mutex_unlock(&g_windows_lock);
        return;
    }
    pthread_mutex_lock(&w->lock);
    pthread_mutex_unlock(&g_windows_lock);
    VkLayer *l = find_layer(w, source);
    MimeRect area = area_over(place);
    bool moved = false;
    if (l) {
        if (place->buf_width > 0 && place->buf_height > 0) {
            l->next_buf[0] = place->buf_width;
            l->next_buf[1] = place->buf_height;
            l->next_src[0] = place->src_width;
            l->next_src[1] = place->src_height;
        }
        MimeRect r = client_in_window(w, area);
        moved = memcmp(&r, &l->place, sizeof(r)) != 0 || l->order != place->order;
    }
    pthread_mutex_unlock(&w->lock);
    if (moved) {
        VkPlace *p = malloc(sizeof(*p));
        if (p) {
            *p = (VkPlace){id, source, place->order, area};
            on_main(place_main, p);
        }
    }
}

/*
 * the size the display shows the buffer of a layer at, and the part of it, are state of its surface that lands with
 * the buffer. the window of a frame that is late may be smaller by now than the one the guest made it for.
 */
bool mime_ui_vk_landing(const MimeUiFrame *frame, uint32_t source)
{
    UiWindow *w = frame->landing;
    if (!w)
        return false;
    pthread_mutex_lock(&w->lock);
    VkLayer *l = w->vk ? find_layer(w, source) : nullptr;
    if (!l || !l->viewport || frame->serial != l->frames) {
        pthread_mutex_unlock(&w->lock);
        return false;
    }
    int32_t want[2];
    bool cut = layer_cut(w, l->next_at[0], l->next_at[1], l->next_size, want);
    apply_layer_viewport(l->viewport, l->next_size, want, cut, l->next_pixels, l->next_buf, l->next_src);
    memcpy(l->have_at, l->next_at, sizeof(l->have_at));
    memcpy(l->have_size, l->next_size, sizeof(l->have_size));
    memcpy(l->have_pixels, l->next_pixels, sizeof(l->have_pixels));
    memcpy(l->have_buf, l->next_buf, sizeof(l->have_buf));
    memcpy(l->have_src, l->next_src, sizeof(l->have_src));
    l->cut_size[0] = cut ? want[0] : 0;
    l->cut_size[1] = cut ? want[1] : 0;
    return true;
}

void mime_ui_vk_landed(const MimeUiFrame *frame)
{
    UiWindow *w = frame->landing;
    pthread_mutex_unlock(&w->lock);
}

void mime_ui_vk_clear_surface(uint32_t id, uint32_t source)
{
    if (!g_video)
        return;
    pthread_mutex_lock(&g_windows_lock);
    UiWindow *w = find_window(id);
    if (!w || !w->vk) {
        pthread_mutex_unlock(&g_windows_lock);
        return;
    }
    pthread_mutex_lock(&w->lock);
    pthread_mutex_unlock(&g_windows_lock);
    VkLayer *l = find_layer(w, source);
    bool cleared = false;
    if (l && l->surface) {
        clear_layer_locked(l);
        cleared = true;
    }
    pthread_mutex_unlock(&w->lock);
    if (cleared && mime_wl_display())
        wl_display_flush(mime_wl_display());
}

void mime_ui_vk_shown(uint32_t id, uint32_t source, uint32_t serial, bool shown)
{
    (void)id;
    (void)source;
    (void)serial;
    (void)shown;
}

/* a window always presents through layers here, so none draws the frame of its window itself. */
bool mime_ui_vk_copy(uint32_t id, uint8_t *dst, uint32_t width, uint32_t height, MimeRect *dirty)
{
    return false;
}

/* ------------------------------------------------------------------ cursor. */

static void cursor_main(void *arg)
{
    uint32_t c = (uint32_t)(uintptr_t)arg;
    if (c == g_cursor)
        return;
    g_cursor = c;
    /* MIME_CURSOR_HIDDEN and past it hide the cursor. */
    mime_wl_cursor_set(nullptr, c);
}

void mime_ui_set_cursor(uint32_t cursor)
{
    on_main(cursor_main, (void *)(uintptr_t)cursor);
}

typedef struct CursorThemeUpdate {
  char theme[128];
  int size;
} CursorThemeUpdate;

static void cursor_theme_main(void *arg) {
  CursorThemeUpdate *u = arg;
  mime_wl_cursor_theme_changed(u->theme, u->size);
  free(u);
}

void mime_ui_cursor_theme_changed(const char *theme, int size) {
  CursorThemeUpdate *u = calloc(1, sizeof(*u));

  if (!u) {
    return;
  }

  if (theme && theme[0]) {
    mime_strlcpy(u->theme, theme, sizeof(u->theme));
  }

  u->size = size;
  on_main(cursor_theme_main, u);
}

typedef struct CursorImage {
    uint32_t width, height, hot_x, hot_y, dpi;
    uint64_t hash;
    uint8_t pixels[];
} CursorImage;

/* programs switch between a few cursors of their own on every move, so the last ones made are kept. */
static struct {
    uint64_t hash;
    MimeWlCursor *cursor;
    uint64_t used;
} g_image_cursors[16];
static uint64_t g_image_cursor_clock;

static void cursor_image_main(void *arg)
{
    CursorImage *image = arg;
    int slot = 0;
    for (int i = 0; i < (int)MIME_ARRAY_COUNT(g_image_cursors); i++) {
        if (g_image_cursors[i].cursor && g_image_cursors[i].hash == image->hash) {
            slot = i;
            goto show;
        }
        if (g_image_cursors[i].used < g_image_cursors[slot].used)
            slot = i;
    }
    /* the compositor sizes a cursor in points: the image of a guest that is scaled is the sharp one of a smaller cursor. */
    MimeWlCursor *cursor = mime_wl_cursor_create(image->pixels, (int)image->width, (int)image->height, (int)image->hot_x,
                                                 (int)image->hot_y, image->dpi / 96.0);
    if (!cursor) {
        free(image);
        cursor_main((void *)(uintptr_t)MIME_CURSOR_ARROW);
        return;
    }
    MimeWlCursor *old = g_image_cursors[slot].cursor;
    g_image_cursors[slot].cursor = cursor;
    g_image_cursors[slot].hash = image->hash;
    mime_wl_cursor_set(cursor, 0);
    mime_wl_cursor_destroy(old);
show:
    free(image);
    g_image_cursors[slot].used = ++g_image_cursor_clock;
    g_cursor = UINT32_MAX;
    mime_wl_cursor_set(g_image_cursors[slot].cursor, 0);
}

void mime_ui_set_cursor_image(const void *pixels, uint32_t width, uint32_t height, uint32_t stride, uint32_t hot_x,
                              uint32_t hot_y, uint32_t dpi)
{
    if (!g_video)
        return;
    CursorImage *image = mime_xmalloc(sizeof(*image) + (size_t)width * height * 4);
    *image = (CursorImage){.width = width, .height = height, .hot_x = hot_x, .hot_y = hot_y, .dpi = dpi ? dpi : 96};
    uint64_t hash = 1469598103934665603ull ^ width ^ (uint64_t)height << 16 ^ (uint64_t)hot_x << 32 ^ (uint64_t)hot_y << 48;
    for (uint32_t y = 0; y < height; y++) {
        uint8_t *row = image->pixels + (size_t)y * width * 4;
        memcpy(row, (const uint8_t *)pixels + (size_t)y * stride, (size_t)width * 4);
        for (uint32_t x = 0; x < width * 4; x++)
            hash = (hash ^ row[x]) * 1099511628211ull;
    }
    image->hash = hash ^ dpi;
    on_main(cursor_image_main, image);
}

typedef struct PointerCall {
    uint32_t mode, window_id;
    MimeRect rect;
} PointerCall;

static void pointer_main(void *arg)
{
    PointerCall *c = arg;
    static uint32_t held;
    UiWindow *w = find_window(c->window_id), *before = held ? find_window(held) : nullptr;
    MimeWlWindow *window = w && c->mode != MIME_POINTER_FREE ? w->window : nullptr;
    if (before && before->window && before->window != window) {
        mime_wl_pointer_lock(before->window, false);
        mime_wl_pointer_confine(before->window, nullptr);
    }
    held = window ? w->id : 0;
    if (window) {
        mime_wl_pointer_lock(window, c->mode == MIME_POINTER_RELATIVE);
        if (c->mode == MIME_POINTER_CONFINED) {
            MimeRect host = host_part(&w->config);
            Fit fit = window_fit(w);
            double left = fit.x + (c->rect.left - w->config.rect.left - host.left) * fit.scale;
            double top = fit.y + (c->rect.top - w->config.rect.top - host.top) * fit.scale;
            int width = (int)floor((c->rect.right - c->rect.left) * fit.scale);
            int height = (int)floor((c->rect.bottom - c->rect.top) * fit.scale);
            MimeRect r = {(int)ceil(left), (int)ceil(top), (int)ceil(left) + width, (int)ceil(top) + height};
            mime_wl_pointer_confine(window, width > 0 && height > 0 ? &r : nullptr);
        } else {
            mime_wl_pointer_confine(window, nullptr);
        }
    }
    free(c);
}

void mime_ui_pointer(uint32_t mode, uint32_t window_id, const MimeRect *rect)
{
    PointerCall *c = malloc(sizeof(*c));
    if (!c)
        return;
    *c = (PointerCall){mode, window_id, *rect};
    if (!g_video) {
        free(c);
        return;
    }
    on_main(pointer_main, c);
}

void mime_ui_beep(uint32_t type)
{
}

/* a new ramp shows on every window drawn here at once; swapchains take it at their next present. */
static void regrade_main(void *arg)
{
    for (int i = 0; i < MAX_WINDOWS; i++) {
        UiWindow *w = &g_windows[i];
        if (!w->used || !w->window || (!w->gdi_valid && !w->pixels) || !w->shown)
            continue;
        mark_dirty(w);
        draw(w);
    }
}

void mime_ui_gamma(const uint16_t *ramp)
{
    mime_gamma_set(ramp);
    if (g_video)
        on_main(regrade_main, nullptr);
}

static void report_size(UiWindow *w);

static void size_recheck_main(void *arg)
{
    UiWindow *w = find_window((uint32_t)(uintptr_t)arg);
    if (w) {
        w->size_recheck = false;
        report_size(w);
    }
}

/*
 * reports compositor-initiated maximization, tiling and interactive resizing. ignores events that echo a
 * guest size request.
 */
static void report_size(UiWindow *w)
{
    if (!w->window || w->popup || w->fullscreen || !w->configured || !w->shown || w->bogus_size)
        return;
    uint64_t now = now_ms();
    int logical_w, logical_h;
    mime_wl_window_get_told(w->window, &logical_w, &logical_h);
    bool interactive = w->interactive_until > now;
    if (!w->maximized && !interactive) {
        if (logical_w == w->want_w && logical_h == w->want_h)
            return;
        /* this may predate the guest request; check again after the request has had time to complete. */
        if (now - w->want_ms < 250) {
            if (!w->size_recheck) {
                w->size_recheck = true;
                mime_wl_timer(260, size_recheck_main, (void *)(uintptr_t)w->id);
            }
            return;
        }
    }
    if (interactive)
        w->interactive_until = now + 500;
    MimeRect host = host_part(&w->config);
    double scale = config_scale(&w->config);
    int32_t width = (int32_t)lround(logical_w * scale), height = (int32_t)lround(logical_h * scale);
    /*
     * a tiling compositor goes below the smallest size the program accepts. the guest gets the smallest size of the
     * same shape, which the fit shows over the whole host window.
     */
    int32_t min_w = w->config.min_width - (w->config.rect.right - w->config.rect.left - (host.right - host.left));
    int32_t min_h = w->config.min_height - (w->config.rect.bottom - w->config.rect.top - (host.bottom - host.top));
    if (w->config.min_width <= 0)
        min_w = 0;
    if (w->config.min_height <= 0)
        min_h = 0;
    if (width > 0 && height > 0 && (width < min_w || height < min_h)) {
        double grow = fmax((double)min_w / width, (double)min_h / height);
        width = MIME_MAX(min_w, (int32_t)lround(width * grow));
        height = MIME_MAX(min_h, (int32_t)lround(height * grow));
    }
    if (abs(width - (host.right - host.left)) <= 1 && abs(height - (host.bottom - host.top)) <= 1)
        return;
    w->size_answered = false;
    MimeInputEvent ev = {.type = MIME_INPUT_WINDOW_SIZE, .window_id = w->id, .width = width, .height = height};
    emit(&ev);
}

/* tells the guest which monitor a window is on, as the compositor shows it. */
static void report_window_display(UiWindow *w, uint32_t display)
{
    if (w->popup || !display || w->display == display)
        return;
    int index = monitor_index(display);
    if (index < 0)
        return;
    w->display = display;
    MimeInputEvent ev = {.type = MIME_INPUT_WINDOW_DISPLAY, .window_id = w->id, .x = index};
    emit(&ev);
}

/* tells the guest of the displays when they are no longer what it knows. */
static void displays_changed(void *arg)
{
    MimeDisplayInfo before = g_display;
    HostMonitor old[MIME_MAX_MONITORS];
    pthread_mutex_lock(&g_monitor_lock);
    uint32_t old_count = g_monitor_count;
    memcpy(old, g_monitors, sizeof(old));
    pthread_mutex_unlock(&g_monitor_lock);
    update_display();
    bool changed = memcmp(&before, &g_display, sizeof(before)) != 0 || old_count != g_monitor_count;
    for (uint32_t i = 0; !changed && i < old_count; i++)
        changed = old[i].id != g_monitors[i].id || memcmp(&old[i].info, &g_monitors[i].info, sizeof(MimeMonitor));
    if (changed) {
        MimeInputEvent ev = {.type = MIME_INPUT_DISPLAY, .x = (int32_t)g_display.width,
                             .y = (int32_t)g_display.height};
        emit(&ev);
        /* the indices of the windows' displays moved with the list. */
        for (int i = 0; i < MAX_WINDOWS; i++) {
            UiWindow *w = &g_windows[i];
            if (w->used && w->window && w->shown && !w->popup) {
                w->display = 0;
                report_window_display(w, mime_wl_window_output(w->window));
            }
        }
    }
}

/* ------------------------------------------------------------------ what the compositor tells. */

static uint64_t g_events;

/* an empty composition followed by no other text means cancellation, and an alt character waits for text too. */
static void before_event(bool text, bool editing)
{
    g_events++;
    if (!text && !editing)
        mime_ime_flush();
    if (text)
        g_alt_char_pending = false;
    else
        alt_char_flush();
}

static void on_key(MimeWlWindow *window, uint32_t key, bool down, bool repeat)
{
    before_event(false, false);
    if (!g_layout_known)
        update_layout();
    UiWindow *w = ui_of(window);
    if (w)
        emit_key(w, key, down, repeat);
}

static void on_keymap(void)
{
    update_layout();
}

static void on_text(MimeWlWindow *window, const char *text)
{
    before_event(true, false);
    UiWindow *w = ui_of(window);
    if (w && !mime_ime_commit(w->id, text))
        emit_text(w, text);
}

static void on_editing(MimeWlWindow *window, const char *text, int start, int length)
{
    before_event(false, true);
    UiWindow *w = ui_of(window);
    if (w)
        mime_ime_editing(w->id, text, start, length);
}

static void on_motion(MimeWlWindow *window, double x, double y, double dx, double dy)
{
    before_event(false, false);
    if (g_drag_window)
        drag_pointer_back();
    UiWindow *w = ui_of(window);
    if (w)
        emit_motion(w, x, y, dx, dy);
}

static void on_button(MimeWlWindow *window, double x, double y, uint32_t button, bool down)
{
    before_event(false, false);
    if (g_drag_window)
        drag_pointer_back();
    UiWindow *w = ui_of(window);
    uint32_t which = mouse_button(button);
    if (w && which)
        emit_mouse(w, x, y, down ? MIME_INPUT_MOUSE_DOWN : MIME_INPUT_MOUSE_UP, which);
}

static void on_wheel(MimeWlWindow *window, double x, double y, double wx, double wy)
{
    before_event(false, false);
    UiWindow *w = ui_of(window);
    if (w)
        emit_wheel(w, x, y, wx, wy);
}

static void on_leave(MimeWlWindow *window)
{
    before_event(false, false);
    UiWindow *w = ui_of(window);
    if (w) {
        MimeInputEvent ev = {.type = MIME_INPUT_MOUSE_LEAVE, .window_id = w->id};
        emit(&ev);
    }
}

static void on_focus(MimeWlWindow *window, bool gained)
{
    before_event(false, false);
    UiWindow *w = ui_of(window);
    /* a popup that grabs the keyboard takes it from its owner without the guest's window losing the activation. */
    if (!w || w->popup || (!gained && has_open_popup(w)))
        return;
    MimeInputEvent ev = {.type = MIME_INPUT_WINDOW_FOCUS, .window_id = w->id, .x = gained};
    emit(&ev);
    /* the input method of the window that has the keyboard needs to know where text is entered. */
    if (gained)
        apply_window_text_area(w);
}

static void on_close(MimeWlWindow *window)
{
    before_event(false, false);
    UiWindow *w = ui_of(window);
    if (w) {
        MimeInputEvent ev = {.type = MIME_INPUT_WINDOW_CLOSE, .window_id = w->id};
        emit(&ev);
    }
}

static void on_restored(UiWindow *w)
{
    if (w->config.flags & MIME_WIN_MINIMIZED) {
        request_window_state(w, 9);
    } else if (w->maximized && !mime_wl_window_maximized(w->window)) {
        /* the compositor took the window out of the maximized state, as it does when it is dragged. */
        w->maximized = false;
        if (w->config.flags & MIME_WIN_MAXIMIZED) {
            request_window_state(w, 9);
        } else if (!w->popup && !w->fullscreen) {
            /* the guest restored it. kwin leaves the size of a window it restores to the client. */
            MimeRect host = host_part(&w->config);
            double scale = config_scale(&w->config);
            w->want_w = MIME_MAX(1, (int)lround((host.right - host.left) / scale));
            w->want_h = MIME_MAX(1, (int)lround((host.bottom - host.top) / scale));
            w->want_ms = now_ms();
            mime_wl_window_size(w->window, w->want_w, w->want_h);
        }
    }
}

static void on_fullscreen(UiWindow *w, bool enter)
{
    /* report compositor changes, skipping echoes of guest requests. */
    if (w->popup || w->fullscreen == enter || now_ms() - w->fullscreen_ms <= 500)
        return;
    w->fullscreen = enter;
    reapply_text_area(w);
    MimeInputEvent ev = {.type = MIME_INPUT_WINDOW_FULLSCREEN, .window_id = w->id, .flags = enter};
    MimeRect rect = {0, 0, 0, 0};
    if (enter) {
        uint32_t display = mime_wl_window_output(w->window);
        pthread_mutex_lock(&g_monitor_lock);
        for (uint32_t i = 0; i < g_monitor_count; i++)
            if (g_monitors[i].id == display)
                rect = g_monitors[i].info.rect;
        pthread_mutex_unlock(&g_monitor_lock);
        if (rect.right <= rect.left)
            rect = (MimeRect){0, 0, (int32_t)g_display.width, (int32_t)g_display.height};
    }
    ev.x = rect.left;
    ev.y = rect.top;
    ev.width = rect.right - rect.left;
    ev.height = rect.bottom - rect.top;
    emit(&ev);
}

static void on_state(MimeWlWindow *window, MimeWlState state)
{
    before_event(false, false);
    UiWindow *w = ui_of(window);
    if (!w)
        return;
    switch (state) {
    case MIME_WL_MINIMIZED:
        if (!(w->config.flags & MIME_WIN_MINIMIZED))
            request_window_state(w, 6);
        break;
    case MIME_WL_RESTORED:
        on_restored(w);
        break;
    case MIME_WL_RESIZE_ENDED:
        drag_ended(w);
        break;
    case MIME_WL_MAXIMIZED:
        /*
         * a window nobody maximized, called so as it opens or as it leaves the whole screen: the compositor says it of
         * every window.
         */
        if (!w->popup && !w->maximized && !(w->config.flags & MIME_WIN_MAXIMIZED) &&
            (now_ms() - w->shown_ms < 1000 || now_ms() - w->fullscreen_ms < 1000))
            w->says_maximized = g_says_maximized = true;
        if (!w->popup && !w->says_maximized) {
            w->maximized = true;
            if (!(w->config.flags & MIME_WIN_MAXIMIZED) && !w->fullscreen)
                request_window_state(w, 3);
        }
        break;
    case MIME_WL_FULLSCREEN_ENTERED:
    case MIME_WL_FULLSCREEN_LEFT:
        on_fullscreen(w, state == MIME_WL_FULLSCREEN_ENTERED);
        break;
    }
}

static void on_resized(MimeWlWindow *window, bool sized)
{
    before_event(false, false);
    UiWindow *w = ui_of(window);
    if (!w)
        return;
    update_pixel_size(w);
    if (sized) {
        report_size(w);
        reapply_text_area(w);
    }
    if (w->shown)
        draw(w);
}

static void on_redraw(MimeWlWindow *window)
{
    UiWindow *w = ui_of(window);
    if (w && w->shown)
        draw(w);
}

static void on_output(MimeWlWindow *window, uint32_t output)
{
    before_event(false, false);
    UiWindow *w = ui_of(window);
    if (w)
        report_window_display(w, output);
}

static void on_outputs(bool listed)
{
    before_event(false, false);
    if (listed)
        mime_color_forget();
    displays_changed(nullptr);
}

/* ------------------------------------------------------------------ main loop. */

void mime_ui_init(MimeUiInputSink sink, void *ctx)
{
    g_sink = sink;
    g_sink_ctx = ctx;
    g_main_thread = pthread_self();
    static const MimeWlHandlers handlers = {
        .key = on_key,       .keymap = on_keymap, .text = on_text,     .editing = on_editing, .motion = on_motion,
        .button = on_button, .wheel = on_wheel,   .leave = on_leave,   .focus = on_focus,     .close = on_close,
        .state = on_state,   .resized = on_resized, .redraw = on_redraw, .output = on_output, .outputs = on_outputs,
    };
    if (!mime_wl_init(&handlers)) {
        mime_info("no wayland display: windows are not shown");
        return;
    }
    g_video = true;
    /* seen on a window that opens, which is too late for a program whose first window opens maximized. */
    g_says_maximized = getenv("HYPRLAND_INSTANCE_SIGNATURE") != nullptr;
    mime_color_watch(color_changed);
    update_display();
    update_layout();
    mime_dnd_init();
    mime_clipboard_init();
}

void mime_ui_run(void)
{
    mime_gamepad_start();
    if (!g_video) {
        pthread_mutex_lock(&g_stop_lock);
        while (!g_stop)
            pthread_cond_wait(&g_stop_cond, &g_stop_lock);
        pthread_mutex_unlock(&g_stop_lock);
        mime_presence_shutdown();
        return;
    }
    while (!g_stop) {
        /* defer composition clears and Alt characters until the next event shows whether text follows. */
        int timeout = mime_ime_pending() || g_alt_char_pending ? (g_alt_char_pending ? 10 : 30) : -1;
        uint64_t seen = g_events, began = now_ms();
        if (!mime_wl_wait(timeout)) {
            mime_warn("the compositor closed the connection");
            break;
        }
        if (timeout >= 0 && g_events == seen && now_ms() - began >= (uint64_t)timeout) {
            mime_ime_flush();
            alt_char_flush();
        }
    }
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (g_windows[i].used)
            destroy_host_window(&g_windows[i]);
    mime_presence_shutdown();
    mime_color_stop();
    mime_wl_quit();
}

static void stop_main(void *arg)
{
    g_stop = true;
}

void mime_ui_stop(void)
{
    pthread_mutex_lock(&g_stop_lock);
    g_stop = true;
    pthread_cond_broadcast(&g_stop_cond);
    pthread_mutex_unlock(&g_stop_lock);
    if (g_video)
        mime_wl_post(stop_main, nullptr);
}

/* macOS uses this entry for per-program app bundles; Linux needs no companion processes. */
int mime_app_proxy_main(int argc, char **argv)
{
    return -1;
}

/* vkwsi.c supplies this entry without exposing Vulkan headers here. */
bool mvk_wsi_readback(uint32_t window, uint32_t source, void *pixels, uint32_t capacity_width, uint32_t capacity_height,
                      uint32_t stride, uint32_t *width, uint32_t *height, MimeRect *client, uint64_t *serial,
                      uint32_t *flags);

bool mime_ui_window_readback(MimeWinReadback *r, void *pixels)
{
    return mvk_wsi_readback(r->window_id, r->source, pixels, r->capacity_width, r->capacity_height, r->stride, &r->width,
                            &r->height, &r->client, &r->serial, &r->flags);
}
