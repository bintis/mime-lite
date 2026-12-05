/* Cross-check public and native layouts against the CPUID seen by this guest.
 * No host /proc or sysfs values are used as the reference. */
#include <mime/win32/winbase.h>
#include <mime/win32/powrprof.h>
#include <mime/ntapi.h>
DECLSPEC_IMPORT NTSTATUS NTAPI NtAdjustPrivilegesToken(HANDLE,BOOLEAN,PVOID,ULONG,PVOID,PULONG);
static unsigned failures;
static void check(BOOL ok, const char *s) {
    HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
    WriteFile(o, s, lstrlenA(s), 0, 0); WriteFile(o, "\r\n", 2, 0, 0); failures += !ok;
}
static void cpuid(ULONG leaf, ULONG sub, ULONG r[4]) {
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(sub));
}
static BOOL equal(const void *a,const void *b,ULONG n){const BYTE*x=a,*y=b;for(ULONG i=0;i<n;i++)if(x[i]!=y[i])return FALSE;return TRUE;}
static BYTE ex[65536], nt[65536], old[65536];
static ULONG smt_bits(void) {
    ULONG r[4]; cpuid(0,0,r); ULONG max=r[0];
    for (ULONG k=0;k<2;k++) {
        ULONG leaf=k?0xB:0x1F;if(max<leaf)continue;
        cpuid(leaf,0,r);if((r[1]&65535)&&((r[2]>>8)&255)==1)return r[0]&31;
    }
    cpuid(0x80000000,0,r);max=r[0];cpuid(0x80000001,0,r);
    if(max>=0x8000001E&&(r[2]&(1u<<22))) {
        cpuid(0x8000001E,0,r);ULONG n=((r[1]>>8)&255)+1, b=0;while((1u<<b)<n)b++;return b;
    }
    return 0;
}
static BOOL cache_from_cpuid(const CACHE_RELATIONSHIP *c) {
    ULONG r[4];cpuid(0,0,r);ULONG max=r[0];cpuid(0x80000000,0,r);ULONG ext=r[0];
    cpuid(0x80000001,0,r);BOOL amdtop=r[2]&(1u<<22);
    BOOL deterministic=FALSE;
    for(ULONG k=0;k<2;k++) {
        ULONG leaf=k?0x8000001D:4;
        if((!k&&max<4)||(k&&(!amdtop||ext<leaf)))continue;
        for(ULONG j=0;j<32;j++) {
            cpuid(leaf,j,r);ULONG type=r[0]&31;if(!type)break;deterministic=TRUE;
            ULONG line=(r[1]&4095)+1,ways=(r[1]>>22)+1;
            ULONGLONG bytes=(ULONGLONG)line*(((r[1]>>12)&1023)+1)*ways*((ULONGLONG)r[2]+1);
            if(c->Level==((r[0]>>5)&7)&&c->Type==(type==1?2:type==2?1:0)&&
               c->LineSize==line&&c->CacheSize==bytes&&c->Associativity==((r[0]&512)||ways>255?255:ways))return TRUE;
        }
        if(deterministic)return FALSE;
    }
    if(ext>=0x80000005&&c->Level==1) {
        cpuid(0x80000005,0,r);ULONG v=r[c->Type==CacheData?2:3];
        return c->CacheSize==(v>>24)*1024&&c->LineSize==(v&255)&&c->Associativity==((v>>16)&255);
    }
    if(ext>=0x80000006&&c->Level>=2) {
        cpuid(0x80000006,0,r);ULONG v=r[c->Level==2?2:3];
        return c->CacheSize==(c->Level==2?(v>>16)*1024:(v>>18)*512*1024)&&c->LineSize==(v&255);
    }
    return FALSE;
}
static void topology(void) {
    SYSTEM_INFO si;GetSystemInfo(&si);ULONG n=si.dwNumberOfProcessors;
    check(n>0&&n<=64,"guest CPU count fits group");
    ULONG rel=RelationAll,need=0;
    check(!GetLogicalProcessorInformationEx(RelationAll,0,&need)&&GetLastError()==ERROR_INSUFFICIENT_BUFFER&&need>0&&need<sizeof(ex),"public topology required size");
    if(!need||need>=sizeof(ex))return;
    DWORD room=need-1;ex[0]=0x5a;ex[need]=0xa5;
    check(!GetLogicalProcessorInformationEx(RelationAll,(void*)ex,&room)&&room==need&&ex[0]==0x5a&&ex[need]==0xa5,"short public buffer untouched and reports exact size");
    room=sizeof(ex)-1;check(GetLogicalProcessorInformationEx(RelationAll,(void*)ex,&room)&&room==need&&ex[need]==0xa5,"public topology and end sentinel");
    ULONG got=0;check(NtQuerySystemInformationEx(107,&rel,4,nt,sizeof(nt),&got)==0&&got==need&&equal(ex,nt,got),"native extended layout exactly matches public across bitness");
    ULONG bits=smt_bits(),core_count=0,cache_count=0;ULONGLONG seen=0;
    for(ULONG at=0;at<need;) {
        SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *r=(void*)(ex+at);
        if(r->Size<8||r->Size>need-at){check(FALSE,"record size bounded");break;}
        if(r->Relationship==RelationProcessorCore) {
            ULONG_PTR mask=r->Processor.GroupMask[0].Mask;core_count++;
            check(mask&&!(seen&mask)&&r->Processor.GroupCount==1,"nonoverlapping core affinities");
            seen|=mask;
            if(n<=sizeof(void*)*8) {
                ULONG first=0;while(first<n&&!(mask&((ULONG_PTR)1<<first)))first++;
                ULONG_PTR expected=0;for(ULONG j=0;j<n;j++)if((j>>bits)==(first>>bits))expected|=(ULONG_PTR)1<<j;
                check(mask==expected&&r->Processor.Flags==!!(mask&(mask-1)),"core sharing and SMT flag follow guest CPUID");
            }
        }
        if(r->Relationship==RelationCache){cache_count++;check(cache_from_cpuid(&r->Cache),"cache level size ways and line follow CPUID");}
        at+=r->Size;
    }
    check(core_count&&cache_count&&seen==(n>=sizeof(void*)*8?~(ULONG_PTR)0:((ULONG_PTR)1<<n)-1),"cores cover all visible processors and caches exist");
    for(ULONG k=0;k<=7;k++) {
        DWORD size=sizeof(ex);got=sizeof(nt);
        check(GetLogicalProcessorInformationEx(k,(void*)ex,&size)&&NtQuerySystemInformationEx(107,&k,4,nt,sizeof(nt),&got)==0&&got==size&&equal(ex,nt,size),"relationship filter matches native");
    }
    DWORD oldsize=sizeof(old);check(GetLogicalProcessorInformation((void*)old,&oldsize),"legacy topology public");
    got=sizeof(nt); NTSTATUS legacy=NtQuerySystemInformation(73,nt,sizeof(nt),&got);
    if(sizeof(void*)==8)for(ULONG at=0;at<got;at+=32)for(ULONG k=12;k<16;k++)nt[at+k]=0;
    check(legacy==0&&got==oldsize&&equal(old,nt,got),"legacy native and public layouts agree");
    check(NtQuerySystemInformationEx(107,0,4,nt,sizeof(nt),&got)==STATUS_INVALID_PARAMETER,"missing native relation rejected");
    rel=99;check(!GetLogicalProcessorInformationEx(rel,(void*)ex,&need)&&GetLastError()==ERROR_INVALID_PARAMETER,"invalid relation rejected");
    HANDLE process=0;got=0;need=0;
    check(!GetSystemCpuSetInformation(0,0,&need,0,0)&&GetLastError()==ERROR_INSUFFICIENT_BUFFER,"CPU set required size");
    check(GetSystemCpuSetInformation((void*)ex,sizeof(ex),&need,0,0)&&NtQuerySystemInformationEx(175,&process,sizeof(process),nt,sizeof(nt),&got)==0&&got==need&&equal(ex,nt,got),"CPU set native and public agree");
    for(ULONG at=0;at<need;at+=sizeof(SYSTEM_CPU_SET_INFORMATION)) {
        SYSTEM_CPU_SET_INFORMATION *s=(void*)(ex+at);ULONG index=at/sizeof(*s);
        check(s->Size==sizeof(*s)&&s->CpuSet.Id==0x100+index&&s->CpuSet.LogicalProcessorIndex==index&&s->CpuSet.CoreIndex==((index>>bits)<<bits),"CPU set identity and core assignment");
    }
    process=(HANDLE)0x1234;check(!GetSystemCpuSetInformation((void*)ex,sizeof(ex),&need,process,0)&&GetLastError()==ERROR_INVALID_HANDLE,"invalid process handle refused after cache warmup");
}
static void power(void) {
    BYTE state[33], public_state[33];for(unsigned i=0;i<33;i++)state[i]=public_state[i]=0xa5;
    check(NtPowerInformation(5,0,0,state,31)==STATUS_BUFFER_TOO_SMALL&&state[0]==0xa5,"battery short buffer unchanged");
    check(NtPowerInformation(5,0,0,0,32)==STATUS_INVALID_PARAMETER,"battery null output rejected");
    check(NtPowerInformation(5,0,0,state,32)==0&&state[0]==1&&state[1]==0&&state[32]==0xa5,"native desktop battery state and bounds");
    BOOL zero=TRUE;for(unsigned i=1;i<32;i++)if(state[i])zero=FALSE;check(zero,"absent battery fields zero");
    check(CallNtPowerInformation(SystemBatteryState,0,0,public_state,32)==0&&equal(state,public_state,33),"power facade matches native battery");
    SYSTEM_POWER_STATUS p;check(GetSystemPowerStatus(&p)&&p.ACLineStatus==1&&(p.BatteryFlag&128),"existing system power status still has no battery");
    HANDLE token=0;check(NtOpenProcessToken(GetCurrentProcess(),0x28,&token)==0,"open own privilege token");
    if(token){BYTE saved[2048];ULONG size=0;struct{ULONG count,low;LONG high;ULONG attr;}priv={1,19,0,0};
        check(NtQueryInformationToken(token,3,saved,sizeof(saved),&size)==0,"save privileges");
        NtAdjustPrivilegesToken(token,FALSE,&priv,0,0,0);
        ULONG input=0;check(NtPowerInformation(5,&input,4,state,32)==STATUS_PRIVILEGE_NOT_HELD,"battery input enforces shutdown privilege");
        NtAdjustPrivilegesToken(token,FALSE,saved,0,0,0);NtClose(token);
    }
}

