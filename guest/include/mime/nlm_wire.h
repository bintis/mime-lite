/*
 * Shared NLM classification, constants, and x64/x86-identical wire protocol between
 * Mime's Network List Service (netprofmsvc.dll) and public COM client (netprofm.dll).
 * Pure C with explicit fixed-width fields so host ASan/UBSan tests and x86/x64 guests
 * share identical layout and classification rules.
 */
#ifndef MIME_NLM_WIRE_H
#define MIME_NLM_WIRE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Windows 11 NLM_CONNECTIVITY bitmask (netlistmgr.h) */
#define MIME_NLM_CONN_DISCONNECTED      0x0000u
#define MIME_NLM_CONN_IPV4_NOTRAFFIC    0x0001u
#define MIME_NLM_CONN_IPV6_NOTRAFFIC    0x0002u
#define MIME_NLM_CONN_IPV4_SUBNET       0x0010u
#define MIME_NLM_CONN_IPV4_LOCALNETWORK 0x0020u
#define MIME_NLM_CONN_IPV4_INTERNET     0x0040u
#define MIME_NLM_CONN_IPV6_SUBNET       0x0100u
#define MIME_NLM_CONN_IPV6_LOCALNETWORK 0x0200u
#define MIME_NLM_CONN_IPV6_INTERNET     0x0400u

#define MIME_NLM_CONN_IPV4_MASK (MIME_NLM_CONN_IPV4_NOTRAFFIC | MIME_NLM_CONN_IPV4_SUBNET | \
                                 MIME_NLM_CONN_IPV4_LOCALNETWORK | MIME_NLM_CONN_IPV4_INTERNET)
#define MIME_NLM_CONN_IPV6_MASK (MIME_NLM_CONN_IPV6_NOTRAFFIC | MIME_NLM_CONN_IPV6_SUBNET | \
                                 MIME_NLM_CONN_IPV6_LOCALNETWORK | MIME_NLM_CONN_IPV6_INTERNET)
#define MIME_NLM_CONN_INTERNET_MASK (MIME_NLM_CONN_IPV4_INTERNET | MIME_NLM_CONN_IPV6_INTERNET)

/* NLM_ENUM_NETWORK */
#define MIME_NLM_ENUM_CONNECTED    1u
#define MIME_NLM_ENUM_DISCONNECTED 2u
#define MIME_NLM_ENUM_ALL          3u

/* NLM_NETWORK_CATEGORY */
#define MIME_NLM_CAT_PUBLIC               0u
#define MIME_NLM_CAT_PRIVATE              1u
#define MIME_NLM_CAT_DOMAIN_AUTHENTICATED 2u

/* NLM_DOMAIN_TYPE */
#define MIME_NLM_DOMAIN_NONE          0u
#define MIME_NLM_DOMAIN_NETWORK       1u
#define MIME_NLM_DOMAIN_AUTHENTICATED 2u

/* NLM_CONNECTION_COST */
#define MIME_NLM_COST_UNKNOWN      0x0000u
#define MIME_NLM_COST_UNRESTRICTED 0x0001u
#define MIME_NLM_COST_FIXED        0x0002u
#define MIME_NLM_COST_VARIABLE     0x0004u

/* NLM_NETWORK_PROPERTY_CHANGE */
#define MIME_NLM_NET_PROP_CONNECTION  0x01u
#define MIME_NLM_NET_PROP_DESCRIPTION 0x02u
#define MIME_NLM_NET_PROP_NAME        0x04u
#define MIME_NLM_NET_PROP_ICON        0x08u
#define MIME_NLM_NET_PROP_CATEGORY    0x10u

/* NLM_CONNECTION_PROPERTY_CHANGE */
#define MIME_NLM_CONN_PROP_AUTHENTICATION 0x01u

