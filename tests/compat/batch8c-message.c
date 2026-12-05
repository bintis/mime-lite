#include <mime/win32/winbase.h>
#include <mime/ntrtl.h>
#include <mime/win32/winuser.h>
#include <mime/win32/wingdi.h>
static unsigned failures;static HANDLE ready,done;
static void print(const char *s){DWORD w;WriteFile(GetStdHandle((DWORD)-11),s,lstrlenA(s),&w,0);}
static void check(BOOL ok,const char *s){print(ok?"PASS ":"FAIL ");print(s);print("\r\n");failures+=!ok;}
static DWORD WINAPI timers(void *unused){for(unsigned i=1;i<=512;i++)SetTimer(0,i,60000,0);SetEvent(ready);WaitForSingleObject(done,10000);for(unsigned i=1;i<=512;i++)KillTimer(0,i);(void)unused;return 0;}
static void bench(const char *label){LARGE_INTEGER a,b,f;MSG m;QueryPerformanceFrequency(&f);QueryPerformanceCounter(&a);for(unsigned i=0;i<30000;i++)PeekMessageW(&m,0,0,0,PM_NOREMOVE);QueryPerformanceCounter(&b);char text[160];_snprintf(text,sizeof(text),"METRIC %s %llu us / 30000 peeks\r\n",label,(unsigned long long)((b.QuadPart-a.QuadPart)*1000000/f.QuadPart));print(text);}
void mainCRTStartup(void){
 MSG m={0},again={0};ready=CreateEventW(0,TRUE,FALSE,0);done=CreateEventW(0,TRUE,FALSE,0);HANDLE thread=CreateThread(0,0,timers,0,0,0);check(WaitForSingleObject(ready,5000)==WAIT_OBJECT_0,"other-thread timer population");
 bench("other-thread-timers");UINT_PTR id=SetTimer(0,101,60000,0);check(id!=0,"long timer");bench("long-timer-cache");
 SetTimer(0,id,10,0);Sleep(25);check(!PeekMessageW(&m,0,WM_APP,WM_APP,PM_NOREMOVE),"filter excludes due timer");
 check(PeekMessageW(&m,0,WM_TIMER,WM_TIMER,PM_NOREMOVE)&&m.wParam==id,"replacement invalidates due cache");
 check(PeekMessageW(&again,0,WM_TIMER,WM_TIMER,PM_NOREMOVE)&&again.wParam==id,"non-removal retains due timer");
 check(PeekMessageW(&m,0,WM_TIMER,WM_TIMER,PM_REMOVE)&&m.wParam==id,"remove due timer");KillTimer(0,id);Sleep(15);
 check(!PeekMessageW(&m,0,WM_TIMER,WM_TIMER,PM_REMOVE),"cancel invalidates cache");
 HWND windows[64];for(unsigned i=0;i<64;i++){windows[i]=CreateWindowExW(0,L"STATIC",L"b8",WS_POPUP|WS_VISIBLE,10+(i%8)*12,10+(i/8)*12,8,8,0,0,GetModuleHandleW(0),0);UpdateWindow(windows[i]);ValidateRect(windows[i],0);}
 for(unsigned i=0;i<100;i++){while(PeekMessageW(&m,0,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}}
 bench("clean-window-queue");
 for(unsigned i=0;i<64;i++){
  HDC dc=GetDC(windows[i]);SetPixel(dc,2,2,RGB(255,0,0));PeekMessageW(&m,0,0,0,PM_NOREMOVE);check(GetPixel(dc,2,2)==RGB(255,0,0),"small dirty region retained");
  ShowWindow(windows[i],SW_HIDE);SetPixel(dc,2,2,RGB(0,255,0));PeekMessageW(&m,0,0,0,PM_NOREMOVE);ShowWindow(windows[i],SW_SHOWNOACTIVATE);
  SetWindowPos(windows[i],0,0,0,10,10,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);SetPixel(dc,2,2,RGB(0,0,255));PeekMessageW(&m,0,0,0,PM_NOREMOVE);check(GetPixel(dc,2,2)==RGB(0,0,255),"retained DC after resize");
  SetTimer(windows[i],123,10,0);DestroyWindow(windows[i]);ReleaseDC(windows[i],dc);
 }
 Sleep(20);check(!PeekMessageW(&m,0,WM_TIMER,WM_TIMER,PM_REMOVE),"window destruction cancels timers");SetEvent(done);check(WaitForSingleObject(thread,5000)==WAIT_OBJECT_0,"timer thread teardown");bench("post-teardown");
 CloseHandle(thread);CloseHandle(ready);CloseHandle(done);check(!failures,"REGRESSION PASS");ExitProcess(!!failures);
}
