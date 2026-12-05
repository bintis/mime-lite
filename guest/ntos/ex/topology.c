/* Guest topology shared by the NT and Win32 interfaces. */
#include "../ntos.h"

#define TOPO_MAX_CACHES 8

static ULONG64 topo_all(void)
{
    ULONG n = HalBootInfo->cpu_count;
    return n >= 64 ? ~0ull : (1ull << n) - 1;
}

/* the processors whose apic ids differ from i's in the low bits only. */
static ULONG64 topo_sharing(ULONG i, ULONG bits)
{
    ULONG count = HalBootInfo->cpu_count;
    ULONG64 mask = 0;
    for (ULONG j = 0; j < count && j < 64; j++)
        if (bits >= 32 || j >> bits == i >> bits)
            mask |= 1ull << j;
    return mask;
}

static ULONG64 topo_cache_mask(ULONG i, const KI_CACHE *cache)
{
    if (!cache->Shared)
        return 1ull << i;
    return cache->ShareBits ? topo_sharing(i, cache->ShareBits) : topo_all();
}

/* the first processor of a set is the one its records are told with. */
static BOOLEAN topo_first(ULONG i, ULONG64 mask)
{
    return (mask & ((1ull << i) - 1)) == 0;
}

/* SYSTEM_LOGICAL_PROCESSOR_INFORMATION: the mask, the relationship, then the cache or the node. */
static PUCHAR topo_old_record(PUCHAR at, ULONG64 mask, ULONG relationship, const KI_CACHE *cache)
{
    memset(at, 0, 32);
    memcpy(at, &mask, sizeof(mask));
    memcpy(at + 8, &relationship, sizeof(relationship));
    if (cache) {
        at[16] = cache->Level;
        at[17] = cache->Associativity;
        memcpy(at + 18, &cache->LineSize, sizeof(USHORT));
        memcpy(at + 20, &cache->Size, sizeof(ULONG));
        memcpy(at + 24, &cache->Type, sizeof(ULONG));
    }
    return at + 32;
}

/*
 * class 73. each core with the caches that are its own, the package before the records of the last core, then the
 * caches several cores share, and the node closes the list.
 */
NTSTATUS ExQueryLogicalProcessors(PVOID info, ULONG length, PULONG returned)
{
    KI_CACHE caches[TOPO_MAX_CACHES];
    ULONG count = HalBootInfo->cpu_count, cache_count = KiQueryCaches(caches, TOPO_MAX_CACHES);
    ULONG smt = KiProcessorSmtBits();
    ULONG need = (count * (1 + 2 * cache_count) + 2) * 32;
    PUCHAR out = ExAllocatePool2(POOL_FLAG_NON_PAGED, need, KI_TAG('T', 'o', 'p', 'o'));
    if (!out)
        return STATUS_INSUFFICIENT_RESOURCES;
    PUCHAR at = out;
    at = topo_old_record(at, topo_all(), 3, nullptr);
    for (ULONG i = 0; i < count; i++) {
        ULONG64 core = topo_sharing(i, smt);
        if (topo_first(i, core)) {
            PUCHAR record = at;
            at = topo_old_record(at, core, 0, nullptr);
            record[16] = (core & (core - 1)) != 0;
        }
        for (ULONG k = 0; k < cache_count; k++) {
            ULONG64 mask = topo_cache_mask(i, &caches[k]);
            if (topo_first(i, mask))
                at = topo_old_record(at, mask, 2, &caches[k]);
        }
    }
    at = topo_old_record(at, topo_all(), 1, nullptr);
    need = (ULONG)(at - out);
    if (returned) {
        NTSTATUS copied = KiCopyToUser(returned, &need, sizeof(need));
        if (!NT_SUCCESS(copied)) {
            ExFreePool(out);
            return copied;
        }
    }
    /* a buffer too short still gets the records that fit whole. */
    ULONG fit = length < need ? length / 32 * 32 : need;
    NTSTATUS status = STATUS_SUCCESS;
    /* measured on windows 11 26300: the four bytes that pad the relationship are not written. */
    for (ULONG at = 0; at < fit && NT_SUCCESS(status); at += 32) {
        status = KiCopyToUser((PUCHAR)info + at, out + at, 12);
        if (NT_SUCCESS(status))
            status = KiCopyToUser((PUCHAR)info + at + 16, out + at + 16, 16);
    }
    ExFreePool(out);
    if (!NT_SUCCESS(status))
        return status;
    return length < need ? STATUS_INFO_LENGTH_MISMATCH : STATUS_SUCCESS;
}

/* a record of SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX with its one group mask where the relationship keeps it. */
static PUCHAR topo_ex_record(PUCHAR at, ULONG relationship, ULONG size, ULONG count_at, ULONG64 mask)
{
    memset(at, 0, size);
    memcpy(at, &relationship, sizeof(relationship));
    memcpy(at + 4, &size, sizeof(size));
    if (count_at) {
        at[count_at] = 1;
        memcpy(at + count_at + 2, &mask, sizeof(mask));
    }
    return at + size;
}

static PUCHAR topo_ex_cache(PUCHAR at, const KI_CACHE *cache, ULONG64 mask)
{
    PUCHAR next = topo_ex_record(at, 2, 0x38, 38, mask);
    at[8] = cache->Level;
    at[9] = cache->Associativity;
    memcpy(at + 10, &cache->LineSize, sizeof(USHORT));
    memcpy(at + 12, &cache->Size, sizeof(ULONG));
    memcpy(at + 16, &cache->Type, sizeof(ULONG));
    return next;
}

