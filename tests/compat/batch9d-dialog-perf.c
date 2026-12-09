#include <mime/win32/winuser.h>
#include <mime/win32/commdlg.h>
#include <mime/win32/objbase.h>
static unsigned visited;
static UINT_PTR CALLBACK hook(HWND h,UINT m,WPARAM w,LPARAM l){if(m==WM_NOTIFY&&((NMHDR*)l)->code==CDN_INITDONE){HWND p=GetParent(h);RedrawWindow(p,0,0,RDW_INVALIDATE|RDW_ALLCHILDREN|RDW_UPDATENOW);visited++;PostMessageW(p,WM_COMMAND,IDCANCEL,0);}return 0;}
static void metric(const char*name,LONGLONG ticks,LONGLONG frequency){char b[120],digits[24];unsigned n=0,k=0;const char*p="METRIC ";while(*p)b[n++]=*p++;while(*name)b[n++]=*name++;b[n++]=' ';ULONGLONG us=ticks*1000000/frequency;do{digits[k++]='0'+us%10;us/=10;}while(us);while(k)b[n++]=digits[--k];p=" us\r\n";while(*p)b[n++]=*p++;WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),b,n,0,0);}
void mainCRTStartup(void){CoInitializeEx(0,COINIT_APARTMENTTHREADED);WCHAR dir[MAX_PATH],name[MAX_PATH];GetTempPathW(MAX_PATH,dir);lstrcatW(dir,L"MimeBatch9DialogPerf");CreateDirectoryW(dir,0);LARGE_INTEGER a,b,f;QueryPerformanceFrequency(&f);DWORD before=0,after=0;
 for(unsigned i=0;i<25;i++){name[0]=0;OPENFILENAMEW ofn={.lStructSize=sizeof(ofn),.lpstrFile=name,.nMaxFile=MAX_PATH,.lpstrInitialDir=dir,.Flags=OFN_EXPLORER|OFN_ENABLEHOOK|OFN_NOCHANGEDIR,.lpfnHook=hook};if(i==5)GetProcessHandleCount(GetCurrentProcess(),&before);QueryPerformanceCounter(&a);BOOL ok=GetOpenFileNameW(&ofn);QueryPerformanceCounter(&b);if(ok||CommDlgExtendedError())ExitProcess(1);metric(i<5?"dialog-first":"dialog-steady",b.QuadPart-a.QuadPart,f.QuadPart);}
 GetProcessHandleCount(GetCurrentProcess(),&after);if(visited!=25||after>before+2)ExitProcess(2);RemoveDirectoryW(dir);CoUninitialize();const char*t="BATCH9D DIALOG PERF REGRESSION PASS\r\n";WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),t,lstrlenA(t),0,0);ExitProcess(0);}
