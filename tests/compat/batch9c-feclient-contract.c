#include <mime/win32/winbase.h>
typedef DWORD(WINAPI*F1)(ULONG_PTR);typedef DWORD(WINAPI*F2)(ULONG_PTR,ULONG_PTR);typedef DWORD(WINAPI*F3)(ULONG_PTR,ULONG_PTR,ULONG_PTR);typedef DWORD(WINAPI*F5)(ULONG_PTR,ULONG_PTR,ULONG_PTR,ULONG_PTR,ULONG_PTR);
static unsigned failures;
static void check(BOOL ok,const char*s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
void mainCRTStartup(void){
 HMODULE f=LoadLibraryW(L"feclient.dll");typedef BOOL(WINAPI*INIT)(DWORD,const void**);INIT init=f?(INIT)GetProcAddress(f,"FeClientInitialize"):0;
 struct {DWORD revision;void*const*slots;} const*info=0;check(init&&init(0x10000,(const void**)&info)&&info&&info->revision==0x10000,"dispatch revision and table");
 if(info){
  static const BYTE arity[20]={1,2,2,3,3,3,1,2,2,2,2,3,1,5,2,3,1,3,3,1};
  for(unsigned i=0;i<20;i++){if(i==1||i==2)continue;DWORD s=0;switch(arity[i]){case 1:s=((F1)info->slots[i])(0x1111);break;case 2:s=((F2)info->slots[i])(0x1111,0x2222);break;case 3:s=((F3)info->slots[i])(0x1111,0x2222,0x3333);break;case 5:s=((F5)info->slots[i])(1,2,3,4,5);break;}check(s==ERROR_NOT_SUPPORTED,"unsupported encryption slot returns exact code and stdcall ABI");}
  WCHAR dir[MAX_PATH],path[MAX_PATH];GetTempPathW(MAX_PATH,dir);GetTempFileNameW(dir,L"efs",0,path);HANDLE h=CreateFileW(path,GENERIC_READ|GENERIC_WRITE,0,0,OPEN_EXISTING,0,0);const char bytes[]="unmodified-plaintext";DWORD n;WriteFile(h,bytes,sizeof(bytes),&n,0);CloseHandle(h);
  check(((F2)info->slots[1])((ULONG_PTR)path,0)==0,"dispatch decrypt leaves unencrypted file unchanged");
  DWORD status=123;check(((F2)info->slots[2])((ULONG_PTR)path,(ULONG_PTR)&status)==0&&status==6,"dispatch reports non-EFS filesystem");
  typedef BOOL(WINAPI*DEC)(LPCWSTR,DWORD);DEC dec=(DEC)GetProcAddress(LoadLibraryW(L"advapi32.dll"),"DecryptFileW");check(dec&&dec(path,0),"self advapi and dispatch results are consistent");
  char read[32]={0};h=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,0,OPEN_EXISTING,0,0);BOOL ok=ReadFile(h,read,sizeof(read),&n,0)&&n==sizeof(bytes);for(unsigned j=0;ok&&j<n;j++)ok=read[j]==bytes[j];CloseHandle(h);check(ok,"decrypt preserves complete plaintext bytes");DeleteFileW(path);
  check(((F2)info->slots[1])((ULONG_PTR)path,0)==ERROR_FILE_NOT_FOUND,"missing file exact error");check(((F2)info->slots[1])(0,0)==ERROR_INVALID_PARAMETER,"null filename exact error");check(((F2)info->slots[1])((ULONG_PTR)path,1)==ERROR_INVALID_PARAMETER,"reserved flag error precedence");
  const void*same=0;check(init(0,&same)&&same==info,"initializer returns table for caller revision");
 }
 SetLastError(0);check(init&&!init(0x10000,0)&&GetLastError()==ERROR_INVALID_PARAMETER,"null initialization output guarded");unsigned n=failures;check(!n,"BATCH9C FECLIENT REGRESSION PASS");ExitProcess(n!=0);
}
