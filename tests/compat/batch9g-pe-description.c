#include "../../host/ui/pe_icon.c"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static size_t node(uint8_t *b, const char *k, const uint8_t *v, size_t vn,
                   int text, const uint8_t *child, size_t cn) {
  size_t p = 6;
  write16(b + 2, text ? vn / 2 : vn);
  write16(b + 4, text);
  for (; *k; k++, p += 2)
    write16(b + p, *k);
  write16(b + p, 0);
  p = (p + 5) & ~3u;
  if (vn)
    memcpy(b + p, v, vn);
  p += vn;
  p = (p + 3) & ~3u;
  if (cn)
    memcpy(b + p, child, cn);
  p += cn;
  write16(b, p);
  return p;
}
int main(int argc, char **argv) {
  uint16_t out[128];
  uint8_t leaf[512] = {0}, lang[1024] = {0}, strings[2048] = {0},
          root[4096] = {0};
  uint16_t text[] = {'T', 'e', 's', 't', ' ', 0x4e2d, 0};
  size_t n =
      node(leaf, "FileDescription", (uint8_t *)text, sizeof(text), 1, 0, 0);
  size_t m = node(lang, "080404b0", 0, 0, 1, leaf, n);
  size_t z = node(strings, "StringFileInfo", 0, 0, 1, lang, m);
  size_t r = node(root, "VS_VERSION_INFO", 0, 0, 0, strings, z);
  assert(version_find(root, r, 0, out, 128));
  assert(out[5] == 0x4e2d);
  for (size_t i = 0; i < r; i++) {
    memset(out, 0x55, sizeof(out));
    assert(!version_find(root, i, 0, out, 128));
  }
  write16(leaf + 2, 65535);
  assert(!version_find(leaf, n, 3, out, 128));
  assert(!mime_pe_description(0, 0, out, 128));
  assert(!mime_pe_description(root, r, 0, 0));
  for (int i = 1; i < argc; i++) {
    assert(mime_pe_description_read(argv[i], out, 128));
    printf("PASS PE description %s\n", argv[i]);
  }
  puts("PE DESCRIPTION SANITIZER PASS");
}
