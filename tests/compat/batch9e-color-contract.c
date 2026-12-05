#include <mime/ntuser.h>
#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>
DECLSPEC_IMPORT int WINAPI SetICMMode(HDC,int);
static unsigned failures;
static void check(BOOL ok,const char *s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
static void objects(void){
 LOGCOLORSPACEW log={.lcsSignature=0x50534f43,.lcsVersion=0x400,.lcsSize=sizeof(log),.lcsCSType=0x73524742,.lcsIntent=4};lstrcpyW(log.lcsFilename,L"Independent sRGB");
 LOGCOLORSPACEW bad=log;bad.lcsSignature=0;check(!CreateColorSpaceW(&bad),"unsigned logical color space rejected");bad=log;bad.lcsSize--;check(!CreateColorSpaceW(&bad),"wrong logical-color-space ABI size rejected");
 HCOLORSPACE cs=CreateColorSpaceW(&log);check(cs&&GetObjectType(cs)==OBJ_COLORSPACE,"create logical color space as real GDI object");
 BYTE bytes[sizeof(LOGCOLORSPACEW)+16];for(unsigned i=0;i<sizeof(bytes);i++)bytes[i]=0xa5;
 check(!GetLogColorSpaceW(cs,(LOGCOLORSPACEW*)bytes,sizeof(log)-1)&&bytes[0]==0xa5,"short log buffer remains untouched");
 check(GetLogColorSpaceW(cs,(LOGCOLORSPACEW*)bytes,sizeof(log))&&!lstrcmpW(((LOGCOLORSPACEW*)bytes)->lcsFilename,log.lcsFilename)&&bytes[sizeof(log)]==0xa5,"logical color space exact round trip and trailing guard");
 HDC dc=CreateCompatibleDC(0);HCOLORSPACE stock=GetColorSpace(dc);check(stock&&stock!=cs&&SetColorSpace(dc,cs)==stock&&GetColorSpace(dc)==cs,"DC selects color object and returns stock predecessor");
 check(!DeleteColorSpace(cs),"selected color space cannot be deleted");int level=SaveDC(dc);SetColorSpace(dc,stock);check(!DeleteColorSpace(cs),"saved DC state retains color object");
 check(RestoreDC(dc,level)&&GetColorSpace(dc)==cs,"RestoreDC restores selected color space");SetColorSpace(dc,stock);check(DeleteColorSpace(cs)&&!DeleteColorSpace(cs)&&!GetLogColorSpaceW(cs,(LOGCOLORSPACEW*)bytes,sizeof(log)),"deselected color object deletes once and stale handle is rejected");
 HDC many[40];BOOL ok=TRUE;for(int i=0;i<40;i++){many[i]=CreateCompatibleDC(0);ok&=many[i]&&SetICMMode(many[i],2)&&SetICMMode(many[i],3)==2;}check(ok,"ICM mode stored per DC beyond old 32-slot limit");
 DWORD state=0;check(NtGdiGetDCDword(many[0],MIME_DCDW_ICM,&state)&&state==0x101,"public ICM mode reaches kernel DC state");level=SaveDC(many[0]);SetICMMode(many[0],1);check(RestoreDC(many[0],level)&&SetICMMode(many[0],3)==2,"ICM mode survives SaveDC/RestoreDC");
 check(NtGdiSetIcmMode(many[0],1,1024)&&SetICMMode(many[0],3)==4,"native outside-DC mode visible in public query");check(NtGdiSetIcmMode(many[0],2,1)&&NtGdiGetDCDword(many[0],MIME_DCDW_ICM,&state)&&(state&0x20),"native proofing flag retained");
 check(!NtGdiSetIcmMode(many[0],99,99)&&!SetICMMode(many[0],0),"invalid ICM kind and public mode rejected");
 for(int i=0;i<40;i++)DeleteDC(many[i]);check(!SetICMMode(many[0],3),"deleted DC has no ICM state");DeleteDC(dc);
}
typedef struct ENUMTYPE {DWORD size,version,fields;PCWSTR device;DWORD rest[18];} ENUMTYPE;
typedef struct PROFILE {DWORD type;void *data;DWORD size;} PROFILE;
static void directory_contract(HMODULE m) {
 BOOL (WINAPI *dir)(PCWSTR,PWSTR,DWORD*)=(void*)GetProcAddress(m,"GetColorDirectoryW");
 BOOL (WINAPI *enumerate)(PCWSTR,ENUMTYPE*,BYTE*,DWORD*,DWORD*)=(void*)GetProcAddress(m,"EnumColorProfilesW");
 WCHAR root[MAX_PATH],path[MAX_PATH];DWORD n=sizeof(root);check(dir&&dir(0,root,&n),"obtain real isolated color directory");
 const WCHAR*names[]={L"9E-A.cdmp",L"9E-B.camp",L"9E-C.gmmp"};
 for(int i=0;i<3;i++){lstrcpyW(path,root);lstrcatW(path,L"\\");lstrcatW(path,names[i]);HANDLE h=CreateFileW(path,GENERIC_WRITE,0,0,CREATE_NEW,0,0);DWORD wrote;const char bytes[]="<IndependentFixture/>";check(h!=INVALID_HANDLE_VALUE&&WriteFile(h,bytes,sizeof(bytes)-1,&wrote,0),"create independent WCS extension fixture");if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);}
 ENUMTYPE e={.size=sizeof(e),.version=0x300,.fields=0x10020};e.rest[5]=0x12345678;e.rest[17]=0x87654321;
 DWORD count=0,need=0;check(!enumerate(0,&e,0,&need,&count)&&GetLastError()==122&&need>6&&count>=3,"WCS models survive unmatched class and device-class filters");
 BYTE *out=HeapAlloc(GetProcessHeap(),0,need+2);for(DWORD i=0;i<need+2;i++)out[i]=0xa5;DWORD shortsize=need-2;check(!enumerate(0,&e,out,&shortsize,&count)&&shortsize==need&&out[0]==0xa5,"short profile list leaves output unchanged and returns exact bytes");
 n=need;BOOL ok=enumerate(0,&e,out,&n,&count);int found=0;for(WCHAR*q=(void*)out;ok&&*q;q+=lstrlenW(q)+1)for(int i=0;i<3;i++)if(!lstrcmpW(q,names[i]))found|=1<<i;check(ok&&found==7&&out[need]==0xa5,"all independent WCS filenames enumerated with bounded multisz");HeapFree(GetProcessHeap(),0,out);
 for(int i=0;i<3;i++){lstrcpyW(path,root);lstrcatW(path,L"\\");lstrcatW(path,names[i]);check(DeleteFileW(path),"remove only created WCS fixture");}
}
static void profiles(void){
 HMODULE m=LoadLibraryW(L"mscms.dll");check(m!=0,"load source-built mscms");directory_contract(m);
 BOOL (WINAPI *config)(BOOL,PCWSTR,DWORD,DWORD,void*,DWORD*)=(void*)GetProcAddress(m,"InternalGetDeviceConfig");
 DWORD size=123,value=0xaabbccdd;SetLastError(0);check(config&&!config(0,L"9E absent device",0,0,&value,&size)&&GetLastError()==2&&size==123&&value==0xaabbccdd,"InternalGetDeviceConfig absent setting leaves buffers unchanged");
 BOOL (WINAPI *getsize)(DWORD,PCWSTR,DWORD,DWORD,DWORD,DWORD*)=(void*)GetProcAddress(m,"WcsGetDefaultColorProfileSize");
 size=0x5555;SetLastError(0);check(getsize&&!getsize(0,L"9E absent device",0,0,0,&size)&&GetLastError()==2&&size==0x5555,"unassociated device has no default sRGB substitute");
 SetLastError(0);check(!getsize(0,0,0,0,0,&size)&&GetLastError()==87,"rendering-intent default requires a device");
 BOOL (WINAPI *enumerate)(PCWSTR,ENUMTYPE*,BYTE*,DWORD*,DWORD*)=(void*)GetProcAddress(m,"EnumColorProfilesW");ENUMTYPE e={.size=sizeof(e),.version=0x300,.fields=1,.device=L"9E absent device"};DWORD count=99;size=0;SetLastError(0);
 check(enumerate&&enumerate(0,&e,0,&size,&count)&&count==0&&size==2&&GetLastError()==2,"unassociated device enumeration empty even without buffer");
 BOOL (WINAPI *standard)(PCWSTR,DWORD,PWSTR,DWORD*)=(void*)GetProcAddress(m,"GetStandardColorSpaceProfileW");WCHAR path[MAX_PATH];size=sizeof(path);check(standard&&standard(0,0x73524742,path,&size),"standard sRGB profile remains independently available");
 HANDLE (WINAPI *open)(PROFILE*,DWORD,DWORD,DWORD)=(void*)GetProcAddress(m,"OpenColorProfileW");BOOL (WINAPI *close)(HANDLE)=(void*)GetProcAddress(m,"CloseColorProfile");HANDLE (WINAPI *transform)(LOGCOLORSPACEW*,HANDLE,HANDLE,DWORD)=(void*)GetProcAddress(m,"CreateColorTransformW");BOOL (WINAPI *del)(HANDLE)=(void*)GetProcAddress(m,"DeleteColorTransform");BOOL (WINAPI *translate)(HANDLE,void*,DWORD,DWORD,void*,DWORD)=(void*)GetProcAddress(m,"TranslateColors");
 PROFILE desc={1,path,(lstrlenW(path)+1)*2};HANDLE profile=open?open(&desc,1,FILE_SHARE_READ,OPEN_EXISTING):0;check(profile!=0,"open real independent standard profile data");
 LOGCOLORSPACEW lcs={.lcsSignature=0x50534f43,.lcsVersion=0x400,.lcsSize=sizeof(lcs),.lcsCSType=0x73524742,.lcsIntent=4};
 check(transform&&!transform(&lcs,0,0,0),"color transform requires destination profile");lcs.lcsSignature=0;check(!transform(&lcs,profile,0,0),"color transform requires signed logical space");lcs.lcsSignature=0x50534f43;lcs.lcsCSType=0;check(!transform(&lcs,profile,0,0),"calibrated color-space boundary rejected");lcs.lcsCSType=0x73524742;
 HANDLE tr=profile?transform(&lcs,profile,0,0):0;check(tr!=0,"create real sRGB-to-sRGB transform");
 /* icm.h COLOR includes the DWORD/pointer reserved member: 16 bytes on x64. */
 typedef union { WORD rgb[4]; struct { DWORD reserved1;void *reserved2; } reserved; } COLOR;
 COLOR colors[3]={{{0,0,0,0}},{{65535,65535,65535,0}},{{32768,12345,54321,0}}},out[3]={0};
 BOOL ok=tr&&translate(tr,colors,3,2,out,2);for(int i=0;i<3;i++)for(int c=0;c<3;c++){int d=(int)out[i].rgb[c]-colors[i].rgb[c];ok&=d>=-64&&d<=64;}check(ok,"identity profile transform preserves black, white and independent RGB sample");if(tr)check(del(tr),"release actual color transform");if(profile)check(close(profile),"release actual profile");FreeLibrary(m);
}
void mainCRTStartup(void){objects();profiles();check(!failures,"BATCH9E COLOR CONTRACT REGRESSION PASS");ExitProcess(failures?1:0);}
