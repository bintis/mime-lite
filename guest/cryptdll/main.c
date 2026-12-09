/*
 * cryptdll.dll: Windows MD5Init / MD5Update / MD5Final (ABI-compatible MD5_CTX with digest at offset 0x58).
 */
#include <mime/win32/winbase.h>
#include <crypto/crypto.h>
#include <rtl.h>

typedef struct _MD5_CTX {
    ULONG i[2];
    ULONG buf[4];
    BYTE in[64];
    BYTE digest[16];
} MD5_CTX;

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved)
{
    return TRUE;
}

static void ctx_to_mime(const MD5_CTX *src, MimeHashCtx *dst)
{
    memset(dst, 0, sizeof(*dst));
    dst->c32.h[0] = src->buf[0];
    dst->c32.h[1] = src->buf[1];
    dst->c32.h[2] = src->buf[2];
    dst->c32.h[3] = src->buf[3];
    UINT64 bits = ((UINT64)src->i[1] << 32) | src->i[0];
    dst->c32.count = bits >> 3;
    dst->c32.used = (uint32_t)(dst->c32.count & 63);
    memcpy(dst->c32.buf, src->in, 64);
}

static void mime_to_ctx(const MimeHashCtx *src, MD5_CTX *dst)
{
    dst->buf[0] = src->c32.h[0];
    dst->buf[1] = src->c32.h[1];
    dst->buf[2] = src->c32.h[2];
    dst->buf[3] = src->c32.h[3];
    UINT64 bits = src->c32.count << 3;
    dst->i[0] = (ULONG)(bits & 0xFFFFFFFFu);
    dst->i[1] = (ULONG)(bits >> 32);
    memcpy(dst->in, src->c32.buf, 64);
}

DECLSPEC_EXPORT void WINAPI MD5Init(MD5_CTX *ctx)
{
    if (!ctx)
        return;
    MimeHashCtx m;
    mime_md5.init(&m);
    memset(ctx, 0, sizeof(*ctx));
    mime_to_ctx(&m, ctx);
}

DECLSPEC_EXPORT void WINAPI MD5Update(MD5_CTX *ctx, const BYTE *input, ULONG len)
{
    if (!ctx || (!input && len))
        return;
    MimeHashCtx m;
    ctx_to_mime(ctx, &m);
    mime_md5.update(&m, input, len);
    mime_to_ctx(&m, ctx);
}

DECLSPEC_EXPORT void WINAPI MD5Final(MD5_CTX *ctx)
{
    if (!ctx)
        return;
    MimeHashCtx m;
    ctx_to_mime(ctx, &m);
    mime_md5.final(&m, ctx->digest);
    mime_to_ctx(&m, ctx);
}
