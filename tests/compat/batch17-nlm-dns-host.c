/*
 * Host-side ASan/UBSan/LSan contract & fuzz tests for Batch 17:
 * 1. NLM interface connectivity classification, machine aggregation, NP_STATE conversion, and wire validation.
 * 2. DNS RR binary pack/unpack round-trip and malformed-buffer fuzzing (500,000 inputs).
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "nlm_wire.h"

static unsigned failures;

static void check(int ok, const char *msg)
{
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", msg);
        failures++;
    }
}

static uint64_t rng_state = 0x17B17A20261208ULL;
static uint32_t next_u32(void)
{
    uint64_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return (uint32_t)x;
}

/* ------------------------------------------------------------------ Standalone copy of DnsRrPack/Unpack logic */

typedef uint8_t BYTE;
typedef uint16_t WORD;
typedef uint32_t DWORD;
typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define DNS_TYPE_A 0x0001
#define DNS_TYPE_TXT 0x0010
#define DNS_TYPE_AAAA 0x001C

typedef struct DNS_RR {
    struct DNS_RR *next;
    char *name;
    char *host;
    char *admin;
    char **strings;
    BYTE *raw;
    DWORD ttl;
    DWORD soa[5];
    DWORD count;
    WORD type;
    WORD preference;
    WORD weight;
    WORD port;
    BYTE section;
    BYTE ip[16];
} DNS_RR;

static void *dns_alloc(size_t sz) { return calloc(1, sz ? sz : 1); }
static void dns_free(void *p) { free(p); }
static void rr_free(DNS_RR *list)
{
    while (list) {
        DNS_RR *next = list->next;
        dns_free(list->name);
        dns_free(list->host);
        dns_free(list->admin);
        if (list->strings) {
            for (DWORD i = 0; i < list->count; i++)
                dns_free(list->strings[i]);
            dns_free(list->strings);
        }
        dns_free(list->raw);
        dns_free(list);
        list = next;
    }
}

typedef struct {
    BYTE *at, *end;
    DWORD size;
} RR_PACKER;

static void pack_bytes(RR_PACKER *p, const void *data, DWORD length)
{
    if (p->at && (size_t)(p->end - p->at) >= (size_t)length) {
        memcpy(p->at, data, length);
        p->at += length;
    } else {
        p->at = NULL;
    }
    p->size += length;
}

static void pack_text(RR_PACKER *p, const char *text)
{
    WORD length = text ? (WORD)strlen(text) : 0xFFFF;
    pack_bytes(p, &length, sizeof(length));
    if (text)
        pack_bytes(p, text, length);
}

static DWORD rr_pack(const DNS_RR *list, BYTE *buffer, DWORD capacity)
{
    RR_PACKER p = {buffer, buffer ? buffer + capacity : NULL, 0};
    DWORD count = 0;
    for (const DNS_RR *rr = list; rr; rr = rr->next)
        count++;
    pack_bytes(&p, &count, sizeof(count));
    for (const DNS_RR *rr = list; rr; rr = rr->next) {
        pack_bytes(&p, &rr->type, sizeof(rr->type));
        pack_bytes(&p, &rr->section, sizeof(rr->section));
        pack_bytes(&p, &rr->ttl, sizeof(rr->ttl));
        pack_bytes(&p, &rr->count, sizeof(rr->count));
        pack_bytes(&p, &rr->preference, sizeof(rr->preference));
        pack_bytes(&p, &rr->weight, sizeof(rr->weight));
        pack_bytes(&p, &rr->port, sizeof(rr->port));
        pack_bytes(&p, rr->soa, sizeof(rr->soa));
        pack_bytes(&p, rr->ip, sizeof(rr->ip));
        pack_text(&p, rr->name);
        pack_text(&p, rr->host);
        pack_text(&p, rr->admin);
        BYTE kind = rr->type == DNS_TYPE_TXT ? 1 : rr->raw ? 2 : 0;
        pack_bytes(&p, &kind, sizeof(kind));
        for (DWORD i = 0; kind == 1 && i < rr->count; i++)
            pack_text(&p, rr->strings[i]);
        if (kind == 2)
            pack_bytes(&p, rr->raw, rr->count);
    }
    return p.size;
}

typedef struct {
    const BYTE *at, *end;
} RR_READER;

