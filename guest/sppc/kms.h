/*
 * MS-KMS v6 client over DCE/RPC TCP (interface 51c82175-844e-4750-b0d8-ec255555bc06 v1.0, opnum 0).
 * Implements the standard KMS v6 AES-128-CBC (with round 4/6/8 byte-0 tweak) and HMAC-SHA256 verification.
 */
#ifndef MIME_SPPC_KMS_H
#define MIME_SPPC_KMS_H

#include <mime/win32/winsock2.h>
#include <mime/win32/ws2tcpip.h>
#include <crypto/crypto.h>

#define SL_E_KMS_COUNT_INSUFFICIENT ((HRESULT)0xC004F038L)
#define SL_E_KMS_SERVER_UNREACHABLE ((HRESULT)0xC004F074L)
#define SL_E_KMS_INVALID_RESPONSE ((HRESULT)0xC004F06CL)

typedef struct SPP_KMS_RESULT {
    WCHAR KmsPid[64];
    DWORD CurrentClientCount;
    DWORD VLActivationInterval;
    DWORD VLRenewalInterval;
} SPP_KMS_RESULT;

/* Standard AES S-Box and inverse S-Box */
static const uint8_t kms_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static const uint8_t kms_rsbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

static uint8_t kms_gf_mul(uint8_t a, uint8_t b)
{
    uint8_t p = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1)
            p ^= a;
        uint8_t hi = a & 0x80;
        a <<= 1;
        if (hi)
            a ^= 0x1b;
        b >>= 1;
    }
    return p;
}

static void kms_aes_expand(uint8_t rk[176])
{
    static const uint8_t v6_key[16] = {0xA9, 0x4A, 0x41, 0x95, 0xE2, 0x01, 0x43, 0x2D,
                                       0x9B, 0xCB, 0x46, 0x04, 0x05, 0xD8, 0x4A, 0x21};
    static const uint8_t rcon[10] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};
    memcpy(rk, v6_key, 16);
    for (int i = 4; i < 44; i++) {
        uint8_t t[4];
        memcpy(t, rk + (i - 1) * 4, 4);
        if ((i & 3) == 0) {
            uint8_t tmp = t[0];
            t[0] = kms_sbox[t[1]] ^ rcon[i / 4 - 1];
            t[1] = kms_sbox[t[2]];
            t[2] = kms_sbox[t[3]];
            t[3] = kms_sbox[tmp];
        }
        for (int j = 0; j < 4; j++)
            rk[i * 4 + j] = rk[(i - 4) * 4 + j] ^ t[j];
    }
    /* KMS v6 round 4/6/8 byte-0 tweak (equivalent to state[0] ^= c before AddRoundKey / InvMixColumns). */
    rk[4 * 16] ^= 0x73;
    rk[6 * 16] ^= 0x09;
    rk[8 * 16] ^= 0xE4;
}

static void kms_aes_enc_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16], t[16];
    for (int i = 0; i < 16; i++)
        s[i] = in[i] ^ rk[i];
    for (int r = 1; r <= 10; r++) {
        for (int i = 0; i < 16; i++)
            s[i] = kms_sbox[s[i]];
        /* ShiftRows */
        t[0]=s[0]; t[1]=s[5]; t[2]=s[10]; t[3]=s[15];
        t[4]=s[4]; t[5]=s[9]; t[6]=s[14]; t[7]=s[3];
        t[8]=s[8]; t[9]=s[13]; t[10]=s[2]; t[11]=s[7];
        t[12]=s[12]; t[13]=s[1]; t[14]=s[6]; t[15]=s[11];
        if (r < 10) {
            for (int c = 0; c < 4; c++) {
                uint8_t a0 = t[c*4+0], a1 = t[c*4+1], a2 = t[c*4+2], a3 = t[c*4+3];
                s[c*4+0] = kms_gf_mul(a0, 2) ^ kms_gf_mul(a1, 3) ^ a2 ^ a3;
                s[c*4+1] = a0 ^ kms_gf_mul(a1, 2) ^ kms_gf_mul(a2, 3) ^ a3;
                s[c*4+2] = a0 ^ a1 ^ kms_gf_mul(a2, 2) ^ kms_gf_mul(a3, 3);
                s[c*4+3] = kms_gf_mul(a0, 3) ^ a1 ^ a2 ^ kms_gf_mul(a3, 2);
            }
        } else {
            memcpy(s, t, 16);
        }
        for (int i = 0; i < 16; i++)
            s[i] ^= rk[r * 16 + i];
    }
    memcpy(out, s, 16);
}

