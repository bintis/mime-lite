#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
DECLSPEC_IMPORT UINT_PTR WINAPI SetCoalescableTimer(HWND,UINT_PTR,UINT,TIMERPROC,ULONG);
static HANDLE ready, fired, stopped;
static HWND window;
static DWORD owner_id, callback_id;
static LONG calls, failures;
static void check(BOOL ok,const char *s){HANDLE h=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(h,ok?"PASS ":"FAIL ",5,0,0);WriteFile(h,s,lstrlenA(s),0,0);WriteFile(h,"\r\n",2,0,0);failures+=!ok;}
static void CALLBACK callback(HWND h,UINT msg,UINT_PTR id,DWORD tick){callback_id=GetCurrentThreadId();InterlockedIncrement(&calls);KillTimer(h,id);SetEvent(fired);}
static LRESULT CALLBACK proc(HWND h,UINT msg,WPARAM wp,LPARAM lp){if(msg==WM_TIMER){callback_id=GetCurrentThreadId();InterlockedIncrement(&calls);KillTimer(h,wp);SetEvent(fired);return 0;}if(msg==WM_APP){DestroyWindow(h);PostQuitMessage(0);return 0;}return DefWindowProcW(h,msg,wp,lp);}
static DWORD WINAPI owner(void *unused){owner_id=GetCurrentThreadId();WNDCLASSW wc={.lpfnWndProc=proc,.lpszClassName=L"Batch9OtherThreadTimer",.hInstance=GetModuleHandleW(0)};RegisterClassW(&wc);window=CreateWindowExW(0,wc.lpszClassName,L"",0,0,0,1,1,HWND_MESSAGE,0,wc.hInstance,0);SetEvent(ready);MSG msg;while(GetMessageW(&msg,0,0,0)>0)DispatchMessageW(&msg);SetEvent(stopped);return 0;}
static void CALLBACK throwing(HWND h,UINT msg,UINT_PTR id,DWORD tick){RaiseException(0xe042090d,0,0,0);}
static DWORD WINAPI setter(void *unused){return SetCoalescableTimer(window,8,100,callback,0xfff)==8?0:1;}
void mainCRTStartup(void){
 WCHAR *cmd=GetCommandLineW(),*foreign=wcsstr(cmd,L" foreign=");
 if(foreign){ULONG_PTR value=0;for(WCHAR *p=foreign+9;*p;p++){unsigned d=*p>=L'0'&&*p<=L'9'?*p-L'0':*p>=L'a'&&*p<=L'f'?*p-L'a'+10:16;if(d>15)break;value=value*16+d;}HWND other=(HWND)value;SetLastError(0);BOOL a=!SetCoalescableTimer(other,8,10,callback,0xfff)&&GetLastError()==ERROR_ACCESS_DENIED;SetLastError(0);BOOL b=!KillTimer(other,8)&&GetLastError()==ERROR_ACCESS_DENIED;ExitProcess(a&&b?0:2);}
 BOOL suppress=FALSE;DWORD needed=0;
 check(GetUserObjectInformationW(GetCurrentProcess(),7,&suppress,sizeof(suppress),&needed)&&suppress&&needed==sizeof(suppress),"process timer exception policy defaults to suppression");
 UINT_PTR throw_id=SetTimer(0,0,60000,throwing);MSG throwing_message={.message=WM_TIMER,.wParam=throw_id,.lParam=(LPARAM)throwing};BOOL caught=FALSE;
 __try{DispatchMessageW(&throwing_message);}__except(1){caught=TRUE;}
 check(!caught,"default DispatchMessage consumes a TimerProc exception");
 suppress=FALSE;check(SetUserObjectInformationW(GetCurrentProcess(),7,&suppress,sizeof(suppress)),"GetCurrentProcess handle can disable TimerProc suppression");
 suppress=TRUE;check(GetUserObjectInformationW(GetCurrentProcess(),7,&suppress,sizeof(suppress),&needed)&&!suppress,"timer exception policy round-trips per process");
 caught=FALSE;__try{DispatchMessageW(&throwing_message);}__except(1){caught=TRUE;}
 check(caught,"disabled suppression propagates the TimerProc exception to caller");KillTimer(0,throw_id);
 SetLastError(0);check(!SetUserObjectInformationW(GetCurrentProcess(),7,&suppress,1)&&GetLastError()==ERROR_INSUFFICIENT_BUFFER,"short exception-policy input rejected");
 SetLastError(0);check(!SetUserObjectInformationW(GetCurrentProcess(),7,0,sizeof(BOOL))&&GetLastError()==ERROR_NOACCESS,"inaccessible exception-policy input rejected");
 SetLastError(0);check(!SetUserObjectInformationW(GetProcessWindowStation(),7,&suppress,sizeof(suppress))&&GetLastError()==ERROR_INVALID_HANDLE,"station handle is not accepted as a process policy handle");
 suppress=TRUE;check(SetUserObjectInformationW(GetCurrentProcess(),7,&suppress,sizeof(suppress)),"restore process timer exception policy");
 ready=CreateEventW(0,TRUE,FALSE,0);fired=CreateEventW(0,TRUE,FALSE,0);stopped=CreateEventW(0,TRUE,FALSE,0);HANDLE thread=CreateThread(0,0,owner,0,0,0);check(thread&&WaitForSingleObject(ready,3000)==WAIT_OBJECT_0&&window,"owner thread creates a message-only window");if(!window)goto done;
 check(SetCoalescableTimer(window,8,60000,0,0xfff)==8,"same-process foreign-thread coalescable timer is accepted");
 WCHAR path[MAX_PATH],line[MAX_PATH+80];GetModuleFileNameW(0,path,MAX_PATH);_snwprintf(line,RTL_NUMBER_OF(line),L"\"%ls\" foreign=%llx",path,(unsigned long long)(ULONG_PTR)window);STARTUPINFOW si={.cb=sizeof(si)};PROCESS_INFORMATION pi={};BOOL child=CreateProcessW(path,line,0,0,FALSE,0,0,0,&si,&pi);DWORD rc=99;BOOL finished=child&&WaitForSingleObject(pi.hProcess,5000)==WAIT_OBJECT_0;if(finished)GetExitCodeProcess(pi.hProcess,&rc);check(finished&&rc==0,"different process cannot set or kill the window timer");if(child){CloseHandle(pi.hThread);CloseHandle(pi.hProcess);}
 check(KillTimer(window,8),"foreign process did not remove the original timer");
 check(SetTimer(window,8,60000,callback)==8,"prepare long timer to replace from short-lived setter");
 HANDLE setting=CreateThread(0,0,setter,0,0,0);DWORD status=99;BOOL ended=setting&&WaitForSingleObject(setting,3000)==WAIT_OBJECT_0;if(ended)GetExitCodeThread(setting,&status);check(ended&&status==0,"short-lived setter replaces timer without taking queue ownership");if(setting)CloseHandle(setting);
 check(WaitForSingleObject(fired,3000)==WAIT_OBJECT_0&&calls==1&&callback_id==owner_id,"callback fires on window owner after setter exits");
 ResetEvent(fired);calls=0;callback_id=0;check(SetTimer(window,9,20,0)==9&&WaitForSingleObject(fired,3000)==WAIT_OBJECT_0&&calls==1&&callback_id==owner_id,"WM_TIMER without callback also reaches the owner queue");
 MSG msg;check(!PeekMessageW(&msg,0,WM_TIMER,WM_TIMER,PM_REMOVE),"setter queue receives no foreign-window timer");
 check(SetTimer(window,10,60000,callback)==10&&KillTimer(window,10),"another thread can cancel a same-process window timer");
 PostMessageW(window,WM_APP,0,0);check(WaitForSingleObject(stopped,3000)==WAIT_OBJECT_0,"owner exits and destroys its window");SetLastError(0);check(!SetTimer(window,11,10,0)&&GetLastError()==ERROR_INVALID_WINDOW_HANDLE,"destroyed window rejects timer creation");
 done:if(thread){WaitForSingleObject(thread,3000);CloseHandle(thread);}CloseHandle(ready);CloseHandle(fired);CloseHandle(stopped);check(!failures,"BATCH9D CROSS THREAD TIMER REGRESSION PASS");ExitProcess(failures?1:0);
}
