#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/winnls.h>
static unsigned failures,wcalls,acalls,chars;
static WNDPROC previous;
static const WCHAR wide[]=L"A\x3042" L"B";
static const char narrow[]={'A',(char)0x82,(char)0xa0,'B',0};
static void check(BOOL ok,const char *s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
static LRESULT CALLBACK wp(HWND w,UINT m,WPARAM a,LPARAM b){if(m==WM_SETTEXT){wcalls++;return b&&!lstrcmpW((PCWSTR)b,wide)?71:0;}if(m==WM_CHAR){chars=a;return 73;}return DefWindowProcW(w,m,a,b);}
static LRESULT CALLBACK ap(HWND w,UINT m,WPARAM a,LPARAM b){if(m==WM_SETTEXT){acalls++;return b&&!lstrcmpA((PCSTR)b,narrow)?81:0;}if(m==WM_CHAR){chars=(chars<<8)|(a&255);return 83;}return DefWindowProcA(w,m,a,b);}
static LRESULT CALLBACK suba(HWND w,UINT m,WPARAM a,LPARAM b){return CallWindowProcA(previous,w,m,a,b);}
static DWORD WINAPI on_thread(void *p){WNDPROC proc=(WNDPROC)p;return CallWindowProcA(proc,0,WM_SETTEXT,0,(LPARAM)narrow)==71?0:1;}
void mainCRTStartup(void){
 check(GetACP()==932,"callproc contract uses isolated CP932");HINSTANCE instance=GetModuleHandleW(0);
 WNDCLASSW wc={.lpfnWndProc=wp,.hInstance=instance,.lpszClassName=L"9eCPDW"};RegisterClassW(&wc);
 WNDCLASSA ac={.lpfnWndProc=ap,.hInstance=instance,.lpszClassName="9eCPDA"};RegisterClassA(&ac);
 HWND w=CreateWindowExW(0,wc.lpszClassName,L"",WS_POPUP,0,0,80,80,0,0,instance,0),a=CreateWindowExA(0,ac.lpszClassName,"",WS_POPUP,0,0,80,80,0,0,instance,0);
 WNDPROC wh=(WNDPROC)GetWindowLongPtrA(w,GWLP_WNDPROC),ah=(WNDPROC)GetWindowLongPtrW(a,GWLP_WNDPROC);
 check(wh&&wh!=wp&&ah&&ah!=ap,"opposite-encoding window procedure queries return opaque call data");
 check(wh==(WNDPROC)GetWindowLongPtrA(w,GWLP_WNDPROC)&&ah==(WNDPROC)GetWindowLongPtrW(a,GWLP_WNDPROC),"call data stable while class lives");
 check((WNDPROC)GetWindowLongPtrW(w,GWLP_WNDPROC)==wp&&(WNDPROC)GetWindowLongPtrA(a,GWLP_WNDPROC)==ap,"same-encoding query returns original procedure");
 check(CallWindowProcA(wh,w,WM_SETTEXT,0,(LPARAM)narrow)==71,"A call of saved Unicode procedure converts DBCS string");
 check(CallWindowProcW(ah,a,WM_SETTEXT,0,(LPARAM)wide)==81,"W call of saved ANSI procedure converts DBCS string");
 chars=0;check(CallWindowProcA(wh,w,WM_CHAR,0x82a0,0)==73&&chars==0x3042,"call-data ANSI character converts to Unicode");chars=0;check(CallWindowProcW(ah,a,WM_CHAR,0x3042,0)==83&&chars==0x82a0,"call-data Unicode character splits into ANSI bytes");
 previous=(WNDPROC)SetWindowLongPtrA(w,GWLP_WNDPROC,(LONG_PTR)suba);check(previous==wh&&!IsWindowUnicode(w),"ANSI subclass receives typed old Unicode procedure");
 check(SendMessageW(w,WM_SETTEXT,0,(LPARAM)wide)==71,"reentrant ANSI subclass chains through saved Unicode call data");
 SetWindowLongPtrA(w,GWLP_WNDPROC,(LONG_PTR)previous);check(IsWindowUnicode(w)&&(WNDPROC)GetWindowLongPtrW(w,GWLP_WNDPROC)==wp,"restoring saved handle restores original procedure encoding");
 WNDCLASSEXA info={.cbSize=sizeof(info)};check(GetClassInfoExA(instance,"9eCPDW",&info)&&info.lpfnWndProc!=wp&&CallWindowProcA(info.lpfnWndProc,w,WM_SETTEXT,0,(LPARAM)narrow)==71,"ANSI class query exposes a converting handle");
 info.lpszClassName="9eCPDSuper";check(RegisterClassExA(&info)!=0,"superclass accepts saved Unicode call data");HWND super=CreateWindowExA(0,"9eCPDSuper","",WS_POPUP,0,0,50,50,0,0,instance,0);check(super&&IsWindowUnicode(super)&&SendMessageA(super,WM_SETTEXT,0,(LPARAM)narrow)==71,"superclass resolves original Unicode encoding");DestroyWindow(super);UnregisterClassA("9eCPDSuper",instance);
 HANDLE th=CreateThread(0,0,on_thread,(void*)wh,0,0);DWORD rc=99;check(th&&WaitForSingleObject(th,3000)==0&&GetExitCodeThread(th,&rc)&&!rc,"saved procedure can be called on another thread of same process");if(th)CloseHandle(th);
 DestroyWindow(w);check(CallWindowProcA(wh,0,WM_SETTEXT,0,(LPARAM)narrow)==71,"window destruction retains call data while class survives");
 check(UnregisterClassW(wc.lpszClassName,instance),"class unregister succeeds");SetLastError(0);check(!CallWindowProcA(wh,0,WM_SETTEXT,0,(LPARAM)narrow)&&GetLastError()==6,"class teardown invalidates saved handle without dereference");
 SetLastError(0);check(!CallWindowProcW((WNDPROC)(ULONG_PTR)0xffffeeee,0,WM_CHAR,0,0)&&GetLastError()==6,"forged call-data handle rejected");
 DestroyWindow(a);UnregisterClassA(ac.lpszClassName,instance);check(wcalls&&acalls,"both actual callbacks were reached");check(!failures,"BATCH9E CALLPROC CONTRACT REGRESSION PASS");ExitProcess(failures?1:0);
}
