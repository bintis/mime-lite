/* An STA blocked in a context callback must still answer synchronous window messages. */
#include <mime/win32/objbase.h>
#include <mime/win32/winuser.h>
typedef struct DATA { DWORD id,reserved; void *user; } DATA;
typedef HRESULT (WINAPI *FUNCTION)(DATA*);
typedef struct CTX_CALLBACK CTX_CALLBACK;
typedef struct VT {
 HRESULT(WINAPI *QueryInterface)(CTX_CALLBACK*,REFIID,void**);
 ULONG(WINAPI *AddRef)(CTX_CALLBACK*);
 ULONG(WINAPI *Release)(CTX_CALLBACK*);
 HRESULT(WINAPI *ContextCallback)(CTX_CALLBACK*,FUNCTION,DATA*,REFIID,int,IUnknown*);
} VT;
struct CTX_CALLBACK { const VT *lpVtbl; };
DECLSPEC_IMPORT HRESULT WINAPI CoGetObjectContext(REFIID,void**);
DECLSPEC_IMPORT HRESULT WINAPI CoWaitForMultipleHandles(DWORD,DWORD,ULONG,const HANDLE*,DWORD*);
static const IID iid_context={0x1da,0,0,{0xc0,0,0,0,0,0,0,0x46}};
static CTX_CALLBACK *context;
static HWND window;
static HANDLE done;
static LONG messages;
static unsigned failures;
static void out(const char*s){DWORD n=0,w;while(s[n])n++;WriteFile(GetStdHandle((DWORD)-11),s,n,&w,0);}
static void check(BOOL ok,const char*s){out(ok?"PASS ":"FAIL ");out(s);out("\r\n");if(!ok)failures++;}
static LRESULT CALLBACK proc(HWND h,UINT m,WPARAM w,LPARAM l){if(m==WM_WINDOWPOSCHANGING)InterlockedIncrement(&messages);return DefWindowProcW(h,m,w,l);}
static HRESULT WINAPI resize(DATA*d){
    for(int i=0;i<8;i++)if(!SetWindowPos(window,0,i,i,80+i,50+i,SWP_NOZORDER|SWP_NOACTIVATE))return E_FAIL;
    return S_OK;
}
static DWORD WINAPI worker(void*unused){
    HRESULT hr=CoInitializeEx(0,COINIT_APARTMENTTHREADED);
    if(FAILED(hr))return 1;
    WNDCLASSW cls={.lpfnWndProc=proc,.hInstance=GetModuleHandleW(0),.lpszClassName=L"OrpcSentTest"};RegisterClassW(&cls);
    window=CreateWindowExW(0,cls.lpszClassName,L"",WS_OVERLAPPED,0,0,80,50,0,0,cls.hInstance,0);
    if(!window){CoUninitialize();return 2;}
    messages=0;DATA data={};hr=context->lpVtbl->ContextCallback(context,resize,&data,&IID_IUnknown,0,0);
    DestroyWindow(window);CoUninitialize();return FAILED(hr)?3:0;
}
static DWORD WINAPI watchdog(void*unused){if(WaitForSingleObject(done,6000)!=WAIT_OBJECT_0){out("FAIL STA wait deadlocked with SetWindowPos\r\n");ExitProcess(1);}return 0;}
void mainCRTStartup(void){
    check(SUCCEEDED(CoInitializeEx(0,COINIT_APARTMENTTHREADED)),"initialize main STA");
    check(CoGetObjectContext(&iid_context,(void**)&context)==S_OK && context,"capture apartment context");
    done=CreateEventW(0,TRUE,FALSE,0);HANDLE guard=CreateThread(0,0,watchdog,0,0,0);
    HANDLE thread=context?CreateThread(0,0,worker,0,0,0):0;check(thread!=0,"create worker STA");
    if(thread){DWORD index=99,code=99;HRESULT hr=CoWaitForMultipleHandles(0,5000,1,&thread,&index);
        check(hr==S_OK && index==0,"cross apartment callback completes while pumping sent messages");
        GetExitCodeThread(thread,&code);check(code==0 && messages==8,"worker handles all window position messages");CloseHandle(thread);}
    SetEvent(done);WaitForSingleObject(guard,1000);CloseHandle(guard);CloseHandle(done);
    if(context)context->lpVtbl->Release(context);CoUninitialize();
    out(failures?"REGRESSION FAIL\r\n":"REGRESSION PASS\r\n");ExitProcess(!!failures);
}
