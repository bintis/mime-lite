#include <mime/ntuser.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
static unsigned failures;
static void check(BOOL ok,const char *s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
void mainCRTStartup(void){
 HKEY key;check(RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"SYSTEM\\CurrentControlSet\\Control\\Keyboard Layouts",0,KEY_READ,&key)==0,"open real keyboard layout catalog");
 HKL layouts[512]={0};unsigned loaded=0;WCHAR name[128];
 for(DWORD i=0;i<512;i++){DWORD chars=128;LONG e=RegEnumKeyExW(key,i,name,&chars,0,0,0,0);if(e==ERROR_NO_MORE_ITEMS)break;if(e){check(FALSE,"enumerate keyboard layout catalog");break;}
  HKL h=LoadKeyboardLayoutW(name,0);char text[200];wsprintfA(text,"layout %ls handle=%08x error=%u\r\n",name,(UINT)(ULONG_PTR)h,GetLastError());WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),text,lstrlenA(text),0,0);
  check(h!=0,"registered layout source-built DLL loads and tables are captured");if(h)layouts[loaded++]=h;
 }
 RegCloseKey(key);check(loaded>=218,"all 218 registered keyboard layouts loaded");
 HKL list[514];for(int i=0;i<514;i++)list[i]=(HKL)(ULONG_PTR)0x12345678;int total=GetKeyboardLayoutList(0,0),given=GetKeyboardLayoutList(512,list);
 check(total>=218&&given==total&&list[given]==(HKL)(ULONG_PTR)0x12345678,"layout enumeration beyond 64 entries with exact count and guard");
 BOOL present=TRUE;for(unsigned i=0;i<loaded;i++){BOOL found=FALSE;for(int j=0;j<given;j++)found|=list[j]==layouts[i];present&=found;}check(present,"enumeration contains every loaded HKL by identity");
 for(unsigned i=0;i<loaded;i++)UnloadKeyboardLayout(layouts[i]);check(!failures,"BATCH9E LAYOUT CATALOG REGRESSION PASS");ExitProcess(failures?1:0);
}
