#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "../../guest/lib/aclview.h"

static unsigned random_state = 0xB0162026;
static unsigned next(void)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    return random_state ^= random_state << 5;
}
int main(void)
{
    unsigned accepted = 0, rejected = 0;
    for (unsigned round = 0; round < 1000000; round++) {
        size_t size = next() % 512;
        unsigned char *data = malloc(size ? size : 1);
        for (size_t i = 0; i < size; i++) data[i] = (unsigned char)next();
        if (size >= 8 && (round & 1)) {
            data[0] = (round & 2) ? 2 : 4;
            data[2] = size & 255; data[3] = size >> 8;
            data[4] = next() % 16; data[5] = 0;
        }
        MimeAclView view;
        if (mime_acl_open(data, size, &view)) {
            const uint8_t *ace;
            uint32_t length;
            unsigned count = 0;
            int result;
            while ((result = mime_acl_next(&view, &ace, &length)) > 0) {
                assert(ace >= data && (size_t)(ace - data) <= size);
                assert(length <= size - (size_t)(ace - data));
                if (mime_acl_sid_ace(ace, length))
                    assert(16u + ace[9] * 4u <= length);
                assert(++count <= 0xFFFF);
            }
            if (!result) accepted++; else rejected++;
        } else rejected++;
        free(data);
    }
    /* Header-only ACLs with an ACE count must fail before touching an ACE header. */
    for (unsigned length = 8; length < 24; length++) {
        uint8_t *data = calloc(1, length);
        data[0] = 2; data[2] = length; data[4] = 1;
        MimeAclView view; const uint8_t *ace; uint32_t bytes;
        assert(mime_acl_open(data, length, &view));
        assert(mime_acl_next(&view, &ace, &bytes) == -1);
        free(data);
    }
    printf("PASS ACL boundary fuzz: %u accepted, %u rejected; 1000000 inputs; no sanitizer findings\n",accepted,rejected);
    return 0;
}
