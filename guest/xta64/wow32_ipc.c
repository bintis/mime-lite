#define MIME_NTDLL
#define NTSYSCALLAPI
#include <mime/ntrtl.h>
#include "mime_svc_nt.h"
#include "wow32_convert.h"

static NTSTATUS probe32(ULONG address, SIZE_T size)
{
    UCHAR bytes[128];
    for (SIZE_T off = 0; off < size; off += sizeof(bytes)) {
        SIZE_T n = size - off < sizeof(bytes) ? size - off : sizeof(bytes), done;
        NTSTATUS s = NtReadVirtualMemory(NtCurrentProcess(), (PUCHAR)pointer32(address) + off, bytes, n, &done);
        if (!NT_SUCCESS(s)) return s;
        s = NtWriteVirtualMemory(NtCurrentProcess(), (PUCHAR)pointer32(address) + off, bytes, n, &done);
        if (!NT_SUCCESS(s)) return s;
    }
    return STATUS_SUCCESS;
}
/*
 * the worker factory of a 32-bit program. the basic information is 0x60 bytes there against 0x78, a packet 16
 * against 32, the stack sizes and the deferred work hold pointers and sizes, and the rest goes through as it is.
 */
NTSTATUS Mx32WorkerFactoryCall(ULONG number, const ULONG *a)
{
    NTSTATUS status;
    switch (number) {
    case MIME_SVC_NtQueryInformationWorkerFactory: {
        struct {
            LARGE_INTEGER Timeout, RetryTimeout, IdleTimeout;
            UCHAR Flags[8];
            ULONG Counts[7];
            ULONG Pad;
            LONGLONG Goal;
            PVOID Start, Parameter;
            HANDLE Process;
            SIZE_T Reserve, Commit;
            NTSTATUS Last;
        } wide;
        if (a[1] != 7)
            return STATUS_INVALID_INFO_CLASS;
        if (a[3] != 0x60) {
            if (a[4])
                store32(a[4], 0x60);
            return STATUS_INFO_LENGTH_MISMATCH;
        }
        if (a[2] & 7)
            return STATUS_DATATYPE_MISALIGNMENT;
        if (!NT_SUCCESS(probe32(a[2], 0x60)) || (a[4] && !NT_SUCCESS(probe32(a[4], 4))))
            return STATUS_ACCESS_VIOLATION;
        status = NtQueryInformationWorkerFactory(handle32(a[0]), 7, &wide, sizeof(wide), nullptr);
        if (!NT_SUCCESS(status))
            return status;
        PUCHAR out = pointer32(a[2]);
        memcpy(out, &wide, 0x48);
        ULONG tail[6] = {(ULONG)(ULONG_PTR)wide.Start,   (ULONG)(ULONG_PTR)wide.Parameter, (ULONG)(ULONG_PTR)wide.Process,
                         (ULONG)wide.Reserve, (ULONG)wide.Commit,              (ULONG)wide.Last};
        memcpy(out + 0x48, tail, sizeof(tail));
        if (a[4])
            store32(a[4], 0x60);
        return STATUS_SUCCESS;
    }
    case MIME_SVC_NtSetInformationWorkerFactory:
        if (a[1] == 10) {
            /* the stack: what is kept and what is committed. */
            if (a[3] != 8)
                return STATUS_INFO_LENGTH_MISMATCH;
            PULONG in = pointer32(a[2]);
            SIZE_T sizes[2] = {in[0], in[1]};
            return NtSetInformationWorkerFactory(handle32(a[0]), 10, sizes, sizeof(sizes));
        }
        return NtSetInformationWorkerFactory(handle32(a[0]), a[1], pointer32(a[2]), a[3]);
    case MIME_SVC_NtShutdownWorkerFactory:
        return NtShutdownWorkerFactory(handle32(a[0]), pointer32(a[1]));
    case MIME_SVC_NtReleaseWorkerFactoryWorker:
        return NtReleaseWorkerFactoryWorker(handle32(a[0]));
    case MIME_SVC_NtWorkerFactoryWorkerReady:
        return NtWorkerFactoryWorkerReady(handle32(a[0]));
    case MIME_SVC_NtWaitForWorkViaWorkerFactory: {
        if (!a[2]) return STATUS_INVALID_PARAMETER;
        struct {
            PVOID Key, Apc;
            IO_STATUS_BLOCK Io;
        } wide[16];
        struct {
            PVOID Message, Port;
            ULONG SendFlags, Flags;
        } work = {};
        ULONG count = a[2] > RTL_NUMBER_OF(wide) ? RTL_NUMBER_OF(wide) : a[2], got = 0;
        if (!a[1] || !a[3] || !a[4])
            return count ? STATUS_ACCESS_VIOLATION : STATUS_INVALID_PARAMETER;
        if (!NT_SUCCESS(probe32(a[1], count * 16)) || !NT_SUCCESS(probe32(a[3], 4)))
            return STATUS_ACCESS_VIOLATION;
        PULONG deferred = pointer32(a[4]);
        work.Message = pointer32(deferred[0]);
        work.Port = handle32(deferred[1]);
        work.SendFlags = deferred[2] | 0x80000000u;
        work.Flags = deferred[3];
        status = NtWaitForWorkViaWorkerFactory(handle32(a[0]), wide, count, &got, &work);
        if (status != STATUS_SUCCESS)
            return status;
        PULONG out = pointer32(a[1]);
        for (ULONG i = 0; i < got; i++) {
            out[i * 4] = (ULONG)(ULONG_PTR)wide[i].Key;
            out[i * 4 + 1] = (ULONG)(ULONG_PTR)wide[i].Apc;
            out[i * 4 + 2] = (ULONG)wide[i].Io.Status;
            out[i * 4 + 3] = (ULONG)wide[i].Io.Information;
        }
        store32(a[3], got);
        return status;
    }
    default:
        return STATUS_NOT_IMPLEMENTED;
    }
}

