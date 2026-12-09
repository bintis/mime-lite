#include <mime/win32/winbase.h>
static BYTE out[65536];
static void metric(const char*name,LONGLONG ticks,LONGLONG frequency){char b[100],digits[24];unsigned n=0,k=0;const char*p="METRIC ";while(*p)b[n++]=*p++;while(*name)b[n++]=*name++;b[n++]=' ';ULONGLONG us=ticks*1000000/frequency;do{digits[k++]='0'+us%10;us/=10;}while(us);while(k)b[n++]=digits[--k];p=" us\r\n";while(*p)b[n++]=*p++;WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),b,n,0,0);}

void mainCRTStartup(void) {
    LARGE_INTEGER a,b,f;QueryPerformanceFrequency(&f);
    DWORD n=sizeof(out);if(!GetLogicalProcessorInformationEx(RelationAll,(void*)out,&n))ExitProcess(1);
    for(unsigned r=0;r<5;r++) {
        QueryPerformanceCounter(&a);
        for(unsigned i=0;i<10000;i++){n=sizeof(out);if(!GetLogicalProcessorInformation((void*)out,&n))ExitProcess(2);}
        QueryPerformanceCounter(&b);metric("topology-old-10k",b.QuadPart-a.QuadPart,f.QuadPart);
        QueryPerformanceCounter(&a);
        for(unsigned i=0;i<10000;i++){n=sizeof(out);if(!GetLogicalProcessorInformationEx(RelationAll,(void*)out,&n))ExitProcess(3);}
        QueryPerformanceCounter(&b);metric("topology-ex-10k",b.QuadPart-a.QuadPart,f.QuadPart);
        QueryPerformanceCounter(&a);
        for(unsigned i=0;i<10000;i++){n=sizeof(out);if(!GetSystemCpuSetInformation((void*)out,sizeof(out),&n,0,0))ExitProcess(4);}
        QueryPerformanceCounter(&b);metric("topology-sets-10k",b.QuadPart-a.QuadPart,f.QuadPart);
    }
    const char *p="BATCH9F TOPOLOGY PERF REGRESSION PASS\r\n";
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),p,lstrlenA(p),0,0);ExitProcess(0);
}