static void processor_control(void) {
    ULONG regs[4], flush[9], size=0;
    cpuid(1,0,regs);ULONG line=(regs[1]>>8&255)*8;BOOL clflush=regs[3]&(1u<<19);
    cpuid(7,0,regs);ULONG methods=clflush?(1|((regs[1]>>23&1)<<1)|((regs[1]>>24&1)<<2)):0;
    for(unsigned i=0;i<9;i++)flush[i]=0xa5a5a5a5;
    check(NtQuerySystemInformation(192,flush,31,&size)==STATUS_INFO_LENGTH_MISMATCH&&size==32&&flush[0]==0xa5a5a5a5,"flush short buffer returns size without writes");
    check(NtQuerySystemInformation(192,flush,32,&size)==0&&size==32&&flush[0]==methods&&flush[1]==(clflush?line:0)&&flush[8]==0xa5a5a5a5,"flush capabilities and line size follow CPUID");
    ULONG kva=0;check(NtQuerySystemInformation(196,&kva,4,&size)==0&&size==4&&!(kva&15)&&!(kva&(1u<<13))&&(kva&(1u<<5)),"VA shadow report does not invent enabled mitigations");
    check(!!(kva&(1u<<12))==!!(regs[3]&(1u<<28)),"L1 flush capability follows CPUID");
    ULONG spec[3]={0,0,0xa5a5a5a5};
    check(NtQuerySystemInformation(201,spec,8,&size)==0&&size==8&&spec[2]==0xa5a5a5a5,"speculation report size and bounds");
    check(!(spec[0]&((1u<<0)|(1u<<8)|(1u<<10)|(1u<<11)|(1u<<14)|(1u<<15)|(1u<<16)|(1u<<25))),"inactive kernel mitigation policies are not claimed enabled");
    SYSTEM_INFO si;GetSystemInfo(&si);cpuid(1,0,regs);ULONG family=(regs[0]>>8)&15;if(family==15)family+=(regs[0]>>20)&255;
    check(si.wProcessorLevel==family,"Win32 CPU family matches guest CPUID in both bitnesses");
}
void mainCRTStartup(void){topology();power();processor_control();check(!failures,"BATCH9F TOPOLOGY POWER REGRESSION PASS");ExitProcess(failures?1:0);}
