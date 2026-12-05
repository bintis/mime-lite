#include "cm.h"

/*
 * registry callbacks drivers register. the registry does not call them yet: a registration is kept so that the
 * driver's cookie stays valid until it unregisters.
 */

typedef NTSTATUS(NTAPI *EX_CALLBACK_FUNCTION)(PVOID context, PVOID argument1, PVOID argument2);

typedef struct CM_CALLBACK {
    struct CM_CALLBACK *Next;
    EX_CALLBACK_FUNCTION Function;
    PVOID Context;
    LARGE_INTEGER Cookie;
} CM_CALLBACK;

static CM_CALLBACK *g_callbacks;
static KSPIN_LOCK g_lock;
static LONG64 g_next_cookie = 0x1000;

NTSTATUS NTAPI CmRegisterCallbackEx(EX_CALLBACK_FUNCTION function, PCUNICODE_STRING altitude, PVOID driver,
                                    PVOID context, PLARGE_INTEGER cookie, PVOID reserved)
{
    if (!function || !cookie)
        return STATUS_INVALID_PARAMETER;
    CM_CALLBACK *c = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c), KI_TAG('C', 'm', 'C', 'b'));
    if (!c)
        return STATUS_INSUFFICIENT_RESOURCES;
    c->Function = function;
    c->Context = context;
    c->Cookie.QuadPart = __atomic_add_fetch(&g_next_cookie, 1, __ATOMIC_RELAXED);
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    c->Next = g_callbacks;
    g_callbacks = c;
    KeReleaseSpinLock(&g_lock, irql);
    *cookie = c->Cookie;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI CmRegisterCallback(EX_CALLBACK_FUNCTION function, PVOID context, PLARGE_INTEGER cookie)
{
    return CmRegisterCallbackEx(function, nullptr, nullptr, context, cookie, nullptr);
}

NTSTATUS NTAPI CmUnRegisterCallback(LARGE_INTEGER cookie)
{
    CM_CALLBACK *found = nullptr;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    for (CM_CALLBACK **at = &g_callbacks; *at; at = &(*at)->Next) {
        if ((*at)->Cookie.QuadPart == cookie.QuadPart) {
            found = *at;
            *at = found->Next;
            break;
        }
    }
    KeReleaseSpinLock(&g_lock, irql);
    if (!found)
        return STATUS_INVALID_PARAMETER;
    ExFreePool(found);
    return STATUS_SUCCESS;
}

void NTAPI CmGetCallbackVersion(PULONG major, PULONG minor)
{
    if (major)
        *major = 1;
    if (minor)
        *minor = 1;
}

ULONG CmQueryKeyObjectName(PVOID key, PWCHAR out, ULONG capacity);

/* the full name of a key as a counted string in pool, the buffer after the string itself. */
static PUNICODE_STRING key_name(PVOID key)
{
    ExAcquireFastMutex(&CmpLock);
    ULONG chars = CmQueryKeyObjectName(key, nullptr, 0);
    PUNICODE_STRING name = ExAllocatePool2(POOL_FLAG_PAGED, sizeof(UNICODE_STRING) + (chars + 1) * sizeof(WCHAR),
                                           KI_TAG('C', 'm', 'N', 'm'));
    if (name) {
        name->Buffer = (PWCHAR)(name + 1);
        CmQueryKeyObjectName(key, name->Buffer, chars);
        name->Buffer[chars] = 0;
        name->Length = (USHORT)(chars * sizeof(WCHAR));
        name->MaximumLength = (USHORT)((chars + 1) * sizeof(WCHAR));
    }
    ExReleaseFastMutex(&CmpLock);
    return name;
}

