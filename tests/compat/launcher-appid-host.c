/* Host unit regression for host/linux/launcher.c per-executable fallback app_id. */
#include "linux/ui_internal.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t g_last_window;
static char g_last_app_id[200];
static int g_app_id_calls;

void mime_ui_window_app_id(uint32_t window, const char *app_id)
{
    g_last_window = window;
    mime_strlcpy(g_last_app_id, app_id, sizeof(g_last_app_id));
    g_app_id_calls++;
}

void mime_ui_window_flash(uint32_t window, uint32_t mode)
{
    (void)window;
    (void)mode;
}

void mime_shell_launcher_update(const MimeLauncherUpdate *update)
{
    (void)update;
}

[[noreturn]] void mime_fatal(const char *fmt, ...)
{
    (void)fmt;
    abort();
}

static uint32_t to_u16(const char *s, uint16_t *out, size_t max_chars)
{
    uint32_t n = 0;
    while (s[n] && n < max_chars) {
        out[n] = (uint8_t)s[n];
        n++;
    }
    return n;
}

static void reset_calls(void)
{
    g_last_window = 0;
    g_last_app_id[0] = 0;
    g_app_id_calls = 0;
}

int main(void)
{
    uint16_t img[512];
    uint32_t len;

    /* 1. Distinct executables without explicit AUMID receive distinct mime.exe.<name> IDs. */
    reset_calls();
    len = to_u16("C:\\Program Files\\Autodesk\\AutoCAD 2026\\acad.exe", img, 512);
    mime_launcher_window_seen(10, 100, img, len);
    assert(g_app_id_calls == 1);
    assert(g_last_window == 10);
    assert(strcmp(g_last_app_id, "mime.exe.acad") == 0);

    /* Repeated config with same image should not re-emit app_id. */
    mime_launcher_window_seen(10, 100, img, len);
    assert(g_app_id_calls == 1);

    reset_calls();
    len = to_u16("C:\\Users\\wwt\\AppData\\Local\\Programs\\QuarkCloudDrive\\quark_cloud_drive.exe", img, 512);
    mime_launcher_window_seen(11, 101, img, len);
    assert(g_app_id_calls == 1);
    assert(strcmp(g_last_app_id, "mime.exe.quark_cloud_drive") == 0);

    reset_calls();
    len = to_u16("C:\\Users\\wwt\\AppData\\Local\\JianyingPro\\Apps\\JianyingPro.exe", img, 512);
    mime_launcher_window_seen(12, 102, img, len);
    assert(g_app_id_calls == 1);
    assert(strcmp(g_last_app_id, "mime.exe.jianyingpro") == 0);

    reset_calls();
    len = to_u16("C:\\Users\\wwt\\AppData\\Local\\Programs\\PvZ2_GE\\PvZ2_GE.exe", img, 512);
    mime_launcher_window_seen(13, 103, img, len);
    assert(g_app_id_calls == 1);
    assert(strcmp(g_last_app_id, "mime.exe.pvz2_ge") == 0);

    /* 2. Delayed image arrival updates an earlier window from "mime" to fallback. */
    reset_calls();
    mime_launcher_window_seen(14, 104, nullptr, 0);
    assert(g_app_id_calls == 0);
    len = to_u16("C:\\Tools\\My App!.EXE", img, 512);
    mime_launcher_window_seen(14, 104, img, len);
    assert(g_app_id_calls == 1);
    assert(strcmp(g_last_app_id, "mime.exe.my-app-") == 0);

    /* 3. Explicit process AUMID overrides fallback ID. */
    reset_calls();
    MimeShellWindow cmd = {
        .op = MIME_SHELL_WINDOW,
        .kind = MIME_SHELL_PROCESS_APPID,
        .process_id = 102,
    };
    to_u16("Bytedance.JianyingPro", cmd.aumid, 128);
    mime_ui_shell_window(&cmd);
    assert(g_app_id_calls == 1);
    assert(g_last_window == 12);
    assert(strcmp(g_last_app_id, "mime.Bytedance.JianyingPro") == 0);

    /* 4. Window and process cleanup prevent stale fallback reuse. */
    mime_launcher_window_gone(10);
    mime_launcher_process_gone(100);
    reset_calls();
    len = to_u16("C:\\Other\\notepad.exe", img, 512);
    mime_launcher_window_seen(10, 100, img, len);
    assert(g_app_id_calls == 1);
    assert(strcmp(g_last_app_id, "mime.exe.notepad") == 0);

    puts("launcher-appid-host PASS");
    return 0;
}