/* NLM_INTERNET_CONNECTIVITY (IPropertyBag NA_InternetConnectivityV4/V6) */
#define MIME_NLM_INET_WEBHIJACK 0x01u
#define MIME_NLM_INET_PROXIED   0x02u
#define MIME_NLM_INET_CORPORATE 0x04u

/* Internal WNF_NLM_GLOBAL_CONNECTIVITY_STATE bits (Windows 11 26100) */
#define MIME_NP_STATE_CONNECTED     0x01u
#define MIME_NP_STATE_IPV4_LOCAL    0x04u
#define MIME_NP_STATE_IPV4_INTERNET 0x08u
#define MIME_NP_STATE_IPV6_LOCAL    0x10u
#define MIME_NP_STATE_IPV6_INTERNET 0x20u

/* Probe outcome for one IP family */
typedef enum MIME_NLM_PROBE_STATE {
    MIME_NLM_PROBE_NONE = 0,          /* not probed / no default route */
    MIME_NLM_PROBE_INTERNET = 1,      /* active probe verified expected HTTP 200 content */
    MIME_NLM_PROBE_CAPTIVE = 2,       /* HTTP response received but content/status mismatch */
    MIME_NLM_PROBE_UNREACHABLE = 3,   /* timeout, DNS failure, or connection refused */
    MIME_NLM_PROBE_DISABLED = 4,      /* EnableActiveProbing == 0 */
} MIME_NLM_PROBE_STATE;

typedef struct MIME_NLM_IF_INPUT {
    uint8_t up;
    uint8_t loopback;
    uint8_t has_v4_global;
    uint8_t has_v4_apipa;
    uint8_t has_v4_default_route;
    uint8_t has_v6_global;
    uint8_t has_v6_linklocal;
    uint8_t has_v6_default_route;
    uint32_t v4_probe; /* MIME_NLM_PROBE_STATE */
    uint32_t v6_probe; /* MIME_NLM_PROBE_STATE */
} MIME_NLM_IF_INPUT;

/*
 * Pure Windows 11 connectivity classification for a single interface:
 * - Down or loopback interfaces are always DISCONNECTED (0).
 * - An interface that is UP without any unicast address is DISCONNECTED (0).
 * - Without a default route (0.0.0.0/0 or ::/0), an address produces SUBNET (APIPA/link-local)
 *   or LOCALNETWORK (configured unicast), NEVER INTERNET.
 * - With a default route, INTERNET is reported ONLY when real probing succeeded
 *   (MIME_NLM_PROBE_INTERNET). Failed, captive, or disabled probes yield LOCALNETWORK.
 */
static inline uint32_t MimeNlmClassifyInterface(const MIME_NLM_IF_INPUT *in)
{
    if (!in || !in->up || in->loopback)
        return MIME_NLM_CONN_DISCONNECTED;

    uint32_t conn = 0;

    if (in->has_v4_global || in->has_v4_apipa) {
        if (in->has_v4_global && in->has_v4_default_route) {
            if (in->v4_probe == MIME_NLM_PROBE_INTERNET)
                conn |= MIME_NLM_CONN_IPV4_INTERNET;
            else
                conn |= MIME_NLM_CONN_IPV4_LOCALNETWORK;
        } else if (in->has_v4_global) {
            conn |= MIME_NLM_CONN_IPV4_LOCALNETWORK;
        } else {
            conn |= MIME_NLM_CONN_IPV4_SUBNET;
        }
    }

    if (in->has_v6_global || in->has_v6_linklocal) {
        if (in->has_v6_global && in->has_v6_default_route) {
            if (in->v6_probe == MIME_NLM_PROBE_INTERNET)
                conn |= MIME_NLM_CONN_IPV6_INTERNET;
            else
                conn |= MIME_NLM_CONN_IPV6_LOCALNETWORK;
        } else if (in->has_v6_global) {
            conn |= MIME_NLM_CONN_IPV6_LOCALNETWORK;
        } else {
            conn |= MIME_NLM_CONN_IPV6_SUBNET;
        }
    }

    return conn;
}