/* ALPC pointers and port attributes are native; message attributes remain the caller's width. */
typedef struct IPC_PA {
    ULONG Flags, Qos[3]; SIZE_T Max, Bandwidth, Pool, Section, View, Total; ULONG Types, Reserved;
} IPC_PA;
static IPC_PA pa32(ULONG address)
{
    IPC_PA p={0};
    if(address){PULONG a=pointer32(address);p.Flags=a[0];memcpy(p.Qos,a+1,12);
        p.Max=a[4];p.Bandwidth=a[5];p.Pool=a[6];p.Section=a[7];p.View=a[8];p.Total=a[9];p.Types=a[10];}
    return p;
}
typedef struct IPC_HEADER { USHORT Data,Total,Type,Offset; ULONG64 Process,Thread;ULONG Id,Pad;ULONG64 Callback;} IPC_HEADER;
static IPC_HEADER head32(ULONG address)
{
    struct { USHORT Data,Total,Type,Offset;ULONG Process,Thread,Id,Callback;} *h=pointer32(address);
    if(h->Total >= h->Data + sizeof(IPC_HEADER))
        return *(const IPC_HEADER *)h;
    return (IPC_HEADER){h->Data,(USHORT)(h->Data+40),h->Type,h->Offset,h->Process,h->Thread,h->Id,0,h->Callback};
}
static NTSTATUS ipc_handle(NTSTATUS status, ULONG target,HANDLE h)
{
    if(NT_SUCCESS(status)){
        if(!NT_SUCCESS(probe32(target,4))){NtClose(h);return STATUS_ACCESS_VIOLATION;}
        store32(target,(ULONG_PTR)h);
    }
    return status;
}
NTSTATUS Mx32AlpcCall(ULONG number,const ULONG *a)
{
    HANDLE h=nullptr;NTSTATUS s;UNICODE_STRING name,clientname;OBJECT_ATTRIBUTES oa,ca;
    IPC_PA pa;IPC_HEADER hdr;SIZE_T size;
    switch(number){
    case MIME_SVC_NtAlpcCreatePort:
        if(!NT_SUCCESS(probe32(a[0],4)))return STATUS_ACCESS_VIOLATION;
        oa=attributes32(a[1],&name);pa=pa32(a[2]);
        s=NtAlpcCreatePort(&h,a[1]?&oa:nullptr,a[2]?&pa:nullptr);return ipc_handle(s,a[0],h);
    case MIME_SVC_NtAlpcConnectPort:
    case MIME_SVC_NtAlpcConnectPortEx:
        if(!NT_SUCCESS(probe32(a[0],4)))return STATUS_ACCESS_VIOLATION;
        pa=pa32(a[3]);oa=attributes32(a[2],&clientname);size=a[7]?*(PULONG)pointer32(a[7]):0;
        if(a[7]&&!NT_SUCCESS(probe32(a[7],4)))return STATUS_ACCESS_VIOLATION;
        if(number==MIME_SVC_NtAlpcConnectPort){
            name=string32(a[1]);
            s=NtAlpcConnectPort(&h,&name,a[2]?&oa:nullptr,a[3]?&pa:nullptr,a[4]|0x80000000u,pointer32(a[5]),pointer32(a[6]),a[7]?&size:nullptr,pointer32(a[8]),pointer32(a[9]),pointer32(a[10]));
        }else{
            ca=attributes32(a[1],&name);
            s=NtAlpcConnectPortEx(&h,&ca,a[2]?&oa:nullptr,a[3]?&pa:nullptr,a[4]|0x80000000u,pointer32(a[5]),pointer32(a[6]),a[7]?&size:nullptr,pointer32(a[8]),pointer32(a[9]),pointer32(a[10]));
        }
        if(a[7])store32(a[7],size);
        return ipc_handle(s,a[0],h);
    case MIME_SVC_NtAlpcAcceptConnectPort:
        if(!NT_SUCCESS(probe32(a[0],4)))return STATUS_ACCESS_VIOLATION;
        oa=attributes32(a[3],&name);pa=pa32(a[4]);
        s=NtAlpcAcceptConnectPort(&h,handle32(a[1]),a[2]|0x80000000u,a[3]?&oa:nullptr,a[4]?&pa:nullptr,pointer32(a[5]),pointer32(a[6]),pointer32(a[7]),a[8]);
        return ipc_handle(s,a[0],h);
    case MIME_SVC_NtAlpcSendWaitReceivePort:
        size=a[5]?*(PULONG)pointer32(a[5]):0;
        if(a[5]&&!NT_SUCCESS(probe32(a[5],4)))return STATUS_ACCESS_VIOLATION;
        s=NtAlpcSendWaitReceivePort(handle32(a[0]),a[1]|0x80000000u,pointer32(a[2]),pointer32(a[3]),pointer32(a[4]),a[5]?&size:nullptr,pointer32(a[6]),pointer32(a[7]));
        if(a[5])store32(a[5],size);return s;
    case MIME_SVC_NtAlpcDisconnectPort:return NtAlpcDisconnectPort(handle32(a[0]),a[1]);
    case MIME_SVC_NtAlpcCreatePortSection:
        if(!NT_SUCCESS(probe32(a[4],4))||(a[5]&&!NT_SUCCESS(probe32(a[5],4))))return STATUS_ACCESS_VIOLATION;
        s=NtAlpcCreatePortSection(handle32(a[0]),a[1],handle32(a[2]),a[3],&h,&size);
        if(NT_SUCCESS(s)){store32(a[4],(ULONG_PTR)h);if(a[5])store32(a[5],size);}return s;
    case MIME_SVC_NtAlpcDeletePortSection:return NtAlpcDeletePortSection(handle32(a[0]),a[1],handle32(a[2]));
    case MIME_SVC_NtAlpcCreateSectionView:{
        if(!NT_SUCCESS(probe32(a[2],16)))return STATUS_ACCESS_VIOLATION;
        PULONG v=pointer32(a[2]);struct {ULONG Flags,Pad;HANDLE Section;PVOID Base;SIZE_T Size;} wide={v[0],0,handle32(v[1]),pointer32(v[2]),v[3]};
        s=NtAlpcCreateSectionView(handle32(a[0]),a[1],&wide);
        if(NT_SUCCESS(s)){v[2]=(ULONG)(ULONG_PTR)wide.Base;v[3]=(ULONG)wide.Size;}return s;}
    case MIME_SVC_NtAlpcDeleteSectionView:return NtAlpcDeleteSectionView(handle32(a[0]),a[1],pointer32(a[2]));
    case MIME_SVC_NtAlpcCreateSecurityContext:{
        if(!NT_SUCCESS(probe32(a[2],12)))return STATUS_ACCESS_VIOLATION;
        PULONG v=pointer32(a[2]);struct {ULONG Flags,Pad;PVOID Qos;HANDLE Context;} wide={v[0],0,pointer32(v[1]),handle32(v[2])};
        s=NtAlpcCreateSecurityContext(handle32(a[0]),a[1],&wide);if(NT_SUCCESS(s))v[2]=(ULONG)(ULONG_PTR)wide.Context;return s;}
    case MIME_SVC_NtAlpcDeleteSecurityContext:return NtAlpcDeleteSecurityContext(handle32(a[0]),a[1],handle32(a[2]));
    case MIME_SVC_NtAlpcRevokeSecurityContext:return NtAlpcRevokeSecurityContext(handle32(a[0]),a[1],handle32(a[2]));
    case MIME_SVC_NtAlpcCreateResourceReserve:return NtAlpcCreateResourceReserve(handle32(a[0]),a[1],a[2],pointer32(a[3]));
    case MIME_SVC_NtAlpcDeleteResourceReserve:return NtAlpcDeleteResourceReserve(handle32(a[0]),a[1],handle32(a[2]));
    case MIME_SVC_NtAlpcCancelMessage:{
        PULONG v=pointer32(a[2]);struct {PVOID Port,Message;ULONG Sequence,Id,Callback,Pad;} wide={pointer32(v[0]),pointer32(v[1]),v[2],v[3],v[4],0};
        return NtAlpcCancelMessage(handle32(a[0]),a[1],&wide);}
    case MIME_SVC_NtAlpcImpersonateClientOfPort:
        hdr=head32(a[1]);return NtAlpcImpersonateClientOfPort(handle32(a[0]),&hdr,pointer32(a[2]));
    case MIME_SVC_NtAlpcImpersonateClientContainerOfPort:
        hdr=head32(a[1]);return NtAlpcImpersonateClientContainerOfPort(handle32(a[0]),&hdr,a[2]);
    case MIME_SVC_NtAlpcOpenSenderProcess:
    case MIME_SVC_NtAlpcOpenSenderThread:
        if(!NT_SUCCESS(probe32(a[0],4)))return STATUS_ACCESS_VIOLATION;
        hdr=head32(a[2]);oa=attributes32(a[5],&name);
        s=number==MIME_SVC_NtAlpcOpenSenderProcess?NtAlpcOpenSenderProcess(&h,handle32(a[1]),&hdr,a[3],a[4],a[5]?&oa:nullptr):NtAlpcOpenSenderThread(&h,handle32(a[1]),&hdr,a[3],a[4],a[5]?&oa:nullptr);
        return ipc_handle(s,a[0],h);
    case MIME_SVC_NtAlpcQueryInformationMessage:
        hdr=head32(a[1]);return NtAlpcQueryInformationMessage(handle32(a[0]),&hdr,a[2],pointer32(a[3]),a[4],pointer32(a[5]));
    case MIME_SVC_NtAlpcQueryInformation:
        if(a[1]==0){
            struct {ULONG Flags,Sequence;PVOID Context;} b;ULONG n=0;
            if(a[3]<12)return STATUS_INFO_LENGTH_MISMATCH;
            if(!NT_SUCCESS(probe32(a[2],12))||(a[4]&&!NT_SUCCESS(probe32(a[4],4))))return STATUS_ACCESS_VIOLATION;
            s=NtAlpcQueryInformation(handle32(a[0]),0,&b,sizeof(b),&n);
            if(NT_SUCCESS(s)){PULONG v=pointer32(a[2]);v[0]=b.Flags;v[1]=b.Sequence;v[2]=(ULONG)(ULONG_PTR)b.Context;if(a[4])store32(a[4],12);}return s;
        }
        return NtAlpcQueryInformation(handle32(a[0]),a[1],pointer32(a[2]),a[3],pointer32(a[4]));
    case MIME_SVC_NtAlpcSetInformation:
        if(a[1]==1){if(a[3]<44)return STATUS_INFO_LENGTH_MISMATCH;pa=pa32(a[2]);return NtAlpcSetInformation(handle32(a[0]),1,&pa,sizeof(pa));}
        if(a[1]==2){if(a[3]<8)return STATUS_INFO_LENGTH_MISMATCH;PULONG v=pointer32(a[2]);PVOID pair[]={pointer32(v[0]),handle32(v[1])};return NtAlpcSetInformation(handle32(a[0]),2,pair,sizeof(pair));}
        return NtAlpcSetInformation(handle32(a[0]),a[1],pointer32(a[2]),a[3]);
    default:return STATUS_NOT_IMPLEMENTED;
    }
}
