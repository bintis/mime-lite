#include <mime/win32/winbase.h>
#include "support/batch9/mimedatabase-oracle.h"
static unsigned failures;
static void check(BOOL ok,const char*s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
void mainCRTStartup(void){
 for(unsigned view=0;view<2;view++){
  unsigned errors=0;
  for(unsigned i=0;i<sizeof(expected)/sizeof(expected[0]);i++){
   HKEY key=0;BYTE buf[2048];DWORD bytes=sizeof(buf),type=0;LONG e=RegOpenKeyExW(HKEY_CLASSES_ROOT,expected[i].key,0,KEY_READ|(view?KEY_WOW64_32KEY:KEY_WOW64_64KEY),&key);
   if(!e)e=RegQueryValueExW(key,expected[i].name,0,&type,buf,&bytes);
   BOOL ok=!e&&type==expected[i].type&&bytes==expected[i].size;
   for(unsigned j=0;ok&&j<bytes;j++)ok=buf[j]==expected[i].data[j];
   if(!ok){errors++;HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,"MISMATCH ",9,0,0);char s[600];int n=WideCharToMultiByte(CP_UTF8,0,expected[i].key,-1,s,sizeof(s),0,0);if(n)WriteFile(o,s,n-1,0,0);WriteFile(o,"\r\n",2,0,0);}
   if(key)RegCloseKey(key);
  }
  check(!errors,view?"all upstream MIME database values in 32-bit view":"all upstream MIME database values in 64-bit view");
 }
 unsigned n=failures;check(!n,"BATCH9D MIME DATABASE REGRESSION PASS");ExitProcess(n!=0);
}
