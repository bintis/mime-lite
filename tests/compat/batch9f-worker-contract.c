#include <mime/ntapi.h>
#include <mime/win32/winbase.h>

typedef struct BASIC {
    LARGE_INTEGER Timeout, Retry, Idle;
    UCHAR Paused, TimerSet, Queued, MayCreate, Creating, Inserted, Shutdown, Pad;
    ULONG Binding, Minimum, Maximum, Pending, Waiting, Total, Release;
    LONGLONG Goal;
    PVOID Start, Parameter;
    HANDLE Process;
    SIZE_T Reserve, Commit;
    NTSTATUS Last;
} BASIC;
static HANDLE factory, entered, ready_gate, ready_done, finish_gate;
static volatile LONG workers, worker_fail, ready_count;
static unsigned failures;
static DWORD worker_ids[16];
static void check(BOOL ok, const char *s)
{
    HANDLE out=GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out,ok?"PASS ":"FAIL ",5,0,0);WriteFile(out,s,lstrlenA(s),0,0);WriteFile(out,"\r\n",2,0,0);failures+=!ok;
}
static DWORD WINAPI worker(void *p)
{
    LONG index=InterlockedIncrement(&workers)-1;worker_ids[index]=GetCurrentThreadId();SetEvent(entered);
    WaitForSingleObject(ready_gate,5000);
    if(NtWorkerFactoryWorkerReady(factory)!=0)InterlockedIncrement(&worker_fail);
    if(NtWorkerFactoryWorkerReady(factory)!=(NTSTATUS)0xc0000001)InterlockedIncrement(&worker_fail);
    InterlockedIncrement(&ready_count);SetEvent(ready_done);WaitForSingleObject(finish_gate,5000);return 0;
}
static BASIC query(void)
{
    BASIC b={0};ULONG n=0;
    check(NtQueryInformationWorkerFactory(factory,7,&b,sizeof(b),&n)==0 && n==sizeof(b),"basic information exact ABI");
    return b;
}
void mainCRTStartup(void)
{
    HANDLE port=0;check(NtCreateIoCompletion(&port,0x1f0003,0,1)==0,"create completion queue");
    entered=CreateEventW(0,0,0,0);ready_gate=CreateEventW(0,1,0,0);ready_done=CreateEventW(0,0,0,0);finish_gate=CreateEventW(0,1,0,0);
    NTSTATUS st=NtCreateWorkerFactory(&factory,0xf00ff,0,port,NtCurrentProcess(),worker,(void*)0x12345678,8,0,0);
    check(st==0 && factory,"create factory");
    if(st==0){
        BASIC b=query();check(b.Maximum==8 && b.Pending==0 && b.Total==0 && b.Start==(void*)worker && b.Parameter==(void*)0x12345678 && (ULONG_PTR)b.Process==GetCurrentProcessId(),"initial fields and process identity");
        check(b.Reserve==0x10000 && b.Commit==4096,"default stack sizes");
        ULONG value=0;check(NtSetInformationWorkerFactory(factory,9,&value,4)==(NTSTATUS)0xc0000001,"goal zero is unsuccessful");
        for(value=2;value<5;value++)check(NtSetInformationWorkerFactory(factory,9,&value,4)==0,"non-one goal accepted without creation");
        Sleep(30);check(workers==0,"goals two three four create no worker");
        check(NtWorkerFactoryWorkerReady(factory)==(NTSTATUS)0xc0000001,"unrelated caller cannot say ready");
        value=1;check(NtSetInformationWorkerFactory(factory,9,&value,4)==0,"goal one creates a worker");
        check(WaitForSingleObject(entered,3000)==WAIT_OBJECT_0,"actual worker executes");
        b=query();check(b.Pending==1 && b.Total==0 && b.Creating,"creation remains pending before ready");
        value=2;check(NtSetInformationWorkerFactory(factory,5,&value,4)==0,"set creation maximum to two");
        value=1;check(NtSetInformationWorkerFactory(factory,9,&value,4)==0,"goal one creates while another is pending");
        check(WaitForSingleObject(entered,3000)==WAIT_OBJECT_0,"second worker executes before first ready");
        b=query();check(b.Pending==2 && b.Total==0,"two real pending workers counted");
        check(NtSetInformationWorkerFactory(factory,9,&value,4)==0,"goal at maximum accepted");
        Sleep(30);check(workers==2,"maximum prevents excess worker");
        SetEvent(ready_gate);check(WaitForSingleObject(ready_done,3000)==WAIT_OBJECT_0 && !worker_fail,"worker ready once and duplicate rejected");
        for(unsigned i=0;i<300 && ready_count<2;i++)Sleep(1);
        b=query();check(b.Pending==0 && b.Total==2 && !b.Creating,"ready completes pending creation");
        value=8;check(NtSetInformationWorkerFactory(factory,5,&value,4)==0,"increase maximum");
        value=1;check(NtSetInformationWorkerFactory(factory,9,&value,4)==0,"goal one may create second worker after ready");
        check(WaitForSingleObject(entered,3000)==WAIT_OBJECT_0 && WaitForSingleObject(ready_done,3000)==WAIT_OBJECT_0,"second real worker ready");
        for(unsigned i=0;i<300 && ready_count<3;i++)Sleep(1);
        b=query();check(b.Pending==0 && b.Total==3 && !b.Creating && workers==3 && !worker_fail,"ready releases starting count for subsequent request");
        value=1;check(NtSetInformationWorkerFactory(factory,3,&value,4)==0,"bind IO completion creation");
        check(NtSetIoCompletion(port,(void*)0x1357,(void*)0x2468,0,123)==0,"queued packet requests automatic worker");
        check(WaitForSingleObject(entered,3000)==WAIT_OBJECT_0 && WaitForSingleObject(ready_done,3000)==WAIT_OBJECT_0,"ready worker no longer suppresses IOCP-triggered creation");
        for(unsigned i=0;i<300 && ready_count<4;i++)Sleep(1);
        b=query();check(b.Pending==0 && b.Total==4 && workers==4,"automatic worker counts independently from class nine");
        struct {PVOID key,apc;IO_STATUS_BLOCK io;} first_packet={0};
        struct {PVOID message,port;ULONG sendflags,flags;} first_deferred={0};ULONG first_got=0;
        check(NtWaitForWorkViaWorkerFactory(factory,&first_packet,1,&first_got,&first_deferred)==0 && first_got==1 && first_packet.key==(void*)0x1357,"automatic worker packet remains available");
        ULONG returned=0;check(NtQueryInformationWorkerFactory(factory,7,&b,sizeof(b)-1,&returned)==(NTSTATUS)0xc0000004 && returned==sizeof(b),"short basic buffer reports exact size");
        check(NtQueryInformationWorkerFactory(factory,7,(void*)1,sizeof(b),0)==(NTSTATUS)0x80000002,"misaligned basic buffer rejected");
        check(NtQueryInformationWorkerFactory(factory,7,0,sizeof(b),0)==(NTSTATUS)0xc0000005,"null output rejected");
        HANDLE restricted=0;check(NtDuplicateObject(NtCurrentProcess(),factory,NtCurrentProcess(),&restricted,8,0,0)==0,"duplicate query-only factory");
        check(NtSetInformationWorkerFactory(restricted,9,&value,4)==(NTSTATUS)0xc0000022,"query-only handle cannot create worker");CloseHandle(restricted);
        struct {PVOID key,apc;IO_STATUS_BLOCK io;} packet={0};
        struct {PVOID message,port;ULONG sendflags,flags;} deferred={0};ULONG got=0;
        check(NtWaitForWorkViaWorkerFactory(factory,(void*)1,0,(void*)1,(void*)1)==(NTSTATUS)0xc000000d,"zero count precedes invalid pointers");
        check(NtSetIoCompletion(port,(void*)0xabcdef,0,0,7788)==0,"queue marker before invalid output");
        BYTE *guard=VirtualAlloc(0,8192,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);DWORD prior;
        VirtualProtect(guard+4096,4096,PAGE_NOACCESS,&prior);
        check(NtWaitForWorkViaWorkerFactory(factory,guard+4096-sizeof(packet)/2,1,&got,&deferred)==(NTSTATUS)0xc0000005,"cross-page output refused before consuming queue");
        check(NtWaitForWorkViaWorkerFactory(factory,&packet,1,&got,(void*)1)==(NTSTATUS)0xc0000005,"bad deferred pointer refused");
        VirtualFree(guard,0,MEM_RELEASE);
        check(NtWaitForWorkViaWorkerFactory(factory,&packet,1,&got,&deferred)==0 && packet.key==(void*)0xabcdef && packet.io.Information==7788,"invalid output preserves queued packet");
        check(NtSetIoCompletion(port,(void*)0x1234,(void*)0x5678,0,987)==0,"queue actual IO completion");
        check(NtWaitForWorkViaWorkerFactory(factory,&packet,1,&got,&deferred)==0 && got==1 && packet.key==(void*)0x1234 && packet.apc==(void*)0x5678 && packet.io.Information==987,"factory consumes exact completion packet");
        LONG pending=77;check(NtShutdownWorkerFactory(factory,&pending)==0 && pending==77,"shutdown preserves pending output");
        b=query();check(b.Shutdown && b.Maximum==0 && b.Minimum==0,"shutdown changes basic state");
        check(NtReleaseWorkerFactoryWorker(factory)==(NTSTATUS)0x80,"release after shutdown abandoned");
        HANDLE waiting[16]={0};LONG count=workers;
        for(LONG i=0;i<count;i++)waiting[i]=OpenThread(SYNCHRONIZE,FALSE,worker_ids[i]);
        CloseHandle(factory);SetEvent(finish_gate);
        for(LONG i=0;i<count;i++){check(waiting[i]&&WaitForSingleObject(waiting[i],3000)==WAIT_OBJECT_0,"worker exits after last factory handle closes");if(waiting[i])CloseHandle(waiting[i]);}
        check(NtQueryInformationWorkerFactory(factory,7,&b,sizeof(b),0)==(NTSTATUS)0xc0000008,"closed factory handle invalid");
    }
    CloseHandle(port);CloseHandle(entered);CloseHandle(ready_gate);CloseHandle(ready_done);CloseHandle(finish_gate);
    unsigned n=failures;check(!n,"BATCH9F WORKER CONTRACT REGRESSION PASS");ExitProcess(n!=0);
}
