/*
 * the hint table of the running object table. rpcss owns the 251 bytes every program maps for reading; a registration
 * submits the moniker's comparison key over a separate request section, and the service sets the byte of its hash.
 *
 * the hash is the one windows' ole32 computes over the comparison data of a moniker, a wrapped multiply by 3 modulo
 * 251. the comparison key of a non-windows moniker here is its class guid, a bar and its lower case display name.
 */
#ifndef MIME_RPCSS_HINTS_H
#define MIME_RPCSS_HINTS_H

#include <mime/win32/winbase.h>

#define RP_HINT_BYTES 251
#define RP_HINT_KEY_CHARS 260
#define RP_HINT_SLOTS 32

#define RP_HINT_FREE 0
#define RP_HINT_CLAIMED 1
#define RP_HINT_READY 2
#define RP_HINT_DONE 3
#define RP_HINT_REFUSED 4
#define RP_HINT_SERVING 5

typedef struct RP_HINT_SLOT {
    volatile ULONG State;
    ULONG Index;
    DWORD Pid;
    ULONG Reserved;
    ULONG64 Created;
    ULONG64 Tick;
    WCHAR Key[RP_HINT_KEY_CHARS];
} RP_HINT_SLOT;

typedef struct RP_HINT_REQUESTS {
    ULONG Magic;
    ULONG Version;
    ULONG Serial;
    ULONG Reserved;
    RP_HINT_SLOT Slots[RP_HINT_SLOTS];
} RP_HINT_REQUESTS;

#define RP_HINT_MAGIC 0x54485250 /* "PRHT" */
#define RP_HINT_VERSION 1

static inline ULONG RpHintOf(const WCHAR *key)
{
    ULONG hash = 0;
    const BYTE *bytes = (const BYTE *)key;
    SIZE_T chars = 0;
    while (key[chars])
        chars++;
    for (SIZE_T i = 0; i < chars * sizeof(WCHAR); i++)
        hash = (bytes[i] ^ (3 * hash)) % RP_HINT_BYTES;
    return hash;
}

#endif