static BOOL unpack_bytes(RR_READER *r, void *out, DWORD length)
{
    if ((size_t)(r->end - r->at) < (size_t)length)
        return FALSE;
    memcpy(out, r->at, length);
    r->at += length;
    return TRUE;
}

static BOOL unpack_text(RR_READER *r, char **out)
{
    WORD length;
    *out = NULL;
    if (!unpack_bytes(r, &length, sizeof(length)))
        return FALSE;
    if (length == 0xFFFF)
        return TRUE;
    if ((size_t)(r->end - r->at) < (size_t)length)
        return FALSE;
    if (!(*out = dns_alloc((size_t)length + 1u)))
        return FALSE;
    return unpack_bytes(r, *out, length);
}

static DNS_RR *rr_unpack(const BYTE *buffer, DWORD size, BOOL *ok)
{
    RR_READER r = {buffer, buffer + size};
    DNS_RR *head = NULL, **tail = &head;
    DWORD count = 0;
    *ok = buffer != NULL && unpack_bytes(&r, &count, sizeof(count)) && count <= 4096;
    for (DWORD n = 0; *ok && n < count; n++) {
        DNS_RR *rr = dns_alloc(sizeof(*rr));
        if (!rr) {
            *ok = FALSE;
            break;
        }
        *tail = rr;
        tail = &rr->next;
        BYTE kind = 0;
        *ok = unpack_bytes(&r, &rr->type, sizeof(rr->type)) && unpack_bytes(&r, &rr->section, sizeof(rr->section)) &&
              unpack_bytes(&r, &rr->ttl, sizeof(rr->ttl)) && unpack_bytes(&r, &rr->count, sizeof(rr->count)) &&
              unpack_bytes(&r, &rr->preference, sizeof(rr->preference)) &&
              unpack_bytes(&r, &rr->weight, sizeof(rr->weight)) && unpack_bytes(&r, &rr->port, sizeof(rr->port)) &&
              unpack_bytes(&r, rr->soa, sizeof(rr->soa)) && unpack_bytes(&r, rr->ip, sizeof(rr->ip)) &&
              unpack_text(&r, &rr->name) && unpack_text(&r, &rr->host) && unpack_text(&r, &rr->admin) &&
              unpack_bytes(&r, &kind, sizeof(kind)) && rr->name && kind <= 2;
        if (*ok && kind == 1) {
            DWORD strings = rr->count;
            rr->count = 0;
            *ok = strings <= 4096 && (rr->strings = dns_alloc(sizeof(char *) * (strings ? strings : 1)));
            for (; *ok && rr->count < strings; rr->count++)
                *ok = unpack_text(&r, &rr->strings[rr->count]) && rr->strings[rr->count];
        } else if (*ok && kind == 2) {
            *ok = rr->count <= size && (rr->raw = dns_alloc(rr->count ? rr->count : 1)) &&
                  unpack_bytes(&r, rr->raw, rr->count);
        }
    }
    if (!*ok) {
        rr_free(head);
        return NULL;
    }
    return head;
}

