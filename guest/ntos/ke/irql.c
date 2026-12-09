/*
 * irql, spin locks and fast mutexes.
 *
 * irql up to DISPATCH_LEVEL is a per processor software value that only
 * defers dispatching and dpcs. higher levels also mask interrupts.
 */
#include "../ntos.h"

KIRQL NTAPI KeGetCurrentIrql(void)
{
    return KiCurrentIrql();
}

/*
 * code below dispatch level can be preempted and moved to another processor, so the level is read and written with
 * interrupts off: otherwise a move between the two raises the processor the thread left.
 */
KIRQL NTAPI KfRaiseIrql(KIRQL irql)
{
    ULONG64 state = KiDisableInterrupts();
    PKPCR pcr = KeGetPcr();
    KIRQL old = pcr->Irql;
    if (irql < old)
        KeBugCheckEx(0x00000009, old, irql, 0, 0); /* IRQL_NOT_GREATER_OR_EQUAL. */
#ifdef __x86_64__
    if (irql >= DISPATCH_LEVEL && old < DISPATCH_LEVEL)
        KiForeignRaiseIrql();
#endif
    pcr->Irql = irql;
    if (irql > DISPATCH_LEVEL && old <= DISPATCH_LEVEL)
        pcr->SavedInterruptState = state;
    else
        KiRestoreInterrupts(state);
    return old;
}

KIRQL NTAPI KeRaiseIrqlToDpcLevel(void)
{
    return KfRaiseIrql(DISPATCH_LEVEL);
}

void NTAPI KeLowerIrql(KIRQL irql)
{
    ULONG64 state = KiDisableInterrupts();
    PKPCR pcr = KeGetPcr();
    KIRQL old = pcr->Irql;
    if (irql > old)
        KeBugCheckEx(0x0000000A, old, irql, 0, 0); /* IRQL_NOT_LESS_OR_EQUAL. */
    pcr->Irql = irql;
    if (old > DISPATCH_LEVEL && irql <= DISPATCH_LEVEL)
        KiRestoreInterrupts(pcr->SavedInterruptState);
    else if (old <= DISPATCH_LEVEL)
        KiRestoreInterrupts(state);
    if (irql < DISPATCH_LEVEL && (pcr->CurrentPrcb->DpcPending || pcr->CurrentPrcb->DispatchPending) &&
        KiInterruptsEnabled())
        KiDispatchPendingWork();
#ifdef __x86_64__
    if (irql < DISPATCH_LEVEL)
        KiForeignLowerIrql();
#endif
}

/* spin locks: the kernel lock already excludes other processors, raising irql covers this one. */
KIRQL NTAPI KeAcquireSpinLockRaiseToDpc(PKSPIN_LOCK lock)
{
    KIRQL old = KfRaiseIrql(DISPATCH_LEVEL);
    *lock = 1;
    return old;
}

void NTAPI KeReleaseSpinLock(PKSPIN_LOCK lock, KIRQL irql)
{
    *lock = 0;
    KeLowerIrql(irql);
}

void NTAPI KeAcquireSpinLockAtDpcLevel(PKSPIN_LOCK lock)
{
    *lock = 1;
}

void NTAPI KeReleaseSpinLockFromDpcLevel(PKSPIN_LOCK lock)
{
    *lock = 0;
}

#define SYNCH_LEVEL 12

KIRQL NTAPI KeAcquireSpinLockRaiseToSynch(PKSPIN_LOCK lock)
{
    KIRQL old = KfRaiseIrql(SYNCH_LEVEL);
    *lock = 1;
    return old;
}

/* a dpc runs at dispatch level already, but the routines stay callable from below it. */
KIRQL NTAPI KeAcquireSpinLockForDpc(PKSPIN_LOCK lock)
{
    KIRQL old = KiCurrentIrql() < DISPATCH_LEVEL ? KfRaiseIrql(DISPATCH_LEVEL) : DISPATCH_LEVEL;
    *lock = 1;
    return old;
}

void NTAPI KeReleaseSpinLockForDpc(PKSPIN_LOCK lock, KIRQL irql)
{
    KeReleaseSpinLock(lock, irql);
}

