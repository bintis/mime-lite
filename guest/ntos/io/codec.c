/*
 * \Device\MimeCodec: guest kernel bridge for MIME_HC_CODEC software decoders.
 *
 * Each open file handle owns the codec slots it creates. Operations validate slot ownership
 * against the calling FILE_OBJECT so processes cannot hijack or free another process's decoder,
 * and IRP_MJ_CLEANUP / IRP_MJ_CLOSE reclaim every remaining host slot automatically if a process
 * exits or crashes without issuing IOCTL_MIME_CODEC_CLOSE.
 */
#include "../ntos.h"
#include <mime/codec.h>

#define CODEC_CHUNK_MAX_PAGES 64u
#define CODEC_TAG KI_TAG('M', 'C', 'd', 'c')

typedef struct CODEC_FILE {
    ULONG64 OwnedMask;
} CODEC_FILE;

typedef struct CODEC_SLOT_LOCK {
    KMUTEX Mutex;
    PFILE_OBJECT Owner;
    BOOLEAN Active;
} CODEC_SLOT_LOCK;

static KMUTEX g_codec_table_lock;
static CODEC_SLOT_LOCK g_codec_slots[MIME_CODEC_MAX_SLOTS];

static void table_lock(void)
{
    KeWaitForSingleObject(&g_codec_table_lock, Executive, KernelMode, FALSE, nullptr);
}

static void table_unlock(void)
{
    KeReleaseMutex(&g_codec_table_lock, FALSE);
}

static NTSTATUS map_host_status(ULONG64 hc)
{
    switch (hc) {
    case MIME_HC_STATUS_OK:
        return STATUS_SUCCESS;
    case MIME_HC_STATUS_INVALID:
        return STATUS_INVALID_PARAMETER;
    case MIME_HC_STATUS_NOT_FOUND:
        return STATUS_INVALID_HANDLE;
    case MIME_HC_STATUS_NO_MEMORY:
        return STATUS_INSUFFICIENT_RESOURCES;
    case MIME_HC_STATUS_UNSUPPORTED:
        return STATUS_NOT_SUPPORTED;
    default:
        return STATUS_IO_DEVICE_ERROR;
    }
}

/* Allocate a contiguous staging buffer up to want_bytes, stepping down if fragmented. */
static ULONG64 alloc_staging(ULONG want_bytes, ULONG *pages_out)
{
    ULONG want_pages = want_bytes ? (ULONG)BYTES_TO_PAGES(want_bytes) : 1u;
    if (want_pages == 0)
        want_pages = 1u;
    if (want_pages > CODEC_CHUNK_MAX_PAGES)
        want_pages = CODEC_CHUNK_MAX_PAGES;
    for (ULONG p = want_pages; p >= 1u; p >>= 1) {
        ULONG64 pa = MmAllocateContiguous(p);
        if (pa) {
            *pages_out = p;
            return pa;
        }
        if (p == 1u)
            break;
    }
    *pages_out = 0;
    return 0;
}

static NTSTATUS acquire_owned_slot(PFILE_OBJECT file, ULONG handle, CODEC_SLOT_LOCK **slot_out)
{
    if (!file || !file->FsContext || handle == 0 || handle > MIME_CODEC_MAX_SLOTS)
        return STATUS_INVALID_HANDLE;
    ULONG idx = handle - 1u;
    ULONG64 bit = 1ULL << idx;
    CODEC_FILE *cf = (CODEC_FILE *)file->FsContext;

    table_lock();
    if (!(cf->OwnedMask & bit) || !g_codec_slots[idx].Active || g_codec_slots[idx].Owner != file) {
        table_unlock();
        return STATUS_INVALID_HANDLE;
    }
    table_unlock();

    KeWaitForSingleObject(&g_codec_slots[idx].Mutex, Executive, KernelMode, FALSE, nullptr);

    /* Re-verify after taking the per-slot lock in case cleanup raced with this IOCTL. */
    table_lock();
    if (!(cf->OwnedMask & bit) || !g_codec_slots[idx].Active || g_codec_slots[idx].Owner != file) {
        table_unlock();
        KeReleaseMutex(&g_codec_slots[idx].Mutex, FALSE);
        return STATUS_INVALID_HANDLE;
    }
    table_unlock();

    *slot_out = &g_codec_slots[idx];
    return STATUS_SUCCESS;
}

static void release_owned_slot(CODEC_SLOT_LOCK *slot)
{
    KeReleaseMutex(&slot->Mutex, FALSE);
}

