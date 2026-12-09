#include <mime/ntuser.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
static unsigned failures;
static HANDLE active, abandoned, foreign;
static BOOL entered, rejected, foreign_rejected;
static void check(BOOL ok,const char *s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
static LRESULT CALLBACK proc(HWND h,UINT m,WPARAM w,LPARAM l){if(m==WM_WINDOWPOSCHANGING && active && !entered){entered=TRUE;SetLastError(0);rejected=!NtUserEndDeferWindowPosEx(active,FALSE)&&GetLastError()==1405;}return DefWindowProcW(h,m,w,l);}
static DWORD WINAPI worker(void *p){if(foreign){SetLastError(0);foreign_rejected=!NtUserEndDeferWindowPosEx(foreign,FALSE)&&GetLastError()==1405;}abandoned=NtUserBeginDeferWindowPos(0);return 0;}
void mainCRTStartup(void){
 WNDCLASSW wc={.lpfnWndProc=proc,.lpszClassName=L"9eNativeDefer",.hInstance=GetModuleHandleW(0)};RegisterClassW(&wc);
 HWND w=CreateWindowExW(0,wc.lpszClassName,L"native",WS_POPUP,20,30,80,90,0,0,wc.hInstance,0);
 check(w!=0,"create native contract window");SetLastError(0);check(!NtUserBeginDeferWindowPos(-1)&&GetLastError()==8,"native negative capacity reports insufficient memory");
 SetLastError(0);check(!NtUserBeginDeferWindowPos(0x7fffffff)&&GetLastError()==8,"native capacity bounded without allocation overflow");
 check(!NtUserEndDeferWindowPosEx((HANDLE)1,FALSE),"native forged handle rejected");
 HANDLE d=NtUserBeginDeferWindowPos(1);check(d!=0,"native begin export and ABI");
 for(int i=0;i<12;i++)check(NtUserDeferWindowPosAndBand(d,w,HWND_TOP,40+i,50+i,100+i,110+i,SWP_NOACTIVATE,0,0)==d,"native growth and ten argument ABI");
 RECT r;GetWindowRect(w,&r);check(r.left==20&&r.top==30,"native queues without moving");active=d;check(NtUserEndDeferWindowPosEx(d,FALSE),"native end applies positions");active=0;
 GetWindowRect(w,&r);check(r.left==51&&r.top==61&&r.right-r.left==111&&r.bottom-r.top==121,"native final duplicate wins");check(entered&&rejected,"native removes handle before reentrant callback");check(!NtUserEndDeferWindowPosEx(d,FALSE),"native stale handle cannot be ended twice");
 d=NtUserBeginDeferWindowPos(0);SetLastError(0);check(!NtUserDeferWindowPosAndBand(d,w,0,0,0,1,1,0x80000000,0,0)&&GetLastError()==1004,"native invalid flags rejected");check(NtUserEndDeferWindowPosEx(d,TRUE),"invalid flags preserve batch and async empty end succeeds");
 d=NtUserBeginDeferWindowPos(1);SetLastError(0);check(!NtUserDeferWindowPosAndBand(d,w,0,0,0,1,1,0,0,1)&&GetLastError()==5,"native band change refuses non-shell caller");check(!NtUserEndDeferWindowPosEx(d,FALSE),"denied band operation disposes native batch");
 d=NtUserBeginDeferWindowPos(1);SetLastError(0);check(!NtUserDeferWindowPosAndBand(d,(HWND)0x12345,0,0,0,1,1,0,0,0)&&GetLastError()==1400,"native invalid target HWND");check(NtUserEndDeferWindowPosEx(d,FALSE),"invalid target leaves native batch available");
 d=NtUserBeginDeferWindowPos(1);check(NtUserDeferWindowPosAndBand(d,w,HWND_TOP,-50000,50000,-4,-8,SWP_NOACTIVATE,0,0)==d && NtUserEndDeferWindowPosEx(d,FALSE),"native signed coordinates and negative extent ABI");GetWindowRect(w,&r);check(r.left==-32768&&r.top==32767&&r.right==r.left&&r.bottom==r.top,"native clamps coordinates and extents");
 foreign=NtUserBeginDeferWindowPos(1);HANDLE thread=CreateThread(0,0,worker,0,0,0);check(thread&&WaitForSingleObject(thread,3000)==WAIT_OBJECT_0,"worker completes normally");if(thread)CloseHandle(thread);
 check(foreign_rejected&&NtUserEndDeferWindowPosEx(foreign,FALSE),"foreign thread cannot consume owner batch");check(abandoned&&!NtUserEndDeferWindowPosEx(abandoned,FALSE),"kernel thread teardown removes abandoned native batch");
 HDWP public=BeginDeferWindowPos(1);public=DeferWindowPos(public,w,HWND_TOP,50,60,120,90,SWP_NOACTIVATE);check(public&&EndDeferWindowPos(public),"public defer preserves existing adapter");GetWindowRect(w,&r);check(r.left==50&&r.top==60&&r.right-r.left==120&&r.bottom-r.top==90,"public and native single-position geometry agree");
 DestroyWindow(w);check(!failures,"BATCH9E NATIVE DEFER CONTRACT REGRESSION PASS");ExitProcess(failures?1:0);
}
