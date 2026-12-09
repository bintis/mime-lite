#include <mime/ntapi.h>
#include <mime/win32/winbase.h>
NTSTATUS NTAPI RtlOpenCurrentUser(ACCESS_MASK access, PHANDLE key);
static unsigned failures;
static void check(BOOL ok,const char*s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
static ULONG tags(HANDLE key){ULONG v=0xdead,n=0;check(NtQueryKey(key,7,&v,4,&n)==0&&n==4,"query exact handle tags ABI");return v;}
static NTSTATUS open(HANDLE root,const WCHAR*name,ULONG access,HANDLE*out){UNICODE_STRING n;RtlInitUnicodeString(&n,name);OBJECT_ATTRIBUTES oa;InitializeObjectAttributes(&oa,&n,OBJ_CASE_INSENSITIVE,root,0);return NtOpenKey(out,access,&oa);}
static DWORD marker(HANDLE h){WCHAR value[4];DWORD type=0,n=4;LONG e=RegQueryValueExW(h,L"Marker",0,&type,(BYTE*)value,&n);return e||type!=REG_DWORD?0:*(DWORD*)value;}
void mainCRTStartup(void){
 HANDLE current_user=0;
 check(RtlOpenCurrentUser(KEY_READ,&current_user)==0&&current_user&&tags(current_user)==0,"RtlOpenCurrentUser opens the current user hive without tags");
 if(current_user)CloseHandle(current_user);
 HKEY a=0,b=0;const WCHAR*path=L"Software\\MimeBatch9Tags";DWORD disp,v;
 check(RegCreateKeyExW(HKEY_CURRENT_USER,path,0,0,0,KEY_ALL_ACCESS|KEY_WOW64_64KEY,0,&a,&disp)==0,"create explicit 64 view");
 check(RegCreateKeyExW(HKEY_CURRENT_USER,path,0,0,0,KEY_ALL_ACCESS|KEY_WOW64_32KEY,0,&b,&disp)==0,"create explicit 32 view");
 if(a&&b){
  check((tags(a)&0x300)==0x100&&(tags(b)&0x300)==0x200,"Win32 wrappers assign explicit handle view tags");
  v=0x12340200;check(NtSetInformationKey(a,5,&v,4)==0&&tags(a)==0x200,"tags keep low sixteen bits");
  HANDLE empty=0;check(open(a,L"",KEY_READ|KEY_WOW64_64KEY,&empty)==0&&tags(empty)==0x200,"empty native reopen inherits tags despite opposite selector");if(empty)CloseHandle(empty);
  HANDLE dup=0;check(NtDuplicateObject(NtCurrentProcess(),a,NtCurrentProcess(),&dup,0,0,DUPLICATE_SAME_ACCESS)==0,"duplicate key body");v=0x100;check(NtSetInformationKey(dup,5,&v,4)==0&&tags(a)==0x100,"duplicate shares key body tags");CloseHandle(dup);
  HANDLE read=0;check(open(a,L"",KEY_QUERY_VALUE,&read)==0,"read-only key for tags");v=0x200;check(NtSetInformationKey(read,5,&v,4)==0&&tags(read)==0x200,"handle tags require no write-value permission");
  check(NtSetInformationKey(read,5,&v,3)==(NTSTATUS)0xc0000004,"tag size checked exactly");check(NtSetInformationKey(read,6,&v,4)==(NTSTATUS)0xc0000003,"unknown set class rejected");CloseHandle(read);
  HANDLE both=0;NTSTATUS st=open(a,L"",KEY_READ|0x300,&both);
#ifdef _WIN64
  check(st==0,"native 64-bit both selectors mean no view");
#else
  check(st==(NTSTATUS)0xc000000d,"WoW64 rejects both selectors before kernel");
#endif
  if(both)CloseHandle(both);
  HKEY bad=(void*)1;check(RegOpenKeyExW(a,L"",0,KEY_READ|0x300,&bad)==ERROR_INVALID_PARAMETER,"Win32 both selectors remain invalid");
  CloseHandle(a);CloseHandle(b);RegDeleteKeyW(HKEY_CURRENT_USER,path);
 }
 HANDLE sw=0;check(open(0,L"\\Registry\\Machine\\Software",KEY_READ|KEY_WOW64_64KEY,&sw)==0,"open raw native SOFTWARE");
 if(sw){check(tags(sw)==0,"native selector does not become a handle tag");v=0x200;check(NtSetInformationKey(sw,5,&v,4)==0,"tag native root 32-bit");HANDLE cls=0;check(open(sw,L"Classes",KEY_READ,&cls)==0&&tags(cls)==0x200,"child inherits root handle tags");if(cls)CloseHandle(cls);CloseHandle(sw);}

 HKEY m64=0,m32=0;const WCHAR*child=L"Software\\MimeBatch9TagRouting\\Child";
 check(!RegCreateKeyExW(HKEY_LOCAL_MACHINE,child,0,0,0,KEY_ALL_ACCESS|KEY_WOW64_64KEY,0,&m64,0),"create isolated machine64 marker");
 check(!RegCreateKeyExW(HKEY_LOCAL_MACHINE,child,0,0,0,KEY_ALL_ACCESS|KEY_WOW64_32KEY,0,&m32,0),"create isolated machine32 marker");
 if(m64&&m32){v=64;RegSetValueExW(m64,L"Marker",0,REG_DWORD,(BYTE*)&v,4);v=32;RegSetValueExW(m32,L"Marker",0,REG_DWORD,(BYTE*)&v,4);
  HANDLE root=0,k=0,independent=0;check(open(0,L"\\Registry\\Machine\\Software",KEY_READ|KEY_WOW64_64KEY,&root)==0,"native routing root");
  if(root){
   v=0x200;check(!NtSetInformationKey(root,5,&v,4),"set root tag32");check(!open(root,L"MimeBatch9TagRouting\\Child",KEY_READ,&k)&&marker(k)==32,"tag32 redirects actual nonempty child to marker32");if(k)CloseHandle(k);k=0;
   v=0x100;check(!NtSetInformationKey(root,5,&v,4),"set root tag64");check(!open(root,L"MimeBatch9TagRouting\\Child",KEY_READ,&k)&&marker(k)==64,"tag64 redirects actual nonempty child to marker64");if(k)CloseHandle(k);k=0;
   check(!open(root,L"MimeBatch9TagRouting",KEY_READ|KEY_WOW64_32KEY,&k)&&tags(k)==0x100,"selector32 picks current key but inherits root tag64");
   if(k){HANDLE sub=0;check(!open(k,L"Child",KEY_READ,&sub)&&marker(sub)==64,"following child follows inherited tag64 rather than prior selector32");if(sub)CloseHandle(sub);HANDLE blank=0;check(!open(k,L"",KEY_READ|KEY_WOW64_64KEY,&blank)&&tags(blank)==0x100,"empty opposite-selector key retains inherited tag");if(blank)CloseHandle(blank);CloseHandle(k);}
   check(!open(root,L"",KEY_READ,&independent),"independent key body open");v=0x200;check(!NtSetInformationKey(independent,5,&v,4)&&tags(root)==0x100,"independent opened body tag change does not modify original");CloseHandle(independent);CloseHandle(root);
  }
  RegCloseKey(m64);RegCloseKey(m32);RegDeleteKeyExW(HKEY_LOCAL_MACHINE,child,KEY_WOW64_64KEY,0);RegDeleteKeyExW(HKEY_LOCAL_MACHINE,child,KEY_WOW64_32KEY,0);RegDeleteKeyExW(HKEY_LOCAL_MACHINE,L"Software\\MimeBatch9TagRouting",KEY_WOW64_64KEY,0);RegDeleteKeyExW(HKEY_LOCAL_MACHINE,L"Software\\MimeBatch9TagRouting",KEY_WOW64_32KEY,0);
 }
 unsigned n=failures;check(!n,"BATCH9C REGISTRY TAGS REGRESSION PASS");ExitProcess(n!=0);
}