/*
 * Aggregate connectivity across all connected interfaces/networks.
 * Each address family keeps only its strongest reachability bit (INTERNET > LOCALNETWORK > SUBNET > NOTRAFFIC).
 */
static inline uint32_t MimeNlmAggregateConnectivity(const uint32_t *items, uint32_t count)
{
    uint32_t acc = 0;
    for (uint32_t i = 0; i < count; i++)
        acc |= items[i];

    uint32_t out = 0;
    if (acc & MIME_NLM_CONN_IPV4_INTERNET)
        out |= MIME_NLM_CONN_IPV4_INTERNET;
    else if (acc & MIME_NLM_CONN_IPV4_LOCALNETWORK)
        out |= MIME_NLM_CONN_IPV4_LOCALNETWORK;
    else if (acc & MIME_NLM_CONN_IPV4_SUBNET)
        out |= MIME_NLM_CONN_IPV4_SUBNET;
    else if (acc & MIME_NLM_CONN_IPV4_NOTRAFFIC)
        out |= MIME_NLM_CONN_IPV4_NOTRAFFIC;

    if (acc & MIME_NLM_CONN_IPV6_INTERNET)
        out |= MIME_NLM_CONN_IPV6_INTERNET;
    else if (acc & MIME_NLM_CONN_IPV6_LOCALNETWORK)
        out |= MIME_NLM_CONN_IPV6_LOCALNETWORK;
    else if (acc & MIME_NLM_CONN_IPV6_SUBNET)
        out |= MIME_NLM_CONN_IPV6_SUBNET;
    else if (acc & MIME_NLM_CONN_IPV6_NOTRAFFIC)
        out |= MIME_NLM_CONN_IPV6_NOTRAFFIC;

    return out;
}

/* Convert public NLM_CONNECTIVITY to Windows 11 internal NP_STATE_* bits (clearing local when internet is set). */
static inline uint32_t MimeNlmToNpState(uint32_t conn)
{
    uint32_t s = 0;
    if (conn & MIME_NLM_CONN_IPV4_INTERNET)
        s |= MIME_NP_STATE_IPV4_INTERNET;
    else if (conn & (MIME_NLM_CONN_IPV4_LOCALNETWORK | MIME_NLM_CONN_IPV4_SUBNET))
        s |= MIME_NP_STATE_IPV4_LOCAL;

    if (conn & MIME_NLM_CONN_IPV6_INTERNET)
        s |= MIME_NP_STATE_IPV6_INTERNET;
    else if (conn & (MIME_NLM_CONN_IPV6_LOCALNETWORK | MIME_NLM_CONN_IPV6_SUBNET))
        s |= MIME_NP_STATE_IPV6_LOCAL;

    return s ? (s | MIME_NP_STATE_CONNECTED) : 0;
}

/* ------------------------------------------------------------------ Fixed x64/x86 pipe wire protocol */

#define MIME_NLM_PIPE_NAME_W L"\\\\.\\pipe\\MimeNetProfM"
#define MIME_NLM_WIRE_MAGIC   0x4D4C4E4Du /* 'MNLM' */
#define MIME_NLM_WIRE_VERSION 1u
#define MIME_NLM_MAX_NETS     32u
#define MIME_NLM_MAX_CONNS    32u
#define MIME_NLM_STR_MAX      128u

enum {
    MIME_NLM_OP_QUERY_SNAPSHOT = 1,
    MIME_NLM_OP_SET_NAME       = 2,
    MIME_NLM_OP_SET_DESC       = 3,
    MIME_NLM_OP_SET_CATEGORY   = 4,
    MIME_NLM_OP_WAIT_CHANGE    = 5,
    MIME_NLM_OP_REFRESH        = 6,
};

typedef struct MIME_NLM_GUID {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t Data4[8];
} MIME_NLM_GUID;