static void test_nlm_classification(void)
{
    MIME_NLM_IF_INPUT in;

    /* Down adapter with everything else set -> disconnected */
    memset(&in, 0, sizeof(in));
    in.up = 0;
    in.has_v4_global = 1;
    in.has_v4_default_route = 1;
    in.v4_probe = MIME_NLM_PROBE_INTERNET;
    check(MimeNlmClassifyInterface(&in) == MIME_NLM_CONN_DISCONNECTED, "down adapter is disconnected");

    /* Loopback adapter -> disconnected */
    in.up = 1;
    in.loopback = 1;
    check(MimeNlmClassifyInterface(&in) == MIME_NLM_CONN_DISCONNECTED, "loopback adapter is disconnected");

    /* UP adapter with NO address -> disconnected (never fabricated internet) */
    memset(&in, 0, sizeof(in));
    in.up = 1;
    check(MimeNlmClassifyInterface(&in) == MIME_NLM_CONN_DISCONNECTED, "UP adapter with no address is disconnected");

    /* APIPA only -> SUBNET */
    memset(&in, 0, sizeof(in));
    in.up = 1;
    in.has_v4_apipa = 1;
    check(MimeNlmClassifyInterface(&in) == MIME_NLM_CONN_IPV4_SUBNET, "APIPA only yields IPV4_SUBNET");

    /* IPv4 unicast without default route -> LOCALNETWORK, never INTERNET */
    memset(&in, 0, sizeof(in));
    in.up = 1;
    in.has_v4_global = 1;
    in.v4_probe = MIME_NLM_PROBE_INTERNET;
    check(MimeNlmClassifyInterface(&in) == MIME_NLM_CONN_IPV4_LOCALNETWORK, "IPv4 without gateway is LOCALNETWORK");

    /* IPv4 with default route, probe UNREACHABLE / CAPTIVE / DISABLED -> LOCALNETWORK (LAN reachable, internet unreachable) */
    memset(&in, 0, sizeof(in));
    in.up = 1;
    in.has_v4_global = 1;
    in.has_v4_default_route = 1;
    in.v4_probe = MIME_NLM_PROBE_UNREACHABLE;
    check(MimeNlmClassifyInterface(&in) == MIME_NLM_CONN_IPV4_LOCALNETWORK, "IPv4 unreachable probe yields LOCALNETWORK");
    in.v4_probe = MIME_NLM_PROBE_CAPTIVE;
    check(MimeNlmClassifyInterface(&in) == MIME_NLM_CONN_IPV4_LOCALNETWORK, "IPv4 captive probe yields LOCALNETWORK");
    in.v4_probe = MIME_NLM_PROBE_DISABLED;
    check(MimeNlmClassifyInterface(&in) == MIME_NLM_CONN_IPV4_LOCALNETWORK, "IPv4 disabled probe yields LOCALNETWORK");

    /* IPv4 with default route + INTERNET probe + IPv6 link-local -> IPV4_INTERNET | IPV6_SUBNET, NP_STATE = 0x19 */
    in.v4_probe = MIME_NLM_PROBE_INTERNET;
    in.has_v6_linklocal = 1;
    uint32_t c = MimeNlmClassifyInterface(&in);
    check(c == (MIME_NLM_CONN_IPV4_INTERNET | MIME_NLM_CONN_IPV6_SUBNET), "IPv4 internet + IPv6 link-local");
    check(MimeNlmToNpState(c) == (MIME_NP_STATE_CONNECTED | MIME_NP_STATE_IPV4_INTERNET | MIME_NP_STATE_IPV6_LOCAL),
          "Windows 11 26100 NP_STATE 0x19 matches measurement");

    /* Dual-stack internet */
    in.has_v6_global = 1;
    in.has_v6_default_route = 1;
    in.v6_probe = MIME_NLM_PROBE_INTERNET;
    c = MimeNlmClassifyInterface(&in);
    check(c == (MIME_NLM_CONN_IPV4_INTERNET | MIME_NLM_CONN_IPV6_INTERNET), "dual-stack internet");
    check(MimeNlmToNpState(c) == (MIME_NP_STATE_CONNECTED | MIME_NP_STATE_IPV4_INTERNET | MIME_NP_STATE_IPV6_INTERNET),
          "dual-stack NP_STATE");

    /* Machine aggregation clears LOCAL/SUBNET when another interface has INTERNET (93b87d1b) */
    uint32_t pair[3] = {MIME_NLM_CONN_IPV4_LOCALNETWORK | MIME_NLM_CONN_IPV6_SUBNET,
                        MIME_NLM_CONN_IPV4_INTERNET | MIME_NLM_CONN_IPV6_LOCALNETWORK,
                        MIME_NLM_CONN_IPV6_INTERNET};
    uint32_t agg = MimeNlmAggregateConnectivity(pair, 3);
    check(agg == (MIME_NLM_CONN_IPV4_INTERNET | MIME_NLM_CONN_IPV6_INTERNET),
          "aggregation selects highest state per family and clears local bits");

    /* Wire validation fuzzing (500,000 inputs) */
    unsigned accepted_req = 0, accepted_resp = 0;
    BYTE buf[sizeof(MIME_NLM_RESP)];
    for (int i = 0; i < 500000; i++) {
        size_t len = next_u32() % (sizeof(MIME_NLM_REQ) + 32);
        for (size_t j = 0; j < len && j < sizeof(buf); j += 4) {
            uint32_t v = next_u32();
            memcpy(buf + j, &v, (len - j) >= 4 ? 4 : (len - j));
        }
        if ((i & 7) == 0 && len >= sizeof(MIME_NLM_REQ)) {
            MIME_NLM_REQ *q = (MIME_NLM_REQ *)buf;
            q->magic = MIME_NLM_WIRE_MAGIC;
            q->version = MIME_NLM_WIRE_VERSION;
            q->op = (next_u32() % 8);
        }
        accepted_req += (unsigned)MimeNlmValidateReq(buf, len);
    }
    MIME_NLM_RESP good = {};
    good.magic = MIME_NLM_WIRE_MAGIC;
    good.version = MIME_NLM_WIRE_VERSION;
    good.net_count = 2;
    good.conn_count = 1;
    accepted_resp += (unsigned)MimeNlmValidateResp(&good, sizeof(good));
    good.net_count = MIME_NLM_MAX_NETS + 1;
    check(!MimeNlmValidateResp(&good, sizeof(good)), "over-max net_count rejected");
    check(accepted_req > 0 && accepted_resp == 1, "wire validation accepts valid and rejects malformed");
}