static void close_all_owned(PFILE_OBJECT file)
{
    if (!file || !file->FsContext)
        return;
    CODEC_FILE *cf = (CODEC_FILE *)file->FsContext;

    for (;;) {
        ULONG handle = 0;
        table_lock();
        ULONG64 mask = cf->OwnedMask;
        if (mask) {
            for (ULONG i = 0; i < MIME_CODEC_MAX_SLOTS; i++) {
                if (mask & (1ULL << i)) {
                    handle = i + 1u;
                    break;
                }
            }
        }
        table_unlock();
        if (!handle)
            break;

        ULONG idx = handle - 1u;
        KeWaitForSingleObject(&g_codec_slots[idx].Mutex, Executive, KernelMode, FALSE, nullptr);
        BOOLEAN should_close = FALSE;
        table_lock();
        if ((cf->OwnedMask & (1ULL << idx)) && g_codec_slots[idx].Active && g_codec_slots[idx].Owner == file) {
            cf->OwnedMask &= ~(1ULL << idx);
            g_codec_slots[idx].Active = FALSE;
            g_codec_slots[idx].Owner = nullptr;
            should_close = TRUE;
        }
        table_unlock();
        if (should_close) {
            ULONG64 val = 0;
            HalMimeHypercall(MIME_HC_CODEC, MIME_CODEC_OP_CLOSE, handle, 0, 0, 0, 0, &val);
        }
        KeReleaseMutex(&g_codec_slots[idx].Mutex, FALSE);
    }
}