/*
 * class 107, asked with a relationship. everything is the package, then the core, the module and the caches first met
 * with each core, the node and the group; the die is only told when asked for, and a node asked as 6 answers as 1.
 */
NTSTATUS ExQueryLogicalProcessorsEx(ULONG relationship, PVOID info, ULONG length, PULONG returned)
{
    enum { CORE, NODE, CACHE, PACKAGE, GROUP, DIE, NODE_EX, MODULE, ALL = 0xFFFF };
    ULONG zero = 0;
    if (relationship > MODULE && relationship != ALL) {
        if (returned)
            KiCopyToUser(returned, &zero, sizeof(zero));
        return STATUS_UNSUCCESSFUL;
    }
    KI_CACHE caches[TOPO_MAX_CACHES];
    ULONG count = HalBootInfo->cpu_count, cache_count = KiQueryCaches(caches, TOPO_MAX_CACHES);
    ULONG smt = KiProcessorSmtBits();
    ULONG need = count * (0x60 + cache_count * 0x38) + cache_count * 0x38 + 0x100;
    PUCHAR out = ExAllocatePool2(POOL_FLAG_NON_PAGED, need, KI_TAG('T', 'o', 'p', 'o'));
    if (!out)
        return STATUS_INSUFFICIENT_RESOURCES;
    BOOLEAN all = relationship == ALL;
    ULONG64 everyone = topo_all();
    PUCHAR at = out;
    if (all || relationship == PACKAGE)
        at = topo_ex_record(at, PACKAGE, 0x30, 30, everyone);
    if (relationship == DIE)
        at = topo_ex_record(at, DIE, 0x30, 30, everyone);
    for (ULONG i = 0; i < count; i++) {
        ULONG64 core = topo_sharing(i, smt);
        if (topo_first(i, core)) {
            if (all || relationship == CORE) {
                PUCHAR record = at;
                at = topo_ex_record(at, CORE, 0x30, 30, core);
                record[8] = (core & (core - 1)) != 0; /* LTP_PC_SMT */
            }
            if (all || relationship == MODULE)
                at = topo_ex_record(at, MODULE, 0x30, 30, core);
        }
        for (ULONG k = 0; k < cache_count && (all || relationship == CACHE); k++) {
            ULONG64 mask = topo_cache_mask(i, &caches[k]);
            if (topo_first(i, mask))
                at = topo_ex_cache(at, &caches[k], mask);
        }
    }
    if (all || relationship == NODE || relationship == NODE_EX)
        at = topo_ex_record(at, NODE, 0x30, 30, everyone);
    if (all || relationship == GROUP) {
        PUCHAR group = at;
        at = topo_ex_record(at, GROUP, 0x50, 0, 0);
        group[8] = group[10] = 1;
        group[32] = group[33] = (UCHAR)count;
        memcpy(group + 72, &everyone, sizeof(everyone));
    }
    need = (ULONG)(at - out);
    if (returned) {
        NTSTATUS copied = KiCopyToUser(returned, &need, sizeof(need));
        if (!NT_SUCCESS(copied)) {
            ExFreePool(out);
            return copied;
        }
    }
    NTSTATUS status = length < need ? STATUS_INFO_LENGTH_MISMATCH : KiCopyToUser(info, out, need);
    ExFreePool(out);
    return status;
}

/* class 175, SYSTEM_CPU_SET_INFORMATION: a set for each processor, with the first processor of its core and of its
   last level cache. */
NTSTATUS ExQueryCpuSets(PVOID info, ULONG length, PULONG returned)
{
    struct {
        ULONG Size, Type, Id;
        USHORT Group;
        UCHAR LogicalProcessorIndex, CoreIndex, LastLevelCacheIndex, NumaNodeIndex, EfficiencyClass, Flags;
        ULONG SchedulingClass;
        ULONG64 AllocationTag;
    } sets[MAXIMUM_PROCESSORS] = {};
    KI_CACHE caches[TOPO_MAX_CACHES];
    ULONG count = HalBootInfo->cpu_count, need = count * sizeof(sets[0]);
    ULONG cache_count = KiQueryCaches(caches, TOPO_MAX_CACHES), smt = KiProcessorSmtBits();
    for (ULONG i = 0; i < count; i++) {
        ULONG64 core = topo_sharing(i, smt);
        ULONG64 last = cache_count ? topo_cache_mask(i, &caches[cache_count - 1]) : 1ull << i;
        sets[i].Size = sizeof(sets[0]);
        sets[i].Id = 0x100 + i;
        sets[i].LogicalProcessorIndex = (UCHAR)i;
        sets[i].CoreIndex = (UCHAR)__builtin_ctzll(core);
        sets[i].LastLevelCacheIndex = (UCHAR)__builtin_ctzll(last);
    }
    if (returned) {
        NTSTATUS copied = KiCopyToUser(returned, &need, sizeof(need));
        if (!NT_SUCCESS(copied))
            return copied;
    }
    return length < need ? STATUS_BUFFER_TOO_SMALL : KiCopyToUser(info, sets, need);
}

