/* Bounds-checked views over Windows ACL/ACE bytes, shared with the host sanitizer harness. */
#ifndef MIME_ACLVIEW_H
#define MIME_ACLVIEW_H
#include <stdint.h>
#include <stddef.h>

typedef struct MimeAclView {
    const uint8_t *Data;
    uint32_t Length, Offset, Remaining;
} MimeAclView;

static inline uint32_t mime_acl_u16(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static inline int mime_acl_open(const void *data, size_t available, MimeAclView *view)
{
    const uint8_t *p = data;
    if (!p || available < 8 || (p[0] != 2 && p[0] != 4))
        return 0;
    uint32_t length = mime_acl_u16(p + 2);
    if (length < 8 || length > available)
        return 0;
    *view = (MimeAclView){p, length, 8, mime_acl_u16(p + 4)};
    return 1;
}

/* 1: next ACE; 0: end; -1: malformed ACL. */
static inline int mime_acl_next(MimeAclView *view, const uint8_t **ace, uint32_t *length)
{
    if (!view->Remaining)
        return 0;
    if (view->Offset > view->Length || view->Length - view->Offset < 4)
        return -1;
    const uint8_t *p = view->Data + view->Offset;
    uint32_t bytes = mime_acl_u16(p + 2);
    if (bytes < 4 || (bytes & 3) || bytes > view->Length - view->Offset)
        return -1;
    view->Offset += bytes;
    view->Remaining--;
    *ace = p;
    *length = bytes;
    return 1;
}

static inline int mime_acl_sid_ace(const uint8_t *ace, uint32_t length)
{
    return length >= 16 && ace[8] == 1 && ace[9] <= 15 && 16 + 4u * ace[9] <= length;
}
#endif