/* the id of a key is the node behind it, the same for every handle to the key. */
NTSTATUS NTAPI CmCallbackGetKeyObjectIDEx(PLARGE_INTEGER cookie, PVOID object, PULONG_PTR id,
                                          PCUNICODE_STRING *name, ULONG flags)
{
    if (!object || flags || ObGetObjectType(object) != CmKeyType)
        return STATUS_INVALID_PARAMETER;
    CM_KEY_BODY *body = object;
    if (id)
        *id = (ULONG_PTR)body->Node;
    if (name) {
        *name = key_name(object);
        if (!*name)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    return STATUS_SUCCESS;
}

void NTAPI CmCallbackReleaseKeyObjectIDEx(PCUNICODE_STRING name)
{
    if (name)
        ExFreePool((PVOID)name);
}

/* the older form: the name stays with the key object until it goes. */
NTSTATUS NTAPI CmCallbackGetKeyObjectID(PLARGE_INTEGER cookie, PVOID object, PULONG_PTR id, PCUNICODE_STRING *name)
{
    if (!object || ObGetObjectType(object) != CmKeyType)
        return STATUS_INVALID_PARAMETER;
    CM_KEY_BODY *body = object;
    if (id)
        *id = (ULONG_PTR)body->Node;
    if (!name)
        return STATUS_SUCCESS;
    PUNICODE_STRING kept = __atomic_load_n(&body->CallbackName, __ATOMIC_ACQUIRE);
    if (!kept) {
        PUNICODE_STRING fresh = key_name(object);
        if (!fresh)
            return STATUS_INSUFFICIENT_RESOURCES;
        if (__atomic_compare_exchange_n(&body->CallbackName, &kept, fresh, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            kept = fresh;
        else
            ExFreePool(fresh);
    }
    *name = kept;
    return STATUS_SUCCESS;
}

/* the hives a callback may wait for, by their mount points. */
static const PCWSTR machine_hives[] = {
    L"\\REGISTRY\\MACHINE\\HARDWARE", L"\\REGISTRY\\MACHINE\\SECURITY", L"\\REGISTRY\\MACHINE\\SOFTWARE",
    L"\\REGISTRY\\MACHINE\\SYSTEM",   L"\\REGISTRY\\USER\\.DEFAULT",    L"\\REGISTRY\\MACHINE\\SAM",
    L"\\REGISTRY\\MACHINE\\OSDATA",
};

typedef struct _WORK_QUEUE_ITEM {
    LIST_ENTRY List;
    void(NTAPI *WorkerRoutine)(PVOID parameter);
    PVOID Parameter;
} WORK_QUEUE_ITEM;
NTKERNELAPI void NTAPI ExQueueWorkItem(WORK_QUEUE_ITEM *item, ULONG type);

typedef struct {
    WORK_QUEUE_ITEM Item;
    NTSTATUS(NTAPI *Callback)(PVOID context, PVOID registration);
    PVOID Context;
    KEVENT Done;
} HIVE_LOADED;

static void NTAPI hive_loaded(PVOID parameter)
{
    HIVE_LOADED *h = parameter;
    h->Callback(h->Context, h);
    KeSetEvent(&h->Done, IO_NO_INCREMENT, FALSE);
}

/* mime loads every machine hive before any driver, so the callback is told at once, from a worker. */
NTSTATUS NTAPI CmRegisterMachineHiveLoadedNotification(PVOID callback, PVOID context, PCUNICODE_STRING mount_point,
                                                       PVOID *handle)
{
    if (!callback)
        return STATUS_INVALID_PARAMETER_1;
    if (!mount_point)
        return STATUS_INVALID_PARAMETER_3;
    if (!handle)
        return STATUS_INVALID_PARAMETER_4;
    ULONG i = 0;
    for (; i < RTL_NUMBER_OF(machine_hives); i++) {
        UNICODE_STRING name;
        RtlInitUnicodeString(&name, machine_hives[i]);
        if (RtlEqualUnicodeString(&name, mount_point, TRUE))
            break;
    }
    if (i == RTL_NUMBER_OF(machine_hives))
        return STATUS_OBJECT_PATH_NOT_FOUND;
    HIVE_LOADED *h = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*h), KI_TAG('C', 'M', '9', '2'));
    if (!h)
        return STATUS_INSUFFICIENT_RESOURCES;
    h->Callback = callback;
    h->Context = context;
    KeInitializeEvent(&h->Done, NotificationEvent, FALSE);
    h->Item.WorkerRoutine = hive_loaded;
    h->Item.Parameter = h;
    *handle = h;
    ExQueueWorkItem(&h->Item, 1 /* DelayedWorkQueue */);
    return STATUS_SUCCESS;
}

/* the registration goes once its callback has run. */
void NTAPI CmUnregisterMachineHiveLoadedNotification(PVOID handle)
{
    HIVE_LOADED *h = handle;
    if (!h)
        return;
    KeWaitForSingleObject(&h->Done, Executive, KernelMode, FALSE, nullptr);
    ExFreePool(h);
}

/* the transaction a key was opened in; the registry of mime has no transactions. */
PVOID NTAPI CmGetBoundTransaction(PLARGE_INTEGER cookie, PVOID object)
{
    return nullptr;
}

/* a context a callback keeps with a key object, under its cookie. */
typedef struct OBJECT_CONTEXT {
    struct OBJECT_CONTEXT *Next;
    PVOID Object;
    LONGLONG Cookie;
    PVOID Context;
} OBJECT_CONTEXT;

static OBJECT_CONTEXT *g_object_contexts;

NTSTATUS NTAPI CmSetCallbackObjectContext(PVOID object, PLARGE_INTEGER cookie, PVOID context, PVOID *old)
{
    if (!object || ObGetObjectType(object) != CmKeyType)
        return STATUS_INVALID_PARAMETER_1;
    if (old)
        *old = nullptr;
    OBJECT_CONTEXT *fresh = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*fresh), KI_TAG('C', 'M', 'c', 'c'));
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    OBJECT_CONTEXT *e = g_object_contexts;
    while (e && !(e->Object == object && e->Cookie == cookie->QuadPart))
        e = e->Next;
    NTSTATUS status = STATUS_SUCCESS;
    if (e) {
        if (old)
            *old = e->Context;
        e->Context = context;
    } else {
        CM_CALLBACK *c = g_callbacks;
        while (c && c->Cookie.QuadPart != cookie->QuadPart)
            c = c->Next;
        if (!c) {
            status = STATUS_INVALID_PARAMETER_2;
        } else if (!fresh) {
            status = STATUS_INSUFFICIENT_RESOURCES;
        } else {
            *fresh = (OBJECT_CONTEXT){g_object_contexts, object, cookie->QuadPart, context};
            g_object_contexts = fresh;
            fresh = nullptr;
        }
    }
    KeReleaseSpinLock(&g_lock, irql);
    if (fresh)
        ExFreePool(fresh);
    return status;
}

/* the contexts of a key object going away. */
void CmpDropObjectContexts(PVOID object)
{
    if (!__atomic_load_n(&g_object_contexts, __ATOMIC_ACQUIRE))
        return;
    OBJECT_CONTEXT *gone = nullptr;
    KIRQL irql;
    KeAcquireSpinLock(&g_lock, &irql);
    for (OBJECT_CONTEXT **at = &g_object_contexts; *at;) {
        OBJECT_CONTEXT *e = *at;
        if (e->Object == object) {
            *at = e->Next;
            e->Next = gone;
            gone = e;
        } else {
            at = &e->Next;
        }
    }
    KeReleaseSpinLock(&g_lock, irql);
    while (gone) {
        OBJECT_CONTEXT *next = gone->Next;
        ExFreePool(gone);
        gone = next;
    }
}
