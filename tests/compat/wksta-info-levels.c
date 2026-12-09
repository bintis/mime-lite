
#include <mime/win32/winbase.h>
typedef struct { DWORD platform; PWSTR computer,group; DWORD major,minor; PWSTR root; DWORD users; } WKSTA;
DECLSPEC_IMPORT DWORD WINAPI NetWkstaGetInfo(PWSTR,DWORD,BYTE**);
DECLSPEC_IMPORT DWORD WINAPI NetWkstaUserGetInfo(PWSTR,DWORD,BYTE**);
DECLSPEC_IMPORT DWORD WINAPI NetApiBufferFree(void*);
static unsigned failures;
static void check(BOOL ok,const char*s){DWORD n=0,w;while(s[n])n++;WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0);WriteFile(GetStdHandle((DWORD)-11),s,n,&w,0);WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0);if(!ok)failures++;}
void mainCRTStartup(void){
    for(unsigned rep=0;rep<8;rep++)for(DWORD level=100;level<=102;level++){
        BYTE *buf=0;DWORD e=NetWkstaGetInfo(0,level,&buf);
        check(!e && buf,"get workstation level 100/101/102");
        if(buf){WKSTA*p=(WKSTA*)buf;check(p->platform==500 && p->computer && *p->computer && p->group && p->major==10,"common fields");
            if(level>=101)check(p->root!=0,"lanroot only at level 101+");
            if(level==102)check(p->users>=1,"logged on users");
            check(NetApiBufferFree(buf)==0,"free flattened buffer");}
    }
    DWORD levels[]={0,1,1101};
    for(unsigned i=0;i<3;i++){BYTE *buf=0;check(NetWkstaUserGetInfo(0,levels[i],&buf)==0 && buf,"user info supported level");if(buf)NetApiBufferFree(buf);}
    BYTE *buf=(void*)1;check(NetWkstaGetInfo(0,99,&buf)==124 && !buf,"invalid level clears output");
    check(NetWkstaGetInfo(0,100,0)==87,"null output rejected");
    check(!failures,"REGRESSION PASS");ExitProcess(!!failures);
}
