#include "rom.h"

#include <pthread.h>
#include <strings.h>

#define HOST_ROM_SLOTS 16384u

static uint32_t g_rom_table[HOST_ROM_SLOTS];
static bool g_rom_indexed;
static pthread_once_t g_rom_once = PTHREAD_ONCE_INIT;

static uint32_t rom_hash_str(const char *s)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < 128 && s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 'a' && c <= 'z')
            c -= 32;
        h = (h ^ c) * 16777619u;
    }
    return h;
}

static void rom_build_index(void)
{
    const MimeRomHeader *h = mime_rom_header();
    if (!h || h->count * 2u > HOST_ROM_SLOTS)
        return;
    for (uint32_t i = 0; i < h->count; i++) {
        uint32_t slot = rom_hash_str(h->entries[i].path) & (HOST_ROM_SLOTS - 1u);
        while (g_rom_table[slot])
            slot = (slot + 1u) & (HOST_ROM_SLOTS - 1u);
        g_rom_table[slot] = i + 1u;
    }
    g_rom_indexed = true;
}

const MimeRomEntry *mime_rom_find(const char *path)
{
    const MimeRomHeader *h = mime_rom_header();
    if (!h || !path)
        return nullptr;
    pthread_once(&g_rom_once, rom_build_index);
    if (g_rom_indexed) {
        for (uint32_t slot = rom_hash_str(path) & (HOST_ROM_SLOTS - 1u); g_rom_table[slot];
             slot = (slot + 1u) & (HOST_ROM_SLOTS - 1u)) {
            const MimeRomEntry *e = &h->entries[g_rom_table[slot] - 1u];
            if (strncasecmp(e->path, path, sizeof(e->path)) == 0)
                return e;
        }
        return nullptr;
    }
    for (uint32_t i = 0; i < h->count; i++)
        if (strncasecmp(h->entries[i].path, path, sizeof(h->entries[i].path)) == 0)
            return &h->entries[i];
    return nullptr;
}
