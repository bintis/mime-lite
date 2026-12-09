#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
static int failures,hits;
static HANDLE context_a,context_b,ready;
static HWND wa,wb,wt;
static DWORD worker_id;
static void check(BOOL ok,const char *s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
static BOOL current(HANDLE want){HANDLE h=0;BOOL ok=GetCurrentActCtx(&h)&&h==want;if(h)ReleaseActCtx(h);return ok;}
static LRESULT CALLBACK proc(HWND w,UINT m,WPARAM a,LPARAM b){
 if(m==WM_NCCREATE){CREATESTRUCTW *cs=(void*)b;SetWindowLongPtrW(w,GWLP_USERDATA,(LONG_PTR)cs->lpCreateParams);check(current((HANDLE)cs->lpCreateParams),"creation procedure retains active creator context");}
 if(m>=WM_APP&&m<=WM_APP+4){HANDLE expect=(HANDLE)GetWindowLongPtrW(w,GWLP_USERDATA);check(current(expect),"window procedure activates stored context");hits++;
  if(m==WM_APP+1){SendMessageW(wb,WM_APP,0,0);check(current(expect),"nested other-window send restores outer context");}
  if(m==WM_APP+2)RaiseException(0xE0900001,0,0,0);
  if(m==WM_APP+3)DestroyWindow(w);
  return 91;
 }
 if(m==WM_NCDESTROY)check(current((HANDLE)GetWindowLongPtrW(w,GWLP_USERDATA)),"destroy procedure sees retained context until return");
 return DefWindowProcW(w,m,a,b);
}
static HANDLE make_context(const WCHAR *name){WCHAR path[1024];GetTempPathW(1024,path);lstrcatW(path,name);const char xml[]="<?xml version='1.0' encoding='UTF-8'?><assembly xmlns='urn:schemas-microsoft-com:asm.v1' manifestVersion='1.0'><assemblyIdentity type='win32' name='Batch9E.Context' version='1.0.0.0'/></assembly>";HANDLE f=CreateFileW(path,GENERIC_WRITE,0,0,CREATE_ALWAYS,0,0);DWORD n;WriteFile(f,xml,sizeof(xml)-1,&n,0);CloseHandle(f);ACTCTXW a={.cbSize=sizeof(a),.lpSource=path};HANDLE h=CreateActCtxW(&a);char dbg[160];wsprintfA(dbg,"actctx handle/error %p %lu\r\n",h,GetLastError());WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),dbg,lstrlenA(dbg),0,0);return h;}
static HWND window(HANDLE c){ULONG_PTR cookie=0;ActivateActCtx(c,&cookie);HWND w=CreateWindowExW(0,L"9EContext",L"context",WS_OVERLAPPED,0,0,100,100,0,0,GetModuleHandleW(0),c);DeactivateActCtx(0,cookie);return w;}
static DWORD WINAPI worker(void *unused){worker_id=GetCurrentThreadId();wt=window(context_a);SetEvent(ready);MSG m;while(GetMessageW(&m,0,0,0)>0)DispatchMessageW(&m);DestroyWindow(wt);return 0;}
void mainCRTStartup(void){
 WNDCLASSW wc={.lpfnWndProc=proc,.lpszClassName=L"9EContext",.hInstance=GetModuleHandleW(0)};RegisterClassW(&wc);context_a=make_context(L"9e-context-a.manifest");context_b=make_context(L"9e-context-b.manifest");check(context_a!=INVALID_HANDLE_VALUE&&context_b!=INVALID_HANDLE_VALUE&&context_a!=context_b,"create two distinct activation contexts");
 if(context_a==INVALID_HANDLE_VALUE||context_b==INVALID_HANDLE_VALUE)ExitProcess(2);
 HWND wn=CreateWindowExW(0,L"9EContext",L"default",WS_OVERLAPPED,0,0,100,100,0,0,GetModuleHandleW(0),0);wa=window(context_a);wb=window(context_b);check(wa&&wb,"windows created under different contexts");ULONG_PTR cookie;ActivateActCtx(context_b,&cookie);
 check(SendMessageW(wn,WM_APP,0,0)==91&&current(context_b),"null-context window clears active sender context and restores it");DestroyWindow(wn);
 check(SendMessageW(wa,WM_APP+1,0,0)==91&&current(context_b),"direct nested SendMessage restores sender context");PostMessageW(wa,WM_APP,0,0);MSG m;check(PeekMessageW(&m,wa,WM_APP,WM_APP,PM_REMOVE)&&DispatchMessageW(&m)==91&&current(context_b),"posted DispatchMessage uses window context and restores caller");
 BOOL caught=FALSE;__try {SendMessageW(wa,WM_APP+2,0,0);}__except(1){caught=TRUE;}check(caught&&current(context_b),"exception unwinding restores activation frame");
 ready=CreateEventW(0,TRUE,FALSE,0);HANDLE th=CreateThread(0,0,worker,0,0,0);check(WaitForSingleObject(ready,3000)==0&&SendMessageW(wt,WM_APP,0,0)==91&&current(context_b),"real cross-thread kernel callback activates receiver window context");PostThreadMessageW(worker_id,WM_QUIT,0,0);check(WaitForSingleObject(th,3000)==0,"window-owning thread exits and releases context map");CloseHandle(th);CloseHandle(ready);
 ReleaseActCtx(context_a);check(SendMessageW(wa,WM_APP,0,0)==91,"window retains context after caller releases original reference");check(SendMessageW(wa,WM_APP+3,0,0)==91&&!IsWindow(wa)&&current(context_b),"reentrant destruction keeps call reference until procedure returns");DestroyWindow(wb);DeactivateActCtx(0,cookie);ReleaseActCtx(context_b);
 check(hits>=7,"all direct, posted and cross-thread paths exercised");check(!failures,"BATCH9E CONTEXT CONTRACT REGRESSION PASS");ExitProcess(failures?1:0);
}
