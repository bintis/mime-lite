#include <mime/ntuser.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
static unsigned failures,nchars;
static WCHAR chars[32];
static DWORD worker_id;
static HANDLE ready,release_worker;
static HKL worker_layout;
static void check(BOOL ok,const char *s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
static void number(const char *s,ULONG a,ULONG b){char text[200];wsprintfA(text,"%s %08x %08x\r\n",s,a,b);WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),text,lstrlenA(text),0,0);}
static LRESULT CALLBACK proc(HWND w,UINT m,WPARAM a,LPARAM b){if(m==WM_CHAR&&nchars<32){chars[nchars++]=(WCHAR)a;return 0;}return DefWindowProcW(w,m,a,b);}
static void pump(void){MSG m;DWORD end=GetTickCount()+150;while(GetTickCount()<end){while(PeekMessageW(&m,0,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}Sleep(1);}}
static void press(WORD vk,WORD scan,DWORD flags){INPUT in={.type=INPUT_KEYBOARD,.ki={.wVk=vk,.wScan=scan,.dwFlags=flags}};check(SendInput(1,&in,sizeof(in))==1,"inject key through real input queue");pump();}
static void character(HKL h,UINT vk,UINT scan,BYTE mods,WCHAR expected){BYTE state[256]={0};state[VK_SHIFT]=mods&1?128:0;state[VK_CONTROL]=mods&2?128:0;state[VK_MENU]=mods&4?128:0;WCHAR out[8]={0};int n=ToUnicodeEx(vk,scan,state,out,8,4,h);number("layout char/count",out[0],n);check(n==1&&out[0]==expected,"independent known layout character");}
static DWORD WINAPI worker(void *unused){worker_id=GetCurrentThreadId();worker_layout=LoadKeyboardLayoutW(L"0000040c",1);SetEvent(ready);WaitForSingleObject(release_worker,5000);return 0;}
void mainCRTStartup(void){
 WNDCLASSW wc={.lpfnWndProc=proc,.lpszClassName=L"9eLayoutContract",.hInstance=GetModuleHandleW(0)};RegisterClassW(&wc);HWND w=CreateWindowExW(0,wc.lpszClassName,L"layout",WS_OVERLAPPEDWINDOW|WS_VISIBLE,20,20,250,180,0,0,wc.hInstance,0);SetForegroundWindow(w);SetFocus(w);pump();
 HKL original=GetKeyboardLayout(0);BYTE original_state[256];GetKeyboardState(original_state);
 check(NtUserGetKeyboardType(0)==GetKeyboardType(0)&&NtUserGetKeyboardType(2)==12&&!NtUserGetKeyboardType(-1)&&!NtUserGetKeyboardType(99),"native/public keyboard type and invalid-kind ABI agree");
 HKL us=LoadKeyboardLayoutW(L"00000409",1),fr=LoadKeyboardLayoutW(L"0000040c",0),de=LoadKeyboardLayoutW(L"00000407",0),intl=LoadKeyboardLayoutW(L"00020409",0),jp=LoadKeyboardLayoutW(L"00000411",0),kr=LoadKeyboardLayoutW(L"00000412",0);
 check(us&&fr&&de&&intl&&jp&&kr&&fr!=de&&intl!=us,"load distinct US/French/German/US-international/Japanese/Korean files");
 character(us,'Q',0x10,0,L'q');character(fr,'A',0x10,0,L'a');character(de,'Z',0x15,0,L'z');character(de,'Q',0x10,6,L'@');
 check(MapVirtualKeyExW(0x10,MAPVK_VSC_TO_VK_EX,fr)=='A'&&MapVirtualKeyExW(0x15,MAPVK_VSC_TO_VK_EX,de)=='Z',"named layouts remap physical Q/Y keys");
 check(MapVirtualKeyExW(0xe01d,MAPVK_VSC_TO_VK_EX,us)==VK_RCONTROL&&MapVirtualKeyExW(VK_RMENU,MAPVK_VK_TO_VSC_EX,us)==0xe038,"extended scans preserve right control/alt");
 BYTE state[256]={0};WCHAR out[8]={0};check(ToUnicodeEx(VK_OEM_7,0x28,state,out,8,0,intl)==-1&&out[0]==L'\'',"international dead acute key");check(ToUnicodeEx('A',0x1e,state,out,8,0,intl)==1&&out[0]==0xe1,"dead acute composes independent a-acute");
 check(ToUnicodeEx(VK_OEM_7,0x28,state,out,8,4,intl)==-1&&ToUnicodeEx('A',0x1e,state,out,8,0,intl)==1&&out[0]==L'a',"no-state-change translation leaves dead-key state untouched");
 check(!LoadKeyboardLayoutW(L"bogus",0)&&!LoadKeyboardLayoutW(L"deadbeef",0)&&!ActivateKeyboardLayout((HKL)0x12345678,0),"invalid layout names and handles rejected");
 check(!ToUnicodeEx('A',0x801e,state,out,8,0,us)&&!ToUnicodeEx('A',0x1e,state,out,0,0,us)&&!MapVirtualKeyExW('A',99,us),"release, zero buffer and invalid map selector");
 ActivateKeyboardLayout(fr,0);WCHAR name[9];GetKeyboardLayoutNameW(name);check(!lstrcmpW(name,L"0000040C"),"active layout name is full registered ID");
 ready=CreateEventW(0,TRUE,FALSE,0);release_worker=CreateEventW(0,TRUE,FALSE,0);HANDLE thread=CreateThread(0,0,worker,0,0,0);check(thread&&WaitForSingleObject(ready,3000)==0&&GetKeyboardLayout(worker_id)==worker_layout&&GetKeyboardLayout(0)==fr,"each real thread retains its own HKL");ActivateKeyboardLayout(de,0);check(GetKeyboardLayout(worker_id)==fr&&GetKeyboardLayout(0)==de,"changing sender layout leaves other thread layout intact");SetEvent(release_worker);check(WaitForSingleObject(thread,3000)==0,"layout-owning thread exits");CloseHandle(thread);CloseHandle(ready);CloseHandle(release_worker);
 SetForegroundWindow(w);SetFocus(w);nchars=0;press('Z',0,0);press('Z',0,KEYEVENTF_KEYUP);check(nchars==1&&chars[0]==L'z',"SendInput VK goes through receiver German layout to one WM_CHAR");
 nchars=0;press(0,0x15,KEYEVENTF_SCANCODE);press(0,0x15,KEYEVENTF_SCANCODE|KEYEVENTF_KEYUP);check(nchars==1&&chars[0]==L'z',"SendInput scan code follows German mapping");
 nchars=0;press(VK_RMENU,0x38,KEYEVENTF_EXTENDEDKEY);check((GetKeyState(VK_CONTROL)&0x8000)&&(GetKeyState(VK_RMENU)&0x8000),"AltGr presses left Control with right Alt");press('Q',0,0);press('Q',0,KEYEVENTF_KEYUP);press(VK_RMENU,0x38,KEYEVENTF_EXTENDEDKEY|KEYEVENTF_KEYUP);check(nchars==1&&chars[0]==L'@'&&!(GetKeyState(VK_CONTROL)&0x8000)&&!(GetKeyState(VK_RMENU)&0x8000),"AltGr character and modifier release restore state");
 ActivateKeyboardLayout(jp,0);check(GetKeyboardType(0)==4||GetKeyboardType(0)==7,"Japanese layer reports its defined keyboard type");ActivateKeyboardLayout(kr,0);check(GetKeyboardType(0)==8&&NtUserGetKeyboardType(0x7ffffffe)==8,"Korean layout type reaches native and public entry points");
 WCHAR keyname[64];check(GetKeyNameTextW(0x001e0000,keyname,64)>0&&keyname[0],"loaded layout provides key name");
 HKL devanagari=LoadKeyboardLayoutW(L"00000439",0);state[VK_SHIFT]=128;out[0]=out[1]=out[2]=out[3]=0;
 check(devanagari&&ToUnicodeEx('5',6,state,out,8,4,devanagari)==3&&out[0]==0x091c&&out[1]==0x094d&&out[2]==0x091e,"Devanagari INSCRIPT shift-5 yields jnya three-codepoint ligature");
 WCHAR guarded[3]={0x5555,0x5555,0x5555};check(ToUnicodeEx('5',6,state,guarded,1,4,devanagari)==1&&guarded[0]==0x091c&&guarded[1]==0x5555,"ligature short buffer never overwrites guard");UnloadKeyboardLayout(devanagari);state[VK_SHIFT]=0;
 ActivateKeyboardLayout(fr,0);check(MapVirtualKeyW(0x10,MAPVK_VSC_TO_VK)=='A'&&ToUnicode('A',0x10,state,out,8,4)==1&&out[0]==L'a',"non-Ex APIs use thread layout rather than US constant");
 check(UnloadKeyboardLayout(fr)&&GetKeyboardLayout(0)!=fr,"unloading active layout moves thread and frees old object exactly once");
 fr=LoadKeyboardLayoutW(L"0000040c",0);
 ActivateKeyboardLayout(original,0);check(UnloadKeyboardLayout(fr)&&UnloadKeyboardLayout(de)&&UnloadKeyboardLayout(intl)&&UnloadKeyboardLayout(jp)&&UnloadKeyboardLayout(kr),"unload inactive layouts releases table objects");SetKeyboardState(original_state);DestroyWindow(w);check(!failures,"BATCH9E LAYOUT CONTRACT REGRESSION PASS");ExitProcess(failures?1:0);
}