static NTSTATUS codec_ioctl(PFILE_OBJECT file, ULONG code, PUCHAR buf, ULONG in_len, ULONG out_len,
                            PULONG_PTR info_out)
{
    *info_out = 0;

    if (code == IOCTL_MIME_CODEC_CAPS) {
        if (!buf || out_len < sizeof(ULONG))
            return STATUS_BUFFER_TOO_SMALL;
        ULONG64 caps = 0;
        ULONG64 hc = HalMimeHypercall(MIME_HC_CODEC, MIME_CODEC_OP_QUERY_CAPS, 0, 0, 0, 0, 0, &caps);
        if (hc != MIME_HC_STATUS_OK)
            return map_host_status(hc);
        *(PULONG)buf = (ULONG)caps;
        *info_out = sizeof(ULONG);
        return STATUS_SUCCESS;
    }

    if (!file || !file->FsContext)
        return STATUS_INVALID_HANDLE;
    CODEC_FILE *cf = (CODEC_FILE *)file->FsContext;

    if (code == IOCTL_MIME_CODEC_OPEN) {
        if (!buf || in_len < sizeof(MimeCodecConfig) || in_len > 65536u || out_len < sizeof(ULONG))
            return STATUS_INVALID_PARAMETER;
        MimeCodecConfig cfg;
        memcpy(&cfg, buf, sizeof(cfg));
        if (cfg.extradata_len > in_len - (ULONG)sizeof(cfg))
            return STATUS_INVALID_PARAMETER;

        ULONG pages = 0;
        ULONG64 pa = alloc_staging(in_len, &pages);
        if (!pa || pages * PAGE_SIZE < in_len) {
            if (pa)
                MmFreeContiguous(pa, pages);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        memcpy(HalPhysmap(pa), buf, in_len);
        ULONG64 handle = 0;
        ULONG64 hc = HalMimeHypercall(MIME_HC_CODEC, MIME_CODEC_OP_OPEN, pa, in_len, 0, 0, 0, &handle);
        MmFreeContiguous(pa, pages);
        if (hc != MIME_HC_STATUS_OK || handle == 0 || handle > MIME_CODEC_MAX_SLOTS)
            return hc == MIME_HC_STATUS_OK ? STATUS_IO_DEVICE_ERROR : map_host_status(hc);

        ULONG idx = (ULONG)handle - 1u;
        table_lock();
        g_codec_slots[idx].Owner = file;
        g_codec_slots[idx].Active = TRUE;
        cf->OwnedMask |= (1ULL << idx);
        table_unlock();

        *(PULONG)buf = (ULONG)handle;
        *info_out = sizeof(ULONG);
        return STATUS_SUCCESS;
    }

    if (code == IOCTL_MIME_CODEC_CLOSE) {
        if (!buf || in_len < sizeof(ULONG))
            return STATUS_INVALID_PARAMETER;
        ULONG handle = *(PULONG)buf;
        if (handle == 0 || handle > MIME_CODEC_MAX_SLOTS)
            return STATUS_INVALID_HANDLE;
        ULONG idx = handle - 1u;

        KeWaitForSingleObject(&g_codec_slots[idx].Mutex, Executive, KernelMode, FALSE, nullptr);
        table_lock();
        if (!(cf->OwnedMask & (1ULL << idx)) || !g_codec_slots[idx].Active || g_codec_slots[idx].Owner != file) {
            table_unlock();
            KeReleaseMutex(&g_codec_slots[idx].Mutex, FALSE);
            return STATUS_INVALID_HANDLE;
        }
        cf->OwnedMask &= ~(1ULL << idx);
        g_codec_slots[idx].Active = FALSE;
        g_codec_slots[idx].Owner = nullptr;
        table_unlock();

        ULONG64 val = 0;
        ULONG64 hc = HalMimeHypercall(MIME_HC_CODEC, MIME_CODEC_OP_CLOSE, handle, 0, 0, 0, 0, &val);
        KeReleaseMutex(&g_codec_slots[idx].Mutex, FALSE);
        return map_host_status(hc);
    }

    if (code == IOCTL_MIME_CODEC_FLUSH || code == IOCTL_MIME_CODEC_DRAIN) {
        if (!buf || in_len < sizeof(ULONG))
            return STATUS_INVALID_PARAMETER;
        ULONG handle = *(PULONG)buf;
        CODEC_SLOT_LOCK *slot = nullptr;
        NTSTATUS st = acquire_owned_slot(file, handle, &slot);
        if (!NT_SUCCESS(st))
            return st;
        ULONG op = code == IOCTL_MIME_CODEC_FLUSH ? MIME_CODEC_OP_FLUSH : MIME_CODEC_OP_DRAIN;
        ULONG64 val = 0;
        ULONG64 hc = HalMimeHypercall(MIME_HC_CODEC, op, handle, 0, 0, 0, 0, &val);
        release_owned_slot(slot);
        return map_host_status(hc);
    }

    if (code == IOCTL_MIME_CODEC_SET_OUTPUT) {
        if (!buf || in_len < sizeof(MimeCodecSetOutputIn))
            return STATUS_INVALID_PARAMETER;
        MimeCodecSetOutputIn req;
        memcpy(&req, buf, sizeof(req));
        CODEC_SLOT_LOCK *slot = nullptr;
        NTSTATUS st = acquire_owned_slot(file, req.handle, &slot);
        if (!NT_SUCCESS(st))
            return st;
        ULONG64 val = 0;
        ULONG64 hc = HalMimeHypercall(MIME_HC_CODEC, MIME_CODEC_OP_SET_OUTPUT, req.handle, req.out_format, 0, 0, 0, &val);
        release_owned_slot(slot);
        if (hc != MIME_HC_STATUS_OK)
            return map_host_status(hc);
        if (out_len >= sizeof(ULONG)) {
            *(PULONG)buf = (ULONG)val;
            *info_out = sizeof(ULONG);
        }
        return STATUS_SUCCESS;
    }

    if (code == IOCTL_MIME_CODEC_SEND) {
        if (!buf || in_len < sizeof(MimeCodecSendIn) || out_len < sizeof(ULONG))
            return STATUS_INVALID_PARAMETER;
        MimeCodecSendIn hdr;
        memcpy(&hdr, buf, sizeof(hdr));
        ULONG payload_len = in_len - (ULONG)sizeof(hdr);
        if (payload_len > MIME_CODEC_MAX_PACKET)
            return STATUS_INVALID_BUFFER_SIZE;

        CODEC_SLOT_LOCK *slot = nullptr;
        NTSTATUS st = acquire_owned_slot(file, hdr.handle, &slot);
        if (!NT_SUCCESS(st))
            return st;

        ULONG pages = 0;
        ULONG64 pa = alloc_staging(payload_len ? payload_len : PAGE_SIZE, &pages);
        if (!pa) {
            release_owned_slot(slot);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        ULONG chunk_bytes = pages * PAGE_SIZE;
        ULONG64 val = 0;
        ULONG64 hc = MIME_HC_STATUS_OK;
        ULONG off = 0;
        BOOLEAN first = TRUE;
        while (off < payload_len || first) {
            ULONG n = payload_len - off;
            if (n > chunk_bytes)
                n = chunk_bytes;
            if (n)
                memcpy(HalPhysmap(pa), buf + sizeof(hdr) + off, n);
            hc = HalMimeHypercall(MIME_HC_CODEC, MIME_CODEC_OP_SEND_CHUNK, hdr.handle, pa, n, first ? 1 : 0, 0, &val);
            first = FALSE;
            if (hc != MIME_HC_STATUS_OK)
                break;
            off += n;
        }
        MmFreeContiguous(pa, pages);
        if (hc == MIME_HC_STATUS_OK) {
            hc = HalMimeHypercall(MIME_HC_CODEC, MIME_CODEC_OP_SEND_COMMIT, hdr.handle, (ULONG64)hdr.pts,
                                  (ULONG64)hdr.duration, (ULONG64)hdr.flags, 0, &val);
        }
        release_owned_slot(slot);
        if (hc != MIME_HC_STATUS_OK)
            return map_host_status(hc);
        *(PULONG)buf = (ULONG)val;
        *info_out = sizeof(ULONG);
        return STATUS_SUCCESS;
    }

    if (code == IOCTL_MIME_CODEC_RECV) {
        if (!buf || in_len < sizeof(ULONG) || out_len < sizeof(MimeCodecRecvOut))
            return STATUS_INVALID_PARAMETER;
        if (out_len > sizeof(MimeCodecRecvOut) + MIME_CODEC_MAX_FRAME_BYTES)
            return STATUS_INVALID_PARAMETER;
        ULONG handle = *(PULONG)buf;

        CODEC_SLOT_LOCK *slot = nullptr;
        NTSTATUS st = acquire_owned_slot(file, handle, &slot);
        if (!NT_SUCCESS(st))
            return st;

        ULONG info_pages = 0;
        ULONG64 info_pa = alloc_staging(sizeof(MimeCodecFrameInfo), &info_pages);
        if (!info_pa) {
            release_owned_slot(slot);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        ULONG64 rc = 0;
        ULONG64 hc = HalMimeHypercall(MIME_HC_CODEC, MIME_CODEC_OP_RECV, handle, info_pa, 0, 0, 0, &rc);
        if (hc != MIME_HC_STATUS_OK) {
            MmFreeContiguous(info_pa, info_pages);
            release_owned_slot(slot);
            return map_host_status(hc);
        }

        MimeCodecRecvOut out = {};
        out.status = (ULONG)rc;
        if (rc == MIME_CODEC_RECV_READY) {
            memcpy(&out.info, HalPhysmap(info_pa), sizeof(out.info));
            MmFreeContiguous(info_pa, info_pages);
            if (out.info.data_size > MIME_CODEC_MAX_FRAME_BYTES) {
                release_owned_slot(slot);
                return STATUS_IO_DEVICE_ERROR;
            }
            ULONG avail = out_len - (ULONG)sizeof(out);
            if (out.info.data_size > avail) {
                out.status = MIME_CODEC_RECV_BUFFER_TOO_SMALL;
                memcpy(buf, &out, sizeof(out));
                *info_out = sizeof(out);
                release_owned_slot(slot);
                return STATUS_SUCCESS;
            }
            ULONG pages = 0;
            ULONG64 pa = out.info.data_size ? alloc_staging(out.info.data_size, &pages) : 0;
            if (out.info.data_size && !pa) {
                release_owned_slot(slot);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            ULONG chunk_bytes = pages * PAGE_SIZE;
            ULONG off = 0;
            while (off < out.info.data_size) {
                ULONG n = out.info.data_size - off;
                if (n > chunk_bytes)
                    n = chunk_bytes;
                ULONG64 got = 0;
                hc = HalMimeHypercall(MIME_HC_CODEC, MIME_CODEC_OP_READ_CHUNK, handle, off, pa, n, 0, &got);
                if (hc != MIME_HC_STATUS_OK || !got || got > n) {
                    if (pa)
                        MmFreeContiguous(pa, pages);
                    release_owned_slot(slot);
                    return hc != MIME_HC_STATUS_OK ? map_host_status(hc) : STATUS_IO_DEVICE_ERROR;
                }
                memcpy(buf + sizeof(out) + off, HalPhysmap(pa), (SIZE_T)got);
                off += (ULONG)got;
            }
            if (pa)
                MmFreeContiguous(pa, pages);
            memcpy(buf, &out, sizeof(out));
            *info_out = sizeof(out) + off;
        } else {
            MmFreeContiguous(info_pa, info_pages);
            memcpy(buf, &out, sizeof(out));
            *info_out = sizeof(out);
        }
        release_owned_slot(slot);
        return STATUS_SUCCESS;
    }

    if (code == IOCTL_MIME_CODEC_READ) {
        if (!buf || in_len < sizeof(ULONG) || out_len > MIME_CODEC_MAX_FRAME_BYTES)
            return STATUS_INVALID_PARAMETER;
        ULONG handle = *(PULONG)buf;
        if (out_len == 0)
            return STATUS_SUCCESS;

        CODEC_SLOT_LOCK *slot = nullptr;
        NTSTATUS st = acquire_owned_slot(file, handle, &slot);
        if (!NT_SUCCESS(st))
            return st;

        ULONG pages = 0;
        ULONG64 pa = alloc_staging(out_len, &pages);
        if (!pa) {
            release_owned_slot(slot);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        ULONG chunk_bytes = pages * PAGE_SIZE;
        ULONG off = 0;
        while (off < out_len) {
            ULONG n = out_len - off;
            if (n > chunk_bytes)
                n = chunk_bytes;
            ULONG64 got = 0;
            ULONG64 hc = HalMimeHypercall(MIME_HC_CODEC, MIME_CODEC_OP_READ_CHUNK, handle, off, pa, n, 0, &got);
            if (hc != MIME_HC_STATUS_OK) {
                MmFreeContiguous(pa, pages);
                release_owned_slot(slot);
                return map_host_status(hc);
            }
            if (!got)
                break;
            if (got > n)
                got = n;
            memcpy(buf + off, HalPhysmap(pa), (SIZE_T)got);
            off += (ULONG)got;
        }
        MmFreeContiguous(pa, pages);
        release_owned_slot(slot);
        *info_out = off;
        return STATUS_SUCCESS;
    }

    return STATUS_INVALID_DEVICE_REQUEST;
}

static NTSTATUS NTAPI codec_request(PDEVICE_OBJECT device, PIRP irp)
{
    (void)device;
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    PFILE_OBJECT file = stack->FileObject;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG_PTR information = 0;

    switch (stack->MajorFunction) {
    case IRP_MJ_CREATE:
        if (stack->Parameters.Create.Options & FILE_DIRECTORY_FILE) {
            status = STATUS_NOT_A_DIRECTORY;
        } else if (file->FileName.Length) {
            status = STATUS_OBJECT_NAME_NOT_FOUND;
        } else {
            CODEC_FILE *cf = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*cf), CODEC_TAG);
            if (!cf) {
                status = STATUS_INSUFFICIENT_RESOURCES;
            } else {
                cf->OwnedMask = 0;
                file->FsContext = cf;
                information = FILE_OPENED;
            }
        }
        break;
    case IRP_MJ_CLEANUP:
        close_all_owned(file);
        break;
    case IRP_MJ_CLOSE:
        close_all_owned(file);
        if (file && file->FsContext) {
            ExFreePool(file->FsContext);
            file->FsContext = nullptr;
        }
        break;
    case IRP_MJ_DEVICE_CONTROL:
        status = codec_ioctl(file, stack->Parameters.DeviceIoControl.IoControlCode,
                             (PUCHAR)irp->AssociatedIrp.SystemBuffer,
                             stack->Parameters.DeviceIoControl.InputBufferLength,
                             stack->Parameters.DeviceIoControl.OutputBufferLength, &information);
        break;
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    irp->IoStatus.Status = status;
    irp->IoStatus.Information = information;
    IofCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS NTAPI CodecDriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    (void)registry;
    driver->MajorFunction[IRP_MJ_CREATE] = codec_request;
    driver->MajorFunction[IRP_MJ_CLEANUP] = codec_request;
    driver->MajorFunction[IRP_MJ_CLOSE] = codec_request;
    driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = codec_request;
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Device\\MimeCodec");
    PDEVICE_OBJECT device = nullptr;
    NTSTATUS status = IoCreateDevice(driver, 0, &name, FILE_DEVICE_UNKNOWN, 0, FALSE, &device);
    if (NT_SUCCESS(status)) {
        device->Flags |= DO_BUFFERED_IO;
        device->Flags &= ~DO_DEVICE_INITIALIZING;
    }
    return status;
}

void IopInitializeCodec(void)
{
    KeInitializeMutex(&g_codec_table_lock, 0);
    for (ULONG i = 0; i < MIME_CODEC_MAX_SLOTS; i++) {
        KeInitializeMutex(&g_codec_slots[i].Mutex, 0);
        g_codec_slots[i].Owner = nullptr;
        g_codec_slots[i].Active = FALSE;
    }
    NTSTATUS status = IoCreateDriver(L"\\Driver\\MimeCodec", CodecDriverEntry, nullptr);
    if (!NT_SUCCESS(status)) {
        KiLogPrintf("codec device failed to start: %08x", status);
        return;
    }
    ObCreateSymbolicLink(L"\\GLOBAL??\\MimeCodec", L"\\Device\\MimeCodec");
}