static void kms_aes_dec_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16], t[16];
    for (int i = 0; i < 16; i++)
        s[i] = in[i] ^ rk[10 * 16 + i];
    for (int r = 9; r >= 0; r--) {
        /* InvShiftRows */
        t[0]=s[0]; t[1]=s[13]; t[2]=s[10]; t[3]=s[7];
        t[4]=s[4]; t[5]=s[1];  t[6]=s[14]; t[7]=s[11];
        t[8]=s[8]; t[9]=s[5];  t[10]=s[2]; t[11]=s[15];
        t[12]=s[12]; t[13]=s[9]; t[14]=s[6]; t[15]=s[3];
        for (int i = 0; i < 16; i++)
            s[i] = kms_rsbox[t[i]] ^ rk[r * 16 + i];
        if (r > 0) {
            for (int c = 0; c < 4; c++) {
                uint8_t a0 = s[c*4+0], a1 = s[c*4+1], a2 = s[c*4+2], a3 = s[c*4+3];
                t[c*4+0] = kms_gf_mul(a0, 0x0e) ^ kms_gf_mul(a1, 0x0b) ^ kms_gf_mul(a2, 0x0d) ^ kms_gf_mul(a3, 0x09);
                t[c*4+1] = kms_gf_mul(a0, 0x09) ^ kms_gf_mul(a1, 0x0e) ^ kms_gf_mul(a2, 0x0b) ^ kms_gf_mul(a3, 0x0d);
                t[c*4+2] = kms_gf_mul(a0, 0x0d) ^ kms_gf_mul(a1, 0x09) ^ kms_gf_mul(a2, 0x0e) ^ kms_gf_mul(a3, 0x0b);
                t[c*4+3] = kms_gf_mul(a0, 0x0b) ^ kms_gf_mul(a1, 0x0d) ^ kms_gf_mul(a2, 0x09) ^ kms_gf_mul(a3, 0x0e);
            }
            memcpy(s, t, 16);
        }
    }
    memcpy(out, s, 16);
}

static void kms_cbc_encrypt(const uint8_t rk[176], const uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t len)
{
    uint8_t prev[16];
    memcpy(prev, iv, 16);
    for (size_t off = 0; off < len; off += 16) {
        uint8_t blk[16];
        for (int i = 0; i < 16; i++)
            blk[i] = in[off + i] ^ prev[i];
        kms_aes_enc_block(rk, blk, out + off);
        memcpy(prev, out + off, 16);
    }
}

static void kms_cbc_decrypt(const uint8_t rk[176], const uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t len)
{
    uint8_t prev[16];
    memcpy(prev, iv, 16);
    for (size_t off = 0; off < len; off += 16) {
        uint8_t dec[16];
        kms_aes_dec_block(rk, in + off, dec);
        for (int i = 0; i < 16; i++)
            out[off + i] = dec[i] ^ prev[i];
        memcpy(prev, in + off, 16);
    }
}

static BOOL kms_send_all(SOCKET sock, const uint8_t *buf, int len)
{
    int sent = 0;
    while (sent < len) {
        int n = send(sock, (const char *)(buf + sent), len - sent, 0);
        if (n <= 0)
            return FALSE;
        sent += n;
    }
    return TRUE;
}

static BOOL kms_recv_all(SOCKET sock, uint8_t *buf, int len)
{
    int got = 0;
    while (got < len) {
        int n = recv(sock, (char *)(buf + got), len - got, 0);
        if (n <= 0)
            return FALSE;
        got += n;
    }
    return TRUE;
}

static void kms_put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}

static void kms_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static void kms_put_u64(uint8_t *p, uint64_t v)
{
    kms_put_u32(p, (uint32_t)(v & 0xFFFFFFFFu));
    kms_put_u32(p + 4, (uint32_t)(v >> 32));
}

static uint16_t kms_get_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t kms_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t kms_get_u64(const uint8_t *p)
{
    return (uint64_t)kms_get_u32(p) | ((uint64_t)kms_get_u32(p + 4) << 32);
}

