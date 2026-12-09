/* Desktop integration fixture, run alone with a real SNI watcher (not part of the headless suite).
 * Send ContextMenu(240,120) to this item's SNI object; after the local popup cancels itself,
 * call AboutToShow(0), GetLayout(0,-1,[]) and Event(1,"clicked",variant(0),0) on /MenuBar.
 * The first Menu property should be /NO_DBUSMENU, the second /MenuBar. */
#include <mime/win32/shellapi.h>
#define CALLBACK_MSG (WM_APP + 9)
static UINT calls;
static void say(const char *s) { DWORD written; WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, lstrlenA(s), &written, nullptr); }
static void check(BOOL ok, const char *why) { if (!ok) { say(why); ExitProcess(1); } }
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_TIMER && w == 1) { KillTimer(h,1); EndMenu(); return 0; }
    if (m == WM_TIMER && w == 2) { say("FAIL timeout\n"); ExitProcess(2); }
    if (m != CALLBACK_MSG || LOWORD(l) != WM_CONTEXTMENU) return DefWindowProcW(h,m,w,l);
    ++calls;
    NOTIFYICONIDENTIFIER ident = {.cbSize=sizeof(ident), .hWnd=h, .uID=31};
    RECT r; POINT pt;
    check(HIWORD(l)==31 && GetCursorPos(&pt) && Shell_NotifyIconGetRect(&ident,&r)==S_OK,"FAIL callback/rect\n");
    int x=(SHORT)LOWORD(w), y=(SHORT)HIWORD(w);
    check(x >= 239 && x <= 241 && y >= 119 && y <= 121 && (r.left+r.right)/2==x && (r.top+r.bottom)/2==y,"FAIL anchor\n");
    if (calls==1) check(pt.x==x && pt.y==y,"FAIL cursor position\n");
    HMENU menu=CreatePopupMenu(); check(menu && AppendMenuW(menu, MF_STRING, 73, L"Native action"),"FAIL create menu\n");
    if (calls==1) SetTimer(h,1,200,nullptr);
    UINT chosen=TrackPopupMenu(menu,TPM_RETURNCMD,x,y,0,h,nullptr); DestroyMenu(menu);
    if (calls==1) {check(!chosen,"FAIL cancel\n"); say("LOCAL MENU RETURNED\n");}
    else {check(chosen==73,"FAIL host selection\n"); PostQuitMessage(0);}
    return 0;
}
void mainCRTStartup(void)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE);
    WNDCLASSW cls={.lpfnWndProc=proc,.hInstance=GetModuleHandleW(nullptr),.lpszClassName=L"MimeTrayNativeTest"};
    check(RegisterClassW(&cls)!=0,"FAIL class\n");
    HWND h=CreateWindowExW(0,cls.lpszClassName,L"Mime tray test",WS_OVERLAPPEDWINDOW,64,64,160,120,nullptr,nullptr,cls.hInstance,nullptr);
    check(h!=nullptr,"FAIL window\n");
    NOTIFYICONDATAW data={.cbSize=sizeof(data),.hWnd=h,.uID=31,.uFlags=NIF_MESSAGE|NIF_TIP,.uCallbackMessage=CALLBACK_MSG};
    lstrcpyW(data.szTip,L"Mime native tray test"); check(Shell_NotifyIconW(NIM_ADD,&data),"FAIL add\n");
    data.uVersion=NOTIFYICON_VERSION_4; check(Shell_NotifyIconW(NIM_SETVERSION,&data),"FAIL version\n");
    SetTimer(h,2,15000,nullptr); MSG msg; while(GetMessageW(&msg,nullptr,0,0)>0) {TranslateMessage(&msg); DispatchMessageW(&msg);}
    Shell_NotifyIconW(NIM_DELETE,&data); DestroyWindow(h); check(calls==2,"FAIL count\n"); say("REGRESSION PASS tray native menu\n"); ExitProcess(0);
}