BOOLEAN FASTCALL KeTryToAcquireSpinLockAtDpcLevel(PKSPIN_LOCK lock)
{
    KSPIN_LOCK expected = 0;
    return __atomic_compare_exchange_n(lock, &expected, 1, FALSE, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

BOOLEAN FASTCALL KeTestSpinLock(PKSPIN_LOCK lock)
{
    return *lock == 0;
}

/*
 * the locks windows points every processor's lock queue at, KSPIN_LOCK_QUEUE_NUMBER for KeAcquireQueuedSpinLock.
 * the other numbers have no lock on windows 26300 either.
 */
static struct {
    KSPIN_LOCK Lock;
} __attribute__((aligned(64))) g_queued_locks[LockQueueMaximumLock];

void KiInitializeLockQueue(PKSPIN_LOCK_QUEUE queue)
{
    static const UCHAR numbers[] = {
        LockQueueVacbLock,       LockQueueMasterLock,       LockQueueNonPagedPoolLock, LockQueueIoCancelLock,
        LockQueueIoVpbLock,      LockQueueIoDatabaseLock,   LockQueueIoCompletionLock, LockQueueNtfsStructLock,
        LockQueueAfdWorkQueueLock, LockQueueBcbLock,
    };
    memset(queue, 0, sizeof(KSPIN_LOCK_QUEUE) * LockQueueMaximumLock);
    for (ULONG i = 0; i < RTL_NUMBER_OF(numbers); i++)
        queue[numbers[i]].Lock = &g_queued_locks[numbers[i]].Lock;
}

/* the lock word holds the last queue entry as on windows, which the kernel lock keeps from ever being contended. */
static void queue_acquire(PKSPIN_LOCK_QUEUE entry)
{
    entry->Next = nullptr;
    *entry->Lock = (KSPIN_LOCK)entry;
}

static void queue_release(PKSPIN_LOCK_QUEUE entry)
{
    *entry->Lock = 0;
    entry->Next = nullptr;
}

#ifdef __x86_64__
static PKSPIN_LOCK_QUEUE numbered(ULONG number)
{
    return &KeGetPcr()->LockArray[number];
}
#else
static KSPIN_LOCK_QUEUE g_lock_queue[LockQueueMaximumLock];

static PKSPIN_LOCK_QUEUE numbered(ULONG number)
{
    if (!g_lock_queue[LockQueueMasterLock].Lock)
        KiInitializeLockQueue(g_lock_queue);
    return &g_lock_queue[number];
}
#endif

KIRQL FASTCALL KeAcquireQueuedSpinLock(ULONG number)
{
    KIRQL old = KfRaiseIrql(DISPATCH_LEVEL);
    queue_acquire(numbered(number));
    return old;
}

KIRQL FASTCALL KeAcquireQueuedSpinLockRaiseToSynch(ULONG number)
{
    KIRQL old = KfRaiseIrql(SYNCH_LEVEL);
    queue_acquire(numbered(number));
    return old;
}

void FASTCALL KeReleaseQueuedSpinLock(ULONG number, KIRQL irql)
{
    queue_release(numbered(number));
    KeLowerIrql(irql);
}

static LOGICAL try_numbered(ULONG number, KIRQL level, PKIRQL old)
{
    KIRQL irql = KfRaiseIrql(level);
    PKSPIN_LOCK_QUEUE entry = numbered(number);
    if (*entry->Lock) {
        KeLowerIrql(irql);
        return FALSE;
    }
    queue_acquire(entry);
    *old = irql;
    return TRUE;
}

LOGICAL FASTCALL KeTryToAcquireQueuedSpinLock(ULONG number, PKIRQL old)
{
    return try_numbered(number, DISPATCH_LEVEL, old);
}

LOGICAL FASTCALL KeTryToAcquireQueuedSpinLockRaiseToSynch(ULONG number, PKIRQL old)
{
    return try_numbered(number, SYNCH_LEVEL, old);
}

void FASTCALL KeAcquireInStackQueuedSpinLock(PKSPIN_LOCK lock, PKLOCK_QUEUE_HANDLE handle)
{
    handle->OldIrql = KfRaiseIrql(DISPATCH_LEVEL);
    handle->LockQueue.Lock = lock;
    queue_acquire(&handle->LockQueue);
}

void FASTCALL KeAcquireInStackQueuedSpinLockRaiseToSynch(PKSPIN_LOCK lock, PKLOCK_QUEUE_HANDLE handle)
{
    handle->OldIrql = KfRaiseIrql(SYNCH_LEVEL);
    handle->LockQueue.Lock = lock;
    queue_acquire(&handle->LockQueue);
}

void FASTCALL KeAcquireInStackQueuedSpinLockAtDpcLevel(PKSPIN_LOCK lock, PKLOCK_QUEUE_HANDLE handle)
{
    handle->LockQueue.Lock = lock;
    queue_acquire(&handle->LockQueue);
}

void NTAPI KeAcquireInStackQueuedSpinLockForDpc(PKSPIN_LOCK lock, PKLOCK_QUEUE_HANDLE handle)
{
    handle->OldIrql = KiCurrentIrql() < DISPATCH_LEVEL ? KfRaiseIrql(DISPATCH_LEVEL) : DISPATCH_LEVEL;
    handle->LockQueue.Lock = lock;
    queue_acquire(&handle->LockQueue);
}

void FASTCALL KeReleaseInStackQueuedSpinLock(PKLOCK_QUEUE_HANDLE handle)
{
    queue_release(&handle->LockQueue);
    KeLowerIrql(handle->OldIrql);
}

void FASTCALL KeReleaseInStackQueuedSpinLockFromDpcLevel(PKLOCK_QUEUE_HANDLE handle)
{
    queue_release(&handle->LockQueue);
}

void NTAPI KeReleaseInStackQueuedSpinLockForDpc(PKLOCK_QUEUE_HANDLE handle)
{
    KeReleaseInStackQueuedSpinLock(handle);
}

/* EX_SPIN_LOCK: the top bit for the exclusive owner, the shared owners counted below it. */
#define EX_SPIN_EXCLUSIVE 0x80000000u

static BOOLEAN ex_try_shared(volatile LONG *lock)
{
    LONG v = __atomic_load_n(lock, __ATOMIC_RELAXED);
    for (;;) {
        if (v & EX_SPIN_EXCLUSIVE)
            return FALSE;
        if (__atomic_compare_exchange_n(lock, &v, v + 1, TRUE, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return TRUE;
    }
}

static BOOLEAN ex_try_exclusive(volatile LONG *lock)
{
    LONG expected = 0;
    return __atomic_compare_exchange_n(lock, &expected, (LONG)EX_SPIN_EXCLUSIVE, FALSE, __ATOMIC_ACQUIRE,
                                       __ATOMIC_RELAXED);
}

static void ex_wait(volatile LONG *lock, BOOLEAN (*take)(volatile LONG *))
{
    while (!take(lock))
        KiPause();
}

KIRQL NTAPI ExAcquireSpinLockShared(volatile LONG *lock)
{
    KIRQL old = KfRaiseIrql(DISPATCH_LEVEL);
    ex_wait(lock, ex_try_shared);
    return old;
}

void NTAPI ExAcquireSpinLockSharedAtDpcLevel(volatile LONG *lock)
{
    ex_wait(lock, ex_try_shared);
}

KIRQL NTAPI ExAcquireSpinLockExclusive(volatile LONG *lock)
{
    KIRQL old = KfRaiseIrql(DISPATCH_LEVEL);
    ex_wait(lock, ex_try_exclusive);
    return old;
}

void NTAPI ExAcquireSpinLockExclusiveAtDpcLevel(volatile LONG *lock)
{
    ex_wait(lock, ex_try_exclusive);
}

LOGICAL NTAPI ExTryAcquireSpinLockSharedAtDpcLevel(volatile LONG *lock)
{
    return ex_try_shared(lock);
}

LOGICAL NTAPI ExTryAcquireSpinLockExclusiveAtDpcLevel(volatile LONG *lock)
{
    return ex_try_exclusive(lock);
}

void NTAPI ExReleaseSpinLockSharedFromDpcLevel(volatile LONG *lock)
{
    __atomic_fetch_sub(lock, 1, __ATOMIC_RELEASE);
}

void NTAPI ExReleaseSpinLockShared(volatile LONG *lock, KIRQL irql)
{
    __atomic_fetch_sub(lock, 1, __ATOMIC_RELEASE);
    KeLowerIrql(irql);
}

void NTAPI ExReleaseSpinLockExclusiveFromDpcLevel(volatile LONG *lock)
{
    __atomic_store_n(lock, 0, __ATOMIC_RELEASE);
}

void NTAPI ExReleaseSpinLockExclusive(volatile LONG *lock, KIRQL irql)
{
    __atomic_store_n(lock, 0, __ATOMIC_RELEASE);
    KeLowerIrql(irql);
}

/* only the one shared owner can become the exclusive one. */
LOGICAL NTAPI ExTryConvertSharedSpinLockExclusive(volatile LONG *lock)
{
    LONG expected = 1;
    return __atomic_compare_exchange_n(lock, &expected, (LONG)EX_SPIN_EXCLUSIVE, FALSE, __ATOMIC_ACQ_REL,
                                       __ATOMIC_RELAXED);
}

void NTAPI KeEnterCriticalRegion(void)
{
    KiCurrentThread()->KernelApcDisable--;
}

void NTAPI KeLeaveCriticalRegion(void)
{
    PKTHREAD t = KiCurrentThread();
    if (++t->KernelApcDisable == 0 && t->KernelApcPending && KeGetPcr()->Irql == PASSIVE_LEVEL)
        KiDeliverApcs(KernelMode, nullptr);
}

void NTAPI KeEnterGuardedRegion(void)
{
    KiCurrentThread()->SpecialApcDisable--;
}

void NTAPI KeLeaveGuardedRegion(void)
{
    PKTHREAD t = KiCurrentThread();
    if (++t->SpecialApcDisable == 0 && t->KernelApcPending && KeGetPcr()->Irql == PASSIVE_LEVEL)
        KiDeliverApcs(KernelMode, nullptr);
}

/* fast mutexes are a count backed by a synchronization event. */
void NTAPI ExInitializeFastMutex(PFAST_MUTEX mutex)
{
    mutex->Count = 1;
    mutex->Owner = nullptr;
    mutex->Contention = 0;
    KeInitializeEvent(&mutex->Event, SynchronizationEvent, FALSE);
}

void FASTCALL ExAcquireFastMutexUnsafe(PFAST_MUTEX mutex)
{
    PKTHREAD self = KiCurrentThread();
    if (mutex->Owner == self)
        KeBugCheckEx(0x000000E5, (ULONG_PTR)mutex, 0, 0, 0); /* recursive acquisition. */
    if (__atomic_sub_fetch(&mutex->Count, 1, __ATOMIC_ACQUIRE) != 0) {
        mutex->Contention++;
        while (KeWaitForSingleObject(&mutex->Event, WrFastMutex, KernelMode, FALSE, nullptr) != STATUS_SUCCESS)
            ;
    }
    mutex->Owner = self;
}

void FASTCALL ExReleaseFastMutexUnsafe(PFAST_MUTEX mutex)
{
    mutex->Owner = nullptr;
    if (__atomic_add_fetch(&mutex->Count, 1, __ATOMIC_RELEASE) != 1)
        KeSetEvent(&mutex->Event, 0, FALSE);
}

/* the mutex when it is free, nothing when it is not. */
static BOOLEAN try_fast_mutex(PFAST_MUTEX mutex)
{
    LONG expected = 1;
    if (!__atomic_compare_exchange_n(&mutex->Count, &expected, 0, FALSE, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return FALSE;
    mutex->Owner = KiCurrentThread();
    return TRUE;
}

BOOLEAN FASTCALL ExTryToAcquireFastMutex(PFAST_MUTEX mutex)
{
    KeEnterCriticalRegion();
    if (try_fast_mutex(mutex))
        return TRUE;
    KeLeaveCriticalRegion();
    return FALSE;
}

BOOLEAN NTAPI KeTryToAcquireGuardedMutex(PKGUARDED_MUTEX mutex)
{
    KeEnterGuardedRegion();
    if (try_fast_mutex(mutex))
        return TRUE;
    KeLeaveGuardedRegion();
    return FALSE;
}

void FASTCALL ExAcquireFastMutex(PFAST_MUTEX mutex)
{
    KeEnterCriticalRegion();
    ExAcquireFastMutexUnsafe(mutex);
}

void FASTCALL ExReleaseFastMutex(PFAST_MUTEX mutex)
{
    ExReleaseFastMutexUnsafe(mutex);
    KeLeaveCriticalRegion();
}

void NTAPI KeInitializeGuardedMutex(PKGUARDED_MUTEX mutex)
{
    ExInitializeFastMutex(mutex);
}

void NTAPI KeAcquireGuardedMutex(PKGUARDED_MUTEX mutex)
{
    KeEnterGuardedRegion();
    ExAcquireFastMutexUnsafe(mutex);
}

void NTAPI KeReleaseGuardedMutex(PKGUARDED_MUTEX mutex)
{
    ExReleaseFastMutexUnsafe(mutex);
    KeLeaveGuardedRegion();
}

/*
 * push locks with direct event-driven waiter handoff, supporting both exclusive and shared holders.
 * bit 0: locked; bit 1: waiters queued (bits 4..63 point to a 16-byte aligned wait block head whose
 * ShareCount tracks active shared owners, or 0 when held exclusively); when bit 1 is 0, bits 4..63
 * hold the shared owner count directly.
 */
#define PUSH_LOCK_LOCKED ((ULONG_PTR)0x1)
#define PUSH_LOCK_WAITING ((ULONG_PTR)0x2)
#define PUSH_LOCK_PTR_MASK (~(ULONG_PTR)0xF)
#define PUSH_LOCK_SHARE ((ULONG_PTR)0x10)

typedef struct _EX_PUSH_LOCK_WAIT_BLOCK {
    struct _EX_PUSH_LOCK_WAIT_BLOCK *Next;
    KEVENT Event;
    ULONG ShareCount;
    BOOLEAN Exclusive;
} __attribute__((aligned(16))) EX_PUSH_LOCK_WAIT_BLOCK;

static KSPIN_LOCK g_push_lock_spin;

void NTAPI ExInitializePushLock(PEX_PUSH_LOCK lock)
{
    lock->Value = 0;
}

/* g_push_lock_spin held; hands off lock ownership to queued waiter(s) and releases g_push_lock_spin. */
static void push_lock_wake_locked(PEX_PUSH_LOCK lock, EX_PUSH_LOCK_WAIT_BLOCK *head, KIRQL old)
{
    if (!head) {
        __atomic_store_n(&lock->Value, 0, __ATOMIC_RELEASE);
        KeReleaseSpinLock(&g_push_lock_spin, old);
        return;
    }
    EX_PUSH_LOCK_WAIT_BLOCK **prev = &head;
    while ((*prev)->Next)
        prev = &(*prev)->Next;
    EX_PUSH_LOCK_WAIT_BLOCK *oldest = *prev;
    if (oldest->Exclusive) {
        *prev = nullptr;
        __atomic_store_n(&lock->Value, head ? ((ULONG_PTR)head | PUSH_LOCK_LOCKED | PUSH_LOCK_WAITING) : PUSH_LOCK_LOCKED,
                         __ATOMIC_RELEASE);
        KeReleaseSpinLock(&g_push_lock_spin, old);
        KeSetEvent(&oldest->Event, IO_NO_INCREMENT, FALSE);
        return;
    }
    /* wake all waiting shared readers together. */
    EX_PUSH_LOCK_WAIT_BLOCK *wake = nullptr;
    ULONG woken = 0;
    EX_PUSH_LOCK_WAIT_BLOCK **pp = &head;
    while (*pp) {
        if (!(*pp)->Exclusive) {
            EX_PUSH_LOCK_WAIT_BLOCK *w = *pp;
            *pp = w->Next;
            w->Next = wake;
            wake = w;
            woken++;
        } else {
            pp = &(*pp)->Next;
        }
    }
    if (head) {
        head->ShareCount = woken;
        __atomic_store_n(&lock->Value, (ULONG_PTR)head | PUSH_LOCK_LOCKED | PUSH_LOCK_WAITING, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&lock->Value, ((ULONG_PTR)woken << 4) | PUSH_LOCK_LOCKED, __ATOMIC_RELEASE);
    }
    KeReleaseSpinLock(&g_push_lock_spin, old);
    while (wake) {
        EX_PUSH_LOCK_WAIT_BLOCK *next = wake->Next;
        KeSetEvent(&wake->Event, IO_NO_INCREMENT, FALSE);
        wake = next;
    }
}

void FASTCALL ExfAcquirePushLockExclusive(PEX_PUSH_LOCK lock)
{
    ULONG_PTR expected = 0;
    if (__atomic_compare_exchange_n(&lock->Value, &expected, PUSH_LOCK_LOCKED, FALSE, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return;
    if (KiCurrentIrql() >= DISPATCH_LEVEL) {
        for (;;) {
            expected = 0;
            if (__atomic_compare_exchange_n(&lock->Value, &expected, PUSH_LOCK_LOCKED, FALSE, __ATOMIC_ACQUIRE,
                                            __ATOMIC_RELAXED))
                return;
            KiPause();
        }
    }
    EX_PUSH_LOCK_WAIT_BLOCK wb;
    KeInitializeEvent(&wb.Event, SynchronizationEvent, FALSE);
    wb.Exclusive = TRUE;
    KIRQL old;
    KeAcquireSpinLock(&g_push_lock_spin, &old);
    for (;;) {
        ULONG_PTR v = __atomic_load_n(&lock->Value, __ATOMIC_ACQUIRE);
        if (v == 0) {
            if (__atomic_compare_exchange_n(&lock->Value, &v, PUSH_LOCK_LOCKED, FALSE, __ATOMIC_ACQUIRE,
                                            __ATOMIC_RELAXED)) {
                KeReleaseSpinLock(&g_push_lock_spin, old);
                return;
            }
            continue;
        }
        if (v & PUSH_LOCK_WAITING) {
            EX_PUSH_LOCK_WAIT_BLOCK *head = (EX_PUSH_LOCK_WAIT_BLOCK *)(v & PUSH_LOCK_PTR_MASK);
            wb.Next = head;
            wb.ShareCount = head->ShareCount;
            head->ShareCount = 0;
            __atomic_store_n(&lock->Value, (ULONG_PTR)&wb | PUSH_LOCK_LOCKED | PUSH_LOCK_WAITING, __ATOMIC_RELEASE);
            break;
        }
        wb.Next = nullptr;
        wb.ShareCount = (ULONG)(v >> 4);
        if (__atomic_compare_exchange_n(&lock->Value, &v, (ULONG_PTR)&wb | PUSH_LOCK_LOCKED | PUSH_LOCK_WAITING, FALSE,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED))
            break;
    }
    KeReleaseSpinLock(&g_push_lock_spin, old);
    KeWaitForSingleObject(&wb.Event, Executive, KernelMode, FALSE, nullptr);
}

void FASTCALL ExfReleasePushLockExclusive(PEX_PUSH_LOCK lock)
{
    ULONG_PTR expected = PUSH_LOCK_LOCKED;
    if (__atomic_compare_exchange_n(&lock->Value, &expected, 0, FALSE, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        return;
    KIRQL old;
    KeAcquireSpinLock(&g_push_lock_spin, &old);
    ULONG_PTR v = __atomic_load_n(&lock->Value, __ATOMIC_ACQUIRE);
    if (!(v & PUSH_LOCK_WAITING)) {
        __atomic_store_n(&lock->Value, 0, __ATOMIC_RELEASE);
        KeReleaseSpinLock(&g_push_lock_spin, old);
        return;
    }
    EX_PUSH_LOCK_WAIT_BLOCK *head = (EX_PUSH_LOCK_WAIT_BLOCK *)(v & PUSH_LOCK_PTR_MASK);
    push_lock_wake_locked(lock, head, old);
}

void FASTCALL ExfAcquirePushLockShared(PEX_PUSH_LOCK lock)
{
    ULONG_PTR v = __atomic_load_n(&lock->Value, __ATOMIC_RELAXED);
    while (v == 0 || ((v & (PUSH_LOCK_LOCKED | PUSH_LOCK_WAITING)) == PUSH_LOCK_LOCKED && v >= PUSH_LOCK_SHARE)) {
        ULONG_PTR next = v ? v + PUSH_LOCK_SHARE : (PUSH_LOCK_SHARE | PUSH_LOCK_LOCKED);
        if (__atomic_compare_exchange_n(&lock->Value, &v, next, TRUE, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return;
    }
    if (KiCurrentIrql() >= DISPATCH_LEVEL) {
        for (;;) {
            v = __atomic_load_n(&lock->Value, __ATOMIC_RELAXED);
            if (v == 0 || ((v & (PUSH_LOCK_LOCKED | PUSH_LOCK_WAITING)) == PUSH_LOCK_LOCKED && v >= PUSH_LOCK_SHARE)) {
                ULONG_PTR next = v ? v + PUSH_LOCK_SHARE : (PUSH_LOCK_SHARE | PUSH_LOCK_LOCKED);
                if (__atomic_compare_exchange_n(&lock->Value, &v, next, TRUE, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
                    return;
                continue;
            }
            KiPause();
        }
    }
    EX_PUSH_LOCK_WAIT_BLOCK wb;
    KeInitializeEvent(&wb.Event, SynchronizationEvent, FALSE);
    wb.Exclusive = FALSE;
    KIRQL old;
    KeAcquireSpinLock(&g_push_lock_spin, &old);
    for (;;) {
        v = __atomic_load_n(&lock->Value, __ATOMIC_ACQUIRE);
        if (v == 0 || ((v & (PUSH_LOCK_LOCKED | PUSH_LOCK_WAITING)) == PUSH_LOCK_LOCKED && v >= PUSH_LOCK_SHARE)) {
            ULONG_PTR next = v ? v + PUSH_LOCK_SHARE : (PUSH_LOCK_SHARE | PUSH_LOCK_LOCKED);
            if (__atomic_compare_exchange_n(&lock->Value, &v, next, TRUE, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                KeReleaseSpinLock(&g_push_lock_spin, old);
                return;
            }
            continue;
        }
        if (v & PUSH_LOCK_WAITING) {
            EX_PUSH_LOCK_WAIT_BLOCK *head = (EX_PUSH_LOCK_WAIT_BLOCK *)(v & PUSH_LOCK_PTR_MASK);
            wb.Next = head;
            wb.ShareCount = head->ShareCount;
            head->ShareCount = 0;
            __atomic_store_n(&lock->Value, (ULONG_PTR)&wb | PUSH_LOCK_LOCKED | PUSH_LOCK_WAITING, __ATOMIC_RELEASE);
            break;
        }
        wb.Next = nullptr;
        wb.ShareCount = 0;
        if (__atomic_compare_exchange_n(&lock->Value, &v, (ULONG_PTR)&wb | PUSH_LOCK_LOCKED | PUSH_LOCK_WAITING, FALSE,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED))
            break;
    }
    KeReleaseSpinLock(&g_push_lock_spin, old);
    KeWaitForSingleObject(&wb.Event, Executive, KernelMode, FALSE, nullptr);
}

BOOLEAN NTAPI ExTryAcquirePushLockExclusiveEx(PEX_PUSH_LOCK lock, ULONG flags)
{
    (void)flags;
    ULONG_PTR expected = 0;
    return __atomic_compare_exchange_n(&lock->Value, &expected, PUSH_LOCK_LOCKED, FALSE, __ATOMIC_ACQUIRE,
                                       __ATOMIC_RELAXED);
}

BOOLEAN NTAPI ExTryAcquirePushLockSharedEx(PEX_PUSH_LOCK lock, ULONG flags)
{
    (void)flags;
    ULONG_PTR v = __atomic_load_n(&lock->Value, __ATOMIC_RELAXED);
    while (v == 0 || ((v & (PUSH_LOCK_LOCKED | PUSH_LOCK_WAITING)) == PUSH_LOCK_LOCKED && v >= PUSH_LOCK_SHARE)) {
        ULONG_PTR next = v ? v + PUSH_LOCK_SHARE : (PUSH_LOCK_SHARE | PUSH_LOCK_LOCKED);
        if (__atomic_compare_exchange_n(&lock->Value, &v, next, TRUE, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
            return TRUE;
    }
    return FALSE;
}

void FASTCALL ExfReleasePushLockShared(PEX_PUSH_LOCK lock)
{
    ULONG_PTR v = __atomic_load_n(&lock->Value, __ATOMIC_RELAXED);
    while (!(v & PUSH_LOCK_WAITING)) {
        ULONG_PTR next = v - PUSH_LOCK_SHARE;
        if (next < PUSH_LOCK_SHARE)
            next = 0;
        if (__atomic_compare_exchange_n(&lock->Value, &v, next, TRUE, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
            return;
    }
    KIRQL old;
    KeAcquireSpinLock(&g_push_lock_spin, &old);
    v = __atomic_load_n(&lock->Value, __ATOMIC_ACQUIRE);
    if (!(v & PUSH_LOCK_WAITING)) {
        for (;;) {
            ULONG_PTR next = v - PUSH_LOCK_SHARE;
            if (next < PUSH_LOCK_SHARE)
                next = 0;
            if (__atomic_compare_exchange_n(&lock->Value, &v, next, TRUE, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
                break;
        }
        KeReleaseSpinLock(&g_push_lock_spin, old);
        return;
    }
    EX_PUSH_LOCK_WAIT_BLOCK *head = (EX_PUSH_LOCK_WAIT_BLOCK *)(v & PUSH_LOCK_PTR_MASK);
    if (--head->ShareCount > 0) {
        KeReleaseSpinLock(&g_push_lock_spin, old);
        return;
    }
    push_lock_wake_locked(lock, head, old);
}

void FASTCALL ExfReleasePushLock(PEX_PUSH_LOCK lock)
{
    ULONG_PTR v = __atomic_load_n(&lock->Value, __ATOMIC_ACQUIRE);
    if (!(v & PUSH_LOCK_WAITING)) {
        if (v >= PUSH_LOCK_SHARE)
            ExfReleasePushLockShared(lock);
        else
            ExfReleasePushLockExclusive(lock);
        return;
    }
    KIRQL old;
    KeAcquireSpinLock(&g_push_lock_spin, &old);
    v = __atomic_load_n(&lock->Value, __ATOMIC_ACQUIRE);
    if (!(v & PUSH_LOCK_WAITING)) {
        KeReleaseSpinLock(&g_push_lock_spin, old);
        if (v >= PUSH_LOCK_SHARE)
            ExfReleasePushLockShared(lock);
        else
            ExfReleasePushLockExclusive(lock);
        return;
    }
    EX_PUSH_LOCK_WAIT_BLOCK *head = (EX_PUSH_LOCK_WAIT_BLOCK *)(v & PUSH_LOCK_PTR_MASK);
    if (head->ShareCount > 0 && --head->ShareCount > 0) {
        KeReleaseSpinLock(&g_push_lock_spin, old);
        return;
    }
    push_lock_wake_locked(lock, head, old);
}

/* the Ex forms of the wdk, whose flags say only whether the caller left the critical region to them. */
void NTAPI ExAcquirePushLockExclusiveEx(PEX_PUSH_LOCK lock, ULONG flags)
{
    (void)flags;
    ExfAcquirePushLockExclusive(lock);
}

void NTAPI ExReleasePushLockExclusiveEx(PEX_PUSH_LOCK lock, ULONG flags)
{
    (void)flags;
    ExfReleasePushLockExclusive(lock);
}

void NTAPI ExAcquirePushLockSharedEx(PEX_PUSH_LOCK lock, ULONG flags)
{
    (void)flags;
    ExfAcquirePushLockShared(lock);
}

void NTAPI ExReleasePushLockSharedEx(PEX_PUSH_LOCK lock, ULONG flags)
{
    (void)flags;
    ExfReleasePushLockShared(lock);
}

void NTAPI ExReleasePushLockEx(PEX_PUSH_LOCK lock, ULONG flags)
{
    (void)flags;
    ExfReleasePushLock(lock);
}

LOGICAL FASTCALL KeTryToAcquireInStackQueuedSpinLockAtDpcLevel(PKSPIN_LOCK lock, PKLOCK_QUEUE_HANDLE handle)
{
    handle->LockQueue.Next = nullptr;
    handle->LockQueue.Lock = lock;
    if (*lock)
        return FALSE;
    queue_acquire(&handle->LockQueue);
    return TRUE;
}

void FASTCALL KeAcquireGuardedMutexUnsafe(PFAST_MUTEX mutex)
{
    ExAcquireFastMutexUnsafe(mutex);
}

void FASTCALL KeReleaseGuardedMutexUnsafe(PFAST_MUTEX mutex)
{
    ExReleaseFastMutexUnsafe(mutex);
}
