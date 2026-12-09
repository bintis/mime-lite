#include <mime/win32/winbase.h>
#include <mime/ntapi.h>
static unsigned failures;
static void check(BOOL ok,const char *s){DWORD w;WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0);WriteFile(GetStdHandle((DWORD)-11),s,lstrlenA(s),&w,0);WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0);failures+=!ok;}
static void counters(void){
 WCHAR path[MAX_PATH];GetTempPathW(MAX_PATH,path);lstrcatW(path,L"batch8-io.tmp");HANDLE f=CreateFileW(path,GENERIC_READ|GENERIC_WRITE,0,0,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,0);check(f!=INVALID_HANDLE_VALUE,"I/O file");BYTE data[4096]={0};IO_COUNTERS a,b;DWORD w=0,r=0;LARGE_INTEGER zero={0};
 BOOL ok=GetProcessIoCounters(GetCurrentProcess(),&a);ok=ok&&WriteFile(f,data,sizeof(data),&w,0)&&SetFilePointerEx(f,zero,0,FILE_BEGIN)&&ReadFile(f,data,sizeof(data),&r,0)&&GetProcessIoCounters(GetCurrentProcess(),&b);
 check(ok&&w==4096&&r==4096,"I/O transfer");check(b.ReadOperationCount==a.ReadOperationCount+1&&b.WriteOperationCount==a.WriteOperationCount+1,"read/write operation count");check(b.ReadTransferCount==a.ReadTransferCount+4096&&b.WriteTransferCount==a.WriteTransferCount+4096,"read/write byte count");
 IO_STATUS_BLOCK ios;ULONG alignment=~0u;check(NT_SUCCESS(NtQueryInformationFile(f,&ios,&alignment,sizeof(alignment),(FILE_INFORMATION_CLASS)17)),"file alignment information");
 check(NtQueryInformationFile(f,&ios,&alignment,1,(FILE_INFORMATION_CLASS)17)==STATUS_INFO_LENGTH_MISMATCH,"short alignment buffer");CloseHandle(f);DeleteFileW(path);
}
static void views(void){
 const WCHAR *wide=L"Software\\Classes\\MimeBatch8Shared";const WCHAR *alias=L"Software\\Wow6432Node\\Classes\\MimeBatch8Shared";
 HKEY key=0;DWORD marker=0x12345678,out=0,type=0,size=4;LONG rc=RegCreateKeyExW(HKEY_LOCAL_MACHINE,wide,0,0,0,KEY_ALL_ACCESS|KEY_WOW64_64KEY,0,&key,0);check(!rc,"shared class fixture");if(rc)return;
 RegSetValueExW(key,L"marker",0,REG_DWORD,(BYTE*)&marker,4);RegCloseKey(key);
 rc=RegOpenKeyExW(HKEY_LOCAL_MACHINE,alias,0,KEY_READ|KEY_WOW64_32KEY,&key);check(!rc,"Wow6432Node Classes alias");if(!rc){rc=RegQueryValueExW(key,L"marker",0,&type,(BYTE*)&out,&size);check(!rc&&size==4&&out==marker,"shared class alias reads same value");RegCloseKey(key);}
 HKEY root=0;rc=RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"Software\\Wow6432Node",0,KEY_READ|KEY_WOW64_32KEY,&root);if(!rc){rc=RegOpenKeyExW(root,L"Classes\\MimeBatch8Shared",0,KEY_READ,&key);check(!rc,"relative open through physical node");if(!rc){out=0;size=4;check(!RegQueryValueExW(key,L"marker",0,&type,(BYTE*)&out,&size)&&out==marker,"relative alias value");RegCloseKey(key);}RegCloseKey(root);}
 RegDeleteKeyExW(HKEY_LOCAL_MACHINE,wide,KEY_WOW64_64KEY,0);
 const WCHAR *cls=L"Software\\Classes\\CLSID\\{985efad6-0100-0000-0000-000000000008}";
 for(unsigned i=0;i<2;i++){DWORD view=i?KEY_WOW64_32KEY:KEY_WOW64_64KEY;rc=RegCreateKeyExW(HKEY_LOCAL_MACHINE,cls,0,0,0,KEY_ALL_ACCESS|view,0,&key,0);check(!rc,"redirected CLSID fixture");if(!rc){marker=i+1;RegSetValueExW(key,L"marker",0,REG_DWORD,(BYTE*)&marker,4);RegCloseKey(key);}}
 for(unsigned i=0;i<2;i++){DWORD view=i?KEY_WOW64_32KEY:KEY_WOW64_64KEY;rc=RegOpenKeyExW(HKEY_LOCAL_MACHINE,cls,0,KEY_READ|view,&key);out=0;size=4;check(!rc&&!RegQueryValueExW(key,L"marker",0,&type,(BYTE*)&out,&size)&&out==i+1,"CLSID views remain separate");if(!rc)RegCloseKey(key);RegDeleteKeyExW(HKEY_LOCAL_MACHINE,cls,view,0);}
}
static void volumes(void){
 WCHAR name[80],paths[80];DWORD seen=0,need=0;HANDLE find=FindFirstVolumeW(name,80);check(find!=INVALID_HANDLE_VALUE,"volume enumeration");if(find==INVALID_HANDLE_VALUE)return;
 do{check(GetVolumePathNamesForVolumeNameW(name,paths,80,&need)&&need>=5,"volume name resolves mount path");if(paths[0]>='A'&&paths[0]<='Z')seen|=1u<<(paths[0]-'A');}while(FindNextVolumeW(find,name,80));
 check(GetLastError()==ERROR_NO_MORE_FILES,"volume enumeration ends");FindVolumeClose(find);check((seen&((1u<<2)|(1u<<25)))==((1u<<2)|(1u<<25)),"C and Z enumerated");
}
void mainCRTStartup(void){counters();views();volumes();check(!failures,"REGRESSION PASS");ExitProcess(!!failures);}
