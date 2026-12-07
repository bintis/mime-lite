#!/usr/bin/env python3
"""Run production storage and IRP helpers under ASan/UBSan, with Windows-width host header adapters."""
from pathlib import Path
import re, subprocess, sys
r = Path(__file__).resolve().parents[2]
if len(sys.argv) != 2:
    raise SystemExit('usage: batch14-storage-host.py OUTPUT_DIRECTORY')
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)
io=(r/'guest/ntos/io/iomgr.c').read_text();fs=(r/'guest/ntos/io/mimefs.c').read_text()
def fn(s,name):
 m=re.search(r'^([^\n]*\b'+name+r'\([^;]*?\n\{)',s,re.M)
 if not m:raise Exception(name)
 start=m.start();pos=m.end();depth=1
 while depth:
  if s[pos]=='{':depth+=1
  elif s[pos]=='}':depth-=1
  pos+=1
 return s[start:pos]+'\n'
head=r'''#define MIME_KERNEL 1
#include <mime/ddk.h>
#include <mime/abi.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#define KI_TAG(a,b,c,d) ((ULONG)(a)|(ULONG)(b)<<8|(ULONG)(c)<<16|(ULONG)(d)<<24)
#define MIMEFS_MAX_CPUS 64
static long live,alloc_count,fail_at=-1;
PVOID NTAPI ExAllocatePool2(POOL_FLAGS flags,SIZE_T size,ULONG tag){(void)flags;(void)tag;if(alloc_count++==fail_at)return NULL;void *p=calloc(1,size);if(p)live++;return p;}
void NTAPI ExFreePool(PVOID p){if(p){live--;free(p);}}
void NTAPI KeBugCheckEx(ULONG code,ULONG_PTR a,ULONG_PTR b,ULONG_PTR c,ULONG_PTR d){(void)code;(void)a;(void)b;(void)c;(void)d;abort();}
LONG NTAPI KeSetEvent(PRKEVENT e,KPRIORITY n,BOOLEAN wait){(void)n;(void)wait;e->Header.SignalState=1;return 0;}
static PETHREAD PsCurrentThread(void){return NULL;}
ULONG_PTR MmUserProbeAddress=0x7fffffffffff;
static NTSTATUS KiCopyFromUser(void *a,const void *b,SIZE_T n){memcpy(a,b,n);return 0;}
static NTSTATUS KiCopyToUser(void *a,const void *b,SIZE_T n){memcpy(a,b,n);return 0;}
PMDL NTAPI IoAllocateMdl(PVOID p,ULONG n,BOOLEAN s,BOOLEAN q,PIRP irp){(void)s;(void)q;(void)irp;PMDL m=ExAllocatePool2(0,sizeof(MDL),0);if(m){m->MappedSystemVa=p;m->ByteCount=n;}return m;}
void NTAPI IoFreeMdl(PMDL m){ExFreePool(m);}
void NTAPI MmProbeAndLockPages(PMDL m,KPROCESSOR_MODE mode,LOCK_OPERATION op){(void)mode;(void)op;m->MdlFlags|=MDL_PAGES_LOCKED;}
void NTAPI MmUnlockPages(PMDL m){m->MdlFlags&=~MDL_PAGES_LOCKED;}
#define STATUS_MORE_PROCESSING_REQUIRED ((NTSTATUS)0xC0000016L)
'''
shim=out/'host-include/mime';shim.mkdir(parents=True,exist_ok=True)
(shim/'nt.h').write_text((r/'guest/include/mime/nt.h').read_text().replace('typedef long LONG,','typedef int LONG,').replace('typedef unsigned long ULONG,','typedef unsigned int ULONG,'))
text=head+'\n'.join(fn(io,n) for n in ['IoAllocateIrp','IoFreeIrp','IofCallDriver','IofCompleteRequest','lock_buffer','built_control_complete','IoBuildDeviceIoControlRequest'])
text+='\n'+fs[fs.index('typedef struct MIMEFS_COUNTERS'):fs.index('static NTSTATUS volume_bytes')]
text+=r'''
static MimeBootInfo boot;static MimeBootInfo *HalBootInfo=&boot;
static NTSTATUS volume_bytes(MIMEFS_VOLUME *v,ULONGLONG *n){*n=1ull<<40;return v->Gone?STATUS_DEVICE_NOT_READY:STATUS_SUCCESS;}
'''
text+='static struct { ULONG Number; } cpu; static typeof(&cpu) KeGetCurrentPrcb(void){ return &cpu; }\n'
text+=fn(fs,'complete')
text+=fs[fs.index('#define GPT_ENTRIES'):fs.index('static NTSTATUS disk_read')]
text+=fs[fs.index('#define IOCTL_STORAGE_QUERY_PROPERTY'):fs.index('/* the size of the host file system')]
text+='\n'.join(
    fn(fs,n)
    for n in [
        'drive_serial',
        'storage_query',
        'mimefs_device_control_general',
        'mimefs_device_control_error',
        'mimefs_device_control',
    ]
)
text+=r'''
static PIRP held;
static NTSTATUS NTAPI pending(PDEVICE_OBJECT d,PIRP i){(void)d;held=i;return STATUS_PENDING;}
static NTSTATUS NTAPI direct(PDEVICE_OBJECT d,PIRP i){(void)d;PIO_STACK_LOCATION s=IoGetCurrentIrpStackLocation(i);assert(i->MdlAddress&&i->AssociatedIrp.SystemBuffer);assert(s->FileObject==NULL);memset(i->MdlAddress->MappedSystemVa,0x6b,s->Parameters.DeviceIoControl.OutputBufferLength);return complete(i,0,s->Parameters.DeviceIoControl.OutputBufferLength);}
static int stops;
static NTSTATUS NTAPI stop(PDEVICE_OBJECT d,PIRP i,PVOID c){(void)d;(void)i;(void)c;stops++;return STATUS_MORE_PROCESSING_REQUIRED;}
int main(void){
 MIMEFS_VOLUME v={0};DRIVER_OBJECT drv={0};DEVICE_OBJECT d={.StackSize=1,.DriverObject=&drv,.DeviceExtension=&v};drv.MajorFunction[IRP_MJ_DEVICE_CONTROL]=mimefs_device_control;
 unsigned char out[256],sentinel[256];memset(sentinel,0xa5,sizeof(sentinel));
 const ULONG codes[]={0x70050,0x70048,0x70000,0x700a0,0x56001c,0x560038,0x2d1080,0x560000,0x7405c};const ULONG sizes[]={192,144,24,32,20,8,12,32,8};
 for(unsigned round=0;round<64;round++)for(unsigned j=0;j<9;j++)for(unsigned k=0;k<4;k++){
  ULONG n=k==0?0:k==1?sizes[j]-1:k==2?sizes[j]:sizeof(out);IO_STATUS_BLOCK io={};KEVENT e={0};memcpy(out,sentinel,sizeof(out));PIRP i=IoBuildDeviceIoControlRequest(codes[j],&d,NULL,0,out,n,FALSE,&e,&io);assert(i&&IoGetNextIrpStackLocation(i)->FileObject==NULL&&i->UserBuffer==out);NTSTATUS status=IofCallDriver(&d,i);assert(status==(n<sizes[j]?STATUS_BUFFER_TOO_SMALL:0));assert(io.Status==status&&io.Information==sizes[j]&&e.Header.SignalState==1);assert(!memcmp(out+(n<sizes[j]?0:sizes[j]),sentinel,sizeof(out)-(n<sizes[j]?0:sizes[j])));assert(live==0);
 }
 ULONG query[2]={1,0};IO_STATUS_BLOCK result={};PIRP irp=IoBuildDeviceIoControlRequest(0x2d1400,&d,query,sizeof(query),out,sizeof(out),0,NULL,&result);assert(irp&&irp->AssociatedIrp.SystemBuffer!=query&&irp->AssociatedIrp.SystemBuffer!=out);assert(IofCallDriver(&d,irp)==0&&query[0]==1&&query[1]==0&&result.Information>0&&live==0);
 for(unsigned method=1;method<=3;method++){
  drv.MajorFunction[IRP_MJ_DEVICE_CONTROL]=method==3?pending:direct;memcpy(out,sentinel,sizeof(out));irp=IoBuildDeviceIoControlRequest(0x222000|method,&d,query,8,out,24,0,NULL,&result);assert(irp);if(method==3){assert(irp->AssociatedIrp.SystemBuffer==NULL&&IoGetNextIrpStackLocation(irp)->Parameters.DeviceIoControl.Type3InputBuffer==query);assert(IofCallDriver(&d,irp)==STATUS_PENDING);irp->Cancel=TRUE;complete(irp,STATUS_CANCELLED,0);assert(!memcmp(out,sentinel,sizeof(out)));}else{assert(IofCallDriver(&d,irp)==0&&out[0]==0x6b&&out[24]==0xa5);}assert(live==0);
 }
 drv.MajorFunction[IRP_MJ_DEVICE_CONTROL]=pending;memcpy(out,sentinel,sizeof(out));irp=IoBuildDeviceIoControlRequest(0x222000,&d,query,8,out,24,0,NULL,&result);PIO_STACK_LOCATION stack=IoGetNextIrpStackLocation(irp);stack->CompletionRoutine=stop;stack->Control=SL_INVOKE_ON_SUCCESS;assert(IofCallDriver(&d,irp)==STATUS_PENDING);memset(irp->AssociatedIrp.SystemBuffer,0x19,24);complete(irp,0,24);assert(stops==1&&live==2&&!memcmp(out,sentinel,sizeof(out)));IofCompleteRequest(irp,0);assert(live==0&&out[0]==0x19&&out[24]==0xa5);
 for(unsigned method=0;method<3;method++)for(unsigned fail=0;fail<3;fail++){alloc_count=0;fail_at=fail;irp=IoBuildDeviceIoControlRequest(0x222000|method,&d,query,8,out,24,0,NULL,&result);fail_at=-1;if(irp){IofCallDriver(&d,irp);complete(held,STATUS_CANCELLED,0);}assert(live==0);}
 assert(!IoBuildDeviceIoControlRequest(0,&d,NULL,1,out,24,0,NULL,&result));assert(!IoBuildDeviceIoControlRequest(0,&d,query,8,NULL,24,0,NULL,&result));
 v.DriveFlags=MIME_FS_DRIVE_CDROM;drv.MajorFunction[IRP_MJ_DEVICE_CONTROL]=mimefs_device_control;irp=IoBuildDeviceIoControlRequest(0x70050,&d,NULL,0,out,sizeof(out),0,NULL,&result);assert(IofCallDriver(&d,irp)==STATUS_INVALID_DEVICE_REQUEST&&live==0);
 v.DriveFlags=0;v.Gone=TRUE;irp=IoBuildDeviceIoControlRequest(0x70050,&d,NULL,0,out,sizeof(out),0,NULL,&result);assert(IofCallDriver(&d,irp)==STATUS_DEVICE_NOT_READY&&live==0);
 puts("REGRESSION PASS: actual storage/IRP code, null FileObject, buffered/direct/neither, pending, cancellation, completion takeover, failure cleanup, guards (2304 storage cases)");return 0;
}
'''
(out/'host-probe.c').write_text(text)
cmd=['clang','-std=c23','-fms-extensions','-fshort-wchar','-g','-O1','-fsanitize=address,undefined','-fno-omit-frame-pointer','-I',str(out/'host-include'),'-I',str(r/'guest/include'),'-I',str(r/'include'),str(out/'host-probe.c'),'-o',str(out/'host-probe')]
subprocess.run(cmd,check=True);subprocess.run([str(out/'host-probe')],check=True)
