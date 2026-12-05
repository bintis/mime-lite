#include <mime/ntapi.h>
#include <mime/win32/winbase.h>
typedef struct HEADER {USHORT Data,Total,Type,Offset;ULONG_PTR Process,Thread;ULONG Id;ULONG_PTR Callback;} HEADER;
typedef struct MESSAGE {HEADER h;ULONG Payload;BYTE spare[16];} MESSAGE;
typedef struct PA {ULONG Flags,Qos[3];SIZE_T Max,Bandwidth,Pool,Section,View,Total;ULONG Types;} PA;
typedef struct ATTR {ULONG Allocated,Valid;ULONG Flags;HANDLE Handle;ULONG Type,Access;} ATTR;
static HANDLE listener,go,done,source_event,read_event;static unsigned failures;static const WCHAR path[]=L"\\RPC Control\\MimeBatch9AlpcContract";
static void check(BOOL ok,const char*s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
static LARGE_INTEGER deadline(void){return (LARGE_INTEGER){.QuadPart=-30000000};}
static NTSTATUS recv(HANDLE p,MESSAGE*m,SIZE_T*n,ATTR*a){LARGE_INTEGER t=deadline();return NtAlpcSendWaitReceivePort(p,0,0,0,m,n,a,&t);}
static DWORD WINAPI client(void*arg){
    if(arg){go=OpenEventW(0x1f0003,FALSE,L"Local\\MimeBatch9AlpcGo");done=OpenEventW(0x1f0003,FALSE,L"Local\\MimeBatch9AlpcDone");}
    HANDLE p=0;UNICODE_STRING n={sizeof(path)-2,sizeof(path),(PWSTR)path};PA pa={.Flags=0x2000000,.Max=256};LARGE_INTEGER t=deadline();
    NTSTATUS s=NtAlpcConnectPort(&p,&n,0,&pa,0x20000,0,0,0,0,0,&t);check(s==0&&p,"client connects real named ALPC port");
    if(s){SetEvent(done);return 1;}
    MESSAGE send={.h={.Data=4,.Total=sizeof(HEADER)+4},.Payload=0x11223344},reply={0};SIZE_T size=sizeof(reply);ATTR a={.Allocated=0x10000000};
    WaitForSingleObject(go,3000);
    s=NtAlpcSendWaitReceivePort(p,0x20000,&send,0,&reply,&size,&a,&t);
    check(s==0&&reply.Payload==0x55667788&&size==sizeof(HEADER)+4,"sync reply payload and actual header length");
    check(a.Valid==0x10000000 && a.Flags==0x40000 && a.Type==1,"indirect reply reports handle count");
    struct {ULONG Index,Flags,Handle,Type,Access;} info={0};
    s=NtAlpcQueryInformationMessage(p,&reply,3,&info,sizeof(info),0);
    check(s==0&&info.Handle&&info.Type==0x10&&info.Access==0x100000,"take reply event with original access and type");
    if(s==0){HANDLE e=(HANDLE)(ULONG_PTR)info.Handle;check(WaitForSingleObject(e,0)==WAIT_OBJECT_0,"transferred event references same signaled object");check(NtSetEvent(e,0)==(NTSTATUS)0xc0000022,"transferred read-only event cannot signal");CloseHandle(e);}
    info.Index=0;check(NtAlpcQueryInformationMessage(p,&reply,3,&info,sizeof(info),0)==(NTSTATUS)0xc0000225,"reply handle consumed once");
    send.h.Id=0;send.h.Callback=0;send.h.Type=3;send.h.Total=sizeof(HEADER);send.h.Data=4;
    check(NtAlpcSendWaitReceivePort(p,0,&send,0,0,0,0,0)==(NTSTATUS)0xc000000d,"mismatched short message header rejected");
    send.h.Total=sizeof(HEADER)+4;send.Payload=0x99aa;
    check(NtAlpcSendWaitReceivePort(p,0,&send,0,0,0,0,0)==0,"queue datagram");
    SetEvent(done);WaitForSingleObject(go,3000);CloseHandle(p);return failures!=0;
}
void mainCRTStartup(void){
    if(wcsstr(GetCommandLineW(),L"--alpc-client")){ExitProcess(client((void*)1));}
    UNICODE_STRING n={sizeof(path)-2,sizeof(path),(PWSTR)path};OBJECT_ATTRIBUTES oa;InitializeObjectAttributes(&oa,&n,OBJ_CASE_INSENSITIVE,0,0);PA pa={.Max=256};
    NTSTATUS s=NtAlpcCreatePort(&listener,&oa,&pa);check(s==0&&listener,"create named ALPC port");
    if(s){check(0,"BATCH9F ALPC CONTRACT REGRESSION PASS");ExitProcess(1);}
    go=CreateEventW(0,0,0,L"Local\\MimeBatch9AlpcGo");done=CreateEventW(0,1,0,L"Local\\MimeBatch9AlpcDone");source_event=CreateEventW(0,1,1,0);NtDuplicateObject(NtCurrentProcess(),source_event,NtCurrentProcess(),&read_event,0x100000,0,0);
    WCHAR exe[MAX_PATH],command[MAX_PATH+64];GetModuleFileNameW(0,exe,MAX_PATH);
    WCHAR *arch=wcsstr(exe,L"-x64.exe");if(!arch)arch=wcsstr(exe,L"-x86.exe");
    lstrcpyW(arch,sizeof(void*)==8?L"-x86.exe":L"-x64.exe");
    lstrcpyW(command,L"\"");lstrcatW(command,exe);lstrcatW(command,L"\" --alpc-client");STARTUPINFOW si={.cb=sizeof(si)};PROCESS_INFORMATION pi={0};
    check(CreateProcessW(exe,command,0,0,FALSE,0,0,0,&si,&pi),"start opposite-bitness real peer");
    HANDLE th=pi.hProcess;CloseHandle(pi.hThread);MESSAGE m={0};SIZE_T size=sizeof(m);s=recv(listener,&m,&size,0);check(s==0&&(m.h.Type&0xff)==10,"server receives connection request");
    HANDLE p=0;if(s==0){s=NtAlpcAcceptConnectPort(&p,listener,0,0,&pa,(void*)0x89ab,&m,0,1);check(s==0&&p,"server accepts connection");}
    SetEvent(go);size=sizeof(m);s=recv(listener,&m,&size,0);check(s==0&&m.Payload==0x11223344&&(m.h.Type&0xff)==1,"server receives exact request");
    if(s==0){
        ATTR a={.Allocated=0x10000000,.Valid=0x10000000,.Handle=read_event,.Access=2};m.Payload=0x55667788;
        check(NtAlpcSendWaitReceivePort(p,0,&m,&a,0,0,0,0)==(NTSTATUS)0xc0000022,"ALPC cannot amplify sender handle access");
        a.Flags=0x10000;a.Access=0;
        check(NtAlpcSendWaitReceivePort(p,0,&m,&a,0,0,0,0)==0,"reply carries read-only event");
    }
    check(WaitForSingleObject(done,4000)==WAIT_OBJECT_0,"client completes synchronous exchange");
    size=sizeof(HEADER);s=recv(listener,&m,&size,0);check(s==(NTSTATUS)0xc0000023&&size==sizeof(HEADER)+4,"short receive reports required size without consuming");
    size=sizeof(m);s=recv(listener,&m,&size,0);check(s==0&&m.Payload==0x99aa,"datagram retained after short buffer");
    SetEvent(go);check(WaitForSingleObject(th,4000)==WAIT_OBJECT_0,"client exits without hang");
    size=sizeof(m);s=recv(listener,&m,&size,0);check(s==0&&(m.h.Type&0xff)==5,"kernel close notification retains message kind");
    DWORD child_rc=99;GetExitCodeProcess(th,&child_rc);check(child_rc==0,"opposite-bitness peer validates reply handle and rights");
    CloseHandle(th);if(p)CloseHandle(p);CloseHandle(listener);CloseHandle(go);CloseHandle(done);CloseHandle(source_event);CloseHandle(read_event);
    unsigned count=failures;check(!count,"BATCH9F ALPC CONTRACT REGRESSION PASS");ExitProcess(count!=0);
}