static void kms_random_bytes(uint8_t *out, size_t len)
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t s = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    s ^= ((uint64_t)GetCurrentProcessId() << 32) ^ GetTickCount64();
    uint8_t digest[32];
    for (size_t off = 0; off < len; off += 32) {
        s = s * 6364136223846793005ULL + 1442695040888963407ULL;
        mime_hash(&mime_sha256, &s, sizeof(s), digest);
        size_t chunk = (len - off < 32) ? (len - off) : 32;
        memcpy(out + off, digest, chunk);
    }
}

static HRESULT SppKmsActivate(const WCHAR *host, WORD port, const GUID *app_id, const GUID *sku_id, const GUID *kms_id,
                              DWORD req_count, const GUID *cmid, SPP_KMS_RESULT *result)
{
    if (!host || !*host || !app_id || !sku_id || !kms_id || !cmid || !result)
        return SL_E_KMS_SERVER_UNREACHABLE;
    memset(result, 0, sizeof(*result));
    if (port == 0)
        port = 1688;
    if (req_count == 0)
        req_count = 5;

    char host_a[256];
    int hn = WideCharToMultiByte(CP_UTF8, 0, host, -1, host_a, sizeof(host_a), nullptr, nullptr);
    if (hn <= 1)
        return SL_E_KMS_SERVER_UNREACHABLE;
    char port_a[16];
    _snprintf(port_a, sizeof(port_a), "%u", (unsigned)port);

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
        return SL_E_KMS_SERVER_UNREACHABLE;

    struct addrinfo hints, *ai = nullptr;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    if (getaddrinfo(host_a, port_a, &hints, &ai) != 0 || !ai) {
        WSACleanup();
        return SL_E_KMS_SERVER_UNREACHABLE;
    }

    SOCKET sock = INVALID_SOCKET;
    for (struct addrinfo *p = ai; p; p = p->ai_next) {
        sock = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (sock == INVALID_SOCKET)
            continue;
        DWORD tv = 10000;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof(tv));
        if (connect(sock, p->ai_addr, (int)p->ai_addrlen) == 0)
            break;
        closesocket(sock);
        sock = INVALID_SOCKET;
    }
    freeaddrinfo(ai);
    if (sock == INVALID_SOCKET) {
        WSACleanup();
        return SL_E_KMS_SERVER_UNREACHABLE;
    }

    /* 1. DCE/RPC Bind PDU (72 bytes) */
    uint8_t bind_pdu[72];
    memset(bind_pdu, 0, sizeof(bind_pdu));
    bind_pdu[0] = 5;    /* rpc_vers */
    bind_pdu[1] = 0;    /* rpc_vers_minor */
    bind_pdu[2] = 11;   /* PTYPE_BIND */
    bind_pdu[3] = 0x03; /* PFC_FIRST_FRAG | PFC_LAST_FRAG */
    bind_pdu[4] = 0x10; /* little-endian ASCII IEEE */
    kms_put_u16(bind_pdu + 8, 72);
    kms_put_u32(bind_pdu + 12, 1); /* call_id */
    kms_put_u16(bind_pdu + 16, 5840);
    kms_put_u16(bind_pdu + 18, 5840);
    kms_put_u32(bind_pdu + 20, 0); /* assoc_group */
    bind_pdu[24] = 1;              /* n_context_elem */
    kms_put_u16(bind_pdu + 28, 0); /* context_id */
    bind_pdu[30] = 1;              /* n_transfer_syn */
    static const GUID kms_iface = {0x51c82175, 0x844e, 0x4750, {0xb0, 0xd8, 0xec, 0x25, 0x55, 0x55, 0xbc, 0x06}};
    static const GUID ndr32_syn = {0x8a885d04, 0x1ceb, 0x11c9, {0x9f, 0xe8, 0x08, 0x00, 0x2b, 0x10, 0x48, 0x60}};
    memcpy(bind_pdu + 32, &kms_iface, 16);
    kms_put_u32(bind_pdu + 48, 1); /* version 1.0 */
    memcpy(bind_pdu + 52, &ndr32_syn, 16);
    kms_put_u32(bind_pdu + 68, 2); /* version 2.0 */

    HRESULT hr = SL_E_KMS_SERVER_UNREACHABLE;
    uint8_t hdr[16];
    if (!kms_send_all(sock, bind_pdu, sizeof(bind_pdu)) || !kms_recv_all(sock, hdr, 16))
        goto done;
    uint16_t ack_len = kms_get_u16(hdr + 8);
    if (hdr[2] != 12 || ack_len < 16 || ack_len > 2048) {
        hr = SL_E_KMS_INVALID_RESPONSE;
        goto done;
    }
    uint8_t ack_body[2048];
    if (!kms_recv_all(sock, ack_body, ack_len - 16))
        goto done;

    /* 2. Build 236-byte KMS v6 Request + PKCS#7 pad to 240 bytes */
    uint8_t plain[240];
    memset(plain, 0, sizeof(plain));
    kms_put_u16(plain + 0, 0); /* VersionMinor */
    kms_put_u16(plain + 2, 6); /* VersionMajor */
    kms_put_u32(plain + 4, 0); /* IsClientVM */
    kms_put_u32(plain + 8, 2); /* LicenseStatus = OOBGrace */
    kms_put_u32(plain + 12, 43200); /* GraceTime = 30 days */
    memcpy(plain + 16, app_id, 16);
    memcpy(plain + 32, sku_id, 16);
    memcpy(plain + 48, kms_id, 16);
    memcpy(plain + 64, cmid, 16);
    kms_put_u32(plain + 80, req_count);
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t req_time = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    kms_put_u64(plain + 84, req_time);
    /* PreviousClientMachineId (16 bytes at 92..107) = 0 */
    WCHAR comp[64];
    DWORD comp_len = 63;
    memset(comp, 0, sizeof(comp));
    if (!GetComputerNameW(comp, &comp_len))
        wcscpy(comp, L"WORKSTATION");
    memcpy(plain + 108, comp, 128);
    /* PKCS#7 padding: 4 bytes of 0x04 */
    plain[236] = 4;
    plain[237] = 4;
    plain[238] = 4;
    plain[239] = 4;

    uint8_t rk[176];
    kms_aes_expand(rk);
    uint8_t salt_c[16];
    kms_random_bytes(salt_c, 16);
    uint8_t enc_req[240];
    kms_cbc_encrypt(rk, salt_c, plain, enc_req, 240);

    /* 3. DCE/RPC Request PDU (24 header + 8 NDR + 260 KMS_REQUEST_V6 = 292 bytes) */
    uint8_t req_pdu[292];
    memset(req_pdu, 0, sizeof(req_pdu));
    req_pdu[0] = 5;
    req_pdu[1] = 0;
    req_pdu[2] = 0;    /* PTYPE_REQUEST */
    req_pdu[3] = 0x03; /* FIRST | LAST */
    req_pdu[4] = 0x10;
    kms_put_u16(req_pdu + 8, 292);
    kms_put_u32(req_pdu + 12, 2);   /* call_id */
    kms_put_u32(req_pdu + 16, 268); /* alloc_hint */
    kms_put_u16(req_pdu + 20, 0);   /* context_id */
    kms_put_u16(req_pdu + 22, 0);   /* opnum = RequestActivation */
    kms_put_u32(req_pdu + 24, 260); /* requestSize */
    kms_put_u32(req_pdu + 28, 260); /* conformant max_count */
    kms_put_u32(req_pdu + 32, 0x00060000u);
    memcpy(req_pdu + 36, salt_c, 16);
    memcpy(req_pdu + 52, enc_req, 240);

    if (!kms_send_all(sock, req_pdu, sizeof(req_pdu)) || !kms_recv_all(sock, hdr, 16))
        goto done;
    uint16_t resp_len = kms_get_u16(hdr + 8);
    if (hdr[2] != 2 || resp_len < 48 || resp_len > 2048) {
        hr = SL_E_KMS_INVALID_RESPONSE;
        goto done;
    }
    uint8_t resp_body[2048];
    if (!kms_recv_all(sock, resp_body, resp_len - 16))
        goto done;

    /* Response body after 16-byte common header: 8-byte response header (alloc_hint, ctx_id, cancel, res) + NDR stub */
    const uint8_t *stub = resp_body + 8;
    size_t stub_len = (size_t)(resp_len - 24);
    if (stub_len < 16) {
        hr = SL_E_KMS_INVALID_RESPONSE;
        goto done;
    }
    uint32_t data_size = kms_get_u32(stub + 0);
    /* stub+4: referentId, stub+8: max_count */
    if (data_size < 36 || 12 + data_size + 4 > stub_len) {
        hr = SL_E_KMS_INVALID_RESPONSE;
        goto done;
    }
    size_t hr_off = 12 + ((data_size + 3) & ~(size_t)3);
    if (hr_off + 4 <= stub_len) {
        uint32_t rpc_hr = kms_get_u32(stub + hr_off);
        if (rpc_hr != 0) {
            hr = (HRESULT)rpc_hr;
            goto done;
        }
    }

    const uint8_t *kms_wire = stub + 12;
    uint32_t resp_ver = kms_get_u32(kms_wire);
    if ((resp_ver >> 16) != 6 || ((data_size - 20) & 15) != 0) {
        hr = SL_E_KMS_INVALID_RESPONSE;
        goto done;
    }
    const uint8_t *salt_s = kms_wire + 4;
    const uint8_t *cipher = kms_wire + 20;
    size_t cipher_len = data_size - 20;
    uint8_t dec[1024];
    if (cipher_len > sizeof(dec)) {
        hr = SL_E_KMS_INVALID_RESPONSE;
        goto done;
    }
    kms_cbc_decrypt(rk, salt_s, cipher, dec, cipher_len);

    uint8_t pad = dec[cipher_len - 1];
    if (pad == 0 || pad > 16 || pad > cipher_len) {
        hr = SL_E_KMS_INVALID_RESPONSE;
        goto done;
    }
    size_t dec_len = cipher_len - pad;
    if (dec_len < 4 + 4 + 16 + 8 + 12 + 16 + 32 + 8 + 16 + 16) {
        hr = SL_E_KMS_INVALID_RESPONSE;
        goto done;
    }

    /* Verify KMS v6 HMAC-SHA256 */
    uint8_t dsalt_s[16];
    kms_cbc_decrypt(rk, salt_s, salt_s, dsalt_s, 16);
    uint8_t hmac_msg[16 + 1024];
    for (int i = 0; i < 16; i++)
        hmac_msg[i] = salt_s[i] ^ dsalt_s[i];
    size_t msg_len = dec_len - 16;
    memcpy(hmac_msg + 16, dec, msg_len);

    uint64_t i1 = req_time / 0x00000022816889BDULL;
    uint64_t seed = i1 * 0x000000208CBAB5EDULL + 0x3156CD5AC628477AULL;
    uint8_t seed_le[8];
    kms_put_u64(seed_le, seed);
    uint8_t key_hash[32], mac_full[32];
    mime_hash(&mime_sha256, seed_le, 8, key_hash);
    mime_hmac(&mime_sha256, key_hash + 16, 16, hmac_msg, 16 + msg_len, mac_full);
    if (memcmp(mac_full + 16, dec + msg_len, 16) != 0) {
        hr = SL_E_KMS_INVALID_RESPONSE;
        goto done;
    }

    /* Parse KMS_RESPONSE */
    uint32_t pid_size = kms_get_u32(dec + 4);
    if (pid_size == 0 || pid_size > 128 || (pid_size & 1) != 0 || 8 + pid_size + 36 > msg_len) {
        hr = SL_E_KMS_INVALID_RESPONSE;
        goto done;
    }
    size_t copy_w = pid_size / 2;
    if (copy_w >= RTL_NUMBER_OF(result->KmsPid))
        copy_w = RTL_NUMBER_OF(result->KmsPid) - 1;
    memcpy(result->KmsPid, dec + 8, copy_w * sizeof(WCHAR));
    result->KmsPid[copy_w] = 0;

    const uint8_t *tail = dec + 8 + pid_size;
    if (memcmp(tail, cmid, 16) != 0 || kms_get_u64(tail + 16) != req_time) {
        hr = SL_E_KMS_INVALID_RESPONSE;
        goto done;
    }
    result->CurrentClientCount = kms_get_u32(tail + 24);
    result->VLActivationInterval = kms_get_u32(tail + 28);
    result->VLRenewalInterval = kms_get_u32(tail + 32);

    if (result->CurrentClientCount < req_count)
        hr = SL_E_KMS_COUNT_INSUFFICIENT;
    else
        hr = S_OK;

done:
    closesocket(sock);
    WSACleanup();
    return hr;
}

#endif
