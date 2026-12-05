#include <errno.h>
#include <linux/input-event-codes.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "virtual-pointer.h"

static struct zwlr_virtual_pointer_manager_v1 *manager;

static void add_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version)
{
    if (!strcmp(interface, zwlr_virtual_pointer_manager_v1_interface.name))
        manager = wl_registry_bind(registry, name, &zwlr_virtual_pointer_manager_v1_interface, 1);
}

static void remove_global(void *data, struct wl_registry *registry, uint32_t name) {}
static const struct wl_registry_listener listeners = {add_global, remove_global};

static uint32_t now(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (uint32_t)(time.tv_sec * 1000 + time.tv_nsec / 1000000);
}

static int move(struct wl_display *display, struct zwlr_virtual_pointer_v1 *pointer, unsigned x, unsigned y)
{
    zwlr_virtual_pointer_v1_motion_absolute(pointer, now(), x, y, 1920, 1080);
    zwlr_virtual_pointer_v1_frame(pointer);
    if (wl_display_roundtrip(display) < 0)
        return 0;
    usleep(17000);
    return 1;
}

int main(void)
{
    const char *name = getenv("WAYLAND_DISPLAY");
    if (!name || name[0] != '/' || !strstr(name, "/mime-9e.") || !strstr(name, "/wayland-"))
        return 1;
    struct wl_display *display = wl_display_connect(name);
    if (!display)
        return 2;
    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &listeners, NULL);
    if (wl_display_roundtrip(display) < 0 || !manager)
        return 3;
    struct zwlr_virtual_pointer_v1 *pointer = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(manager, NULL);
    if (!pointer || !move(display, pointer, 905, 530))
        return 4;
    zwlr_virtual_pointer_v1_button(pointer, now(), BTN_MIDDLE, WL_POINTER_BUTTON_STATE_PRESSED);
    zwlr_virtual_pointer_v1_frame(pointer);
    for (unsigned i = 1; i <= 18; i++)
        if (!move(display, pointer, 905 + i * 11, 530 + i * 6))
            return 5;
    zwlr_virtual_pointer_v1_button(pointer, now(), BTN_MIDDLE, WL_POINTER_BUTTON_STATE_RELEASED);
    zwlr_virtual_pointer_v1_frame(pointer);
    int ok = wl_display_roundtrip(display) >= 0;
    zwlr_virtual_pointer_v1_destroy(pointer);
    zwlr_virtual_pointer_manager_v1_destroy(manager);
    wl_registry_destroy(registry);
    wl_display_disconnect(display);
    return ok ? 0 : 6;
}