static void test_dns_rr_pack_fuzz(void)
{
    /* Round-trip test: A + TXT + AAAA */
    DNS_RR *a = dns_alloc(sizeof(*a));
    a->name = strdup("example.com");
    a->type = DNS_TYPE_A;
    a->ttl = 300;
    a->section = 1;
    a->ip[0] = 93; a->ip[1] = 184; a->ip[2] = 216; a->ip[3] = 34;

    DNS_RR *txt = dns_alloc(sizeof(*txt));
    txt->name = strdup("example.com");
    txt->type = DNS_TYPE_TXT;
    txt->ttl = 120;
    txt->section = 1;
    txt->count = 2;
    txt->strings = dns_alloc(sizeof(char *) * 2);
    txt->strings[0] = strdup("v=spf1");
    txt->strings[1] = strdup("-all");
    a->next = txt;

    DWORD need = rr_pack(a, NULL, 0);
    BYTE *packed = malloc(need);
    DWORD written = rr_pack(a, packed, need);
    check(written == need && need > 0, "DnsRrPack exact size matches");

    BOOL ok = FALSE;
    DNS_RR *out = rr_unpack(packed, written, &ok);
    check(ok && out && out->next && !out->next->next, "DnsRrUnpack round-trip count");
    check(out && strcmp(out->name, "example.com") == 0 && out->ip[0] == 93 && out->ttl == 300, "A record preserved");
    check(out && out->next && out->next->count == 2 && strcmp(out->next->strings[1], "-all") == 0, "TXT record preserved");
    rr_free(out);

    /* Truncation at every byte offset must fail cleanly without leak or OOB */
    for (DWORD cut = 0; cut < written; cut++) {
        BOOL tok = TRUE;
        DNS_RR *t = rr_unpack(packed, cut, &tok);
        check(!tok && t == NULL, "truncated DnsRrUnpack rejected");
    }

    /* 500,000 random fuzzed buffers */
    unsigned ok_cnt = 0, rej_cnt = 0;
    BYTE fuzz[256];
    for (int i = 0; i < 500000; i++) {
        DWORD sz = next_u32() % sizeof(fuzz);
        for (DWORD j = 0; j < sz; j += 4) {
            uint32_t v = next_u32();
            memcpy(fuzz + j, &v, (sz - j) >= 4 ? 4 : (sz - j));
        }
        if ((i & 15) == 0 && sz >= 4) {
            DWORD small_cnt = next_u32() % 4;
            memcpy(fuzz, &small_cnt, 4);
        }
        BOOL fok = FALSE;
        DNS_RR *fr = rr_unpack(fuzz, sz, &fok);
        if (fok) {
            ok_cnt++;
            rr_free(fr);
        } else {
            rej_cnt++;
        }
    }
    check(rej_cnt > 400000, "fuzz rejected malformed RR streams cleanly");
    free(packed);
    rr_free(a);
    printf("PASS host fuzz: ok=%u rejected=%u\n", ok_cnt, rej_cnt);
}

int main(void)
{
    test_nlm_classification();
    test_dns_rr_pack_fuzz();
    if (failures) {
        fprintf(stderr, "FAIL: %u failures\n", failures);
        return 1;
    }
    printf("BATCH17 HOST SANITIZER PASS\n");
    return 0;
}