typedef struct MIME_NLM_REQ {
    uint32_t magic;
    uint32_t version;
    uint32_t op;
    uint32_t param;          /* category or timeout_ms */
    uint64_t generation;     /* last seen generation for WAIT_CHANGE */
    MIME_NLM_GUID target_id; /* network GUID for SET_* */
    uint16_t text[MIME_NLM_STR_MAX];
} MIME_NLM_REQ;

typedef struct MIME_NLM_WIRE_NET {
    MIME_NLM_GUID network_id;
    uint32_t connectivity;
    uint32_t category;
    uint32_t domain_type;
    uint32_t connected;
    uint32_t v4_probe;
    uint32_t v6_probe;
    uint32_t created_low;
    uint32_t created_high;
    uint32_t connected_low;
    uint32_t connected_high;
    uint16_t name[MIME_NLM_STR_MAX];
    uint16_t description[MIME_NLM_STR_MAX];
} MIME_NLM_WIRE_NET;

typedef struct MIME_NLM_WIRE_CONN {
    MIME_NLM_GUID connection_id;
    MIME_NLM_GUID adapter_id;
    MIME_NLM_GUID network_id;
    uint32_t connectivity;
    uint32_t domain_type;
    uint32_t cost;
    uint32_t connected;
    uint32_t v4_probe;
    uint32_t v6_probe;
} MIME_NLM_WIRE_CONN;

typedef struct MIME_NLM_RESP {
    uint32_t magic;
    uint32_t version;
    int32_t hr;
    uint32_t machine_connectivity;
    uint32_t machine_cost;
    uint32_t net_count;
    uint32_t conn_count;
    uint32_t changed;
    uint64_t generation;
    MIME_NLM_WIRE_NET nets[MIME_NLM_MAX_NETS];
    MIME_NLM_WIRE_CONN conns[MIME_NLM_MAX_CONNS];
} MIME_NLM_RESP;

_Static_assert(sizeof(MIME_NLM_GUID) == 16, "MIME_NLM_GUID size");
_Static_assert(sizeof(MIME_NLM_REQ) == 296, "MIME_NLM_REQ x64/x86 ABI");
_Static_assert(sizeof(MIME_NLM_WIRE_NET) == 568, "MIME_NLM_WIRE_NET x64/x86 ABI");
_Static_assert(sizeof(MIME_NLM_WIRE_CONN) == 72, "MIME_NLM_WIRE_CONN x64/x86 ABI");
_Static_assert(offsetof(MIME_NLM_RESP, generation) == 32, "MIME_NLM_RESP.generation offset");
_Static_assert(offsetof(MIME_NLM_RESP, nets) == 40, "MIME_NLM_RESP.nets offset");

/* Validate a received response buffer against magic, version, and count bounds. */
static inline int MimeNlmValidateResp(const void *buf, size_t len)
{
    if (!buf || len < sizeof(MIME_NLM_RESP))
        return 0;
    const MIME_NLM_RESP *r = (const MIME_NLM_RESP *)buf;
    if (r->magic != MIME_NLM_WIRE_MAGIC || r->version != MIME_NLM_WIRE_VERSION)
        return 0;
    if (r->net_count > MIME_NLM_MAX_NETS || r->conn_count > MIME_NLM_MAX_CONNS)
        return 0;
    return 1;
}

/* Validate a received request buffer against magic, version, and op bounds. */
static inline int MimeNlmValidateReq(const void *buf, size_t len)
{
    if (!buf || len < sizeof(MIME_NLM_REQ))
        return 0;
    const MIME_NLM_REQ *q = (const MIME_NLM_REQ *)buf;
    if (q->magic != MIME_NLM_WIRE_MAGIC || q->version != MIME_NLM_WIRE_VERSION)
        return 0;
    if (q->op < MIME_NLM_OP_QUERY_SNAPSHOT || q->op > MIME_NLM_OP_REFRESH)
        return 0;
    return 1;
}

#ifdef __cplusplus
}
#endif

#endif
