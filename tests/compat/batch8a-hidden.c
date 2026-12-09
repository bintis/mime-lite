#include <mime/win32/winuser.h>
#include <mime/win32/commdlg.h>
#include <mime/win32/commctrl.h>
#include <mime/win32/shellapi.h>
#undef memset
void *memset(void *p,int c,SIZE_T n){volatile unsigned char *b=p;for(SIZE_T i=0;i<n;i++)b[i]=(unsigned char)c;return p;}
static unsigned failures,expected,visited,hidden_expected,after_expected;
static void check(BOOL ok,const char *label){DWORD n=0,w;while(label[n])n++;WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0);WriteFile(GetStdHandle((DWORD)-11),label,n,&w,0);WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0);failures+=!ok;}
static UINT_PTR CALLBACK hook(HWND h,UINT m,WPARAM w,LPARAM l){
 if(m==WM_NOTIFY&&((NMHDR*)l)->code==CDN_INITDONE){
  HWND parent=GetParent(h),list=GetDlgItem(parent,1006);unsigned count=(unsigned)SendMessageW(list,LVM_GETITEMCOUNT,0,0),cut=0;
  check(list&&count==expected,"hidden/system visibility matrix");
  for(unsigned i=0;i<count;i++)cut+=(SendMessageW(list,LVM_GETITEMSTATE,i,LVIS_CUT)&LVIS_CUT)!=0;
  check(cut==hidden_expected,"shown hidden items dimmed");
  unsigned normal=0;
  for(unsigned i=0;i<count;i++){WCHAR name[260]={0};LVITEMW text={.pszText=name,.cchTextMax=260};SendMessageW(list,LVM_GETITEMTEXTW,i,(LPARAM)&text);if(name[0]==L'n'&&name[1]==L'o')normal=i;}
  LVITEMW item={.stateMask=LVIS_SELECTED,.state=LVIS_SELECTED};SendMessageW(list,LVM_SETITEMSTATE,normal,(LPARAM)&item);
  SendMessageW(parent,WM_COMMAND,1200,0);
  check((unsigned)SendMessageW(list,LVM_GETITEMCOUNT,0,0)==after_expected,"preference toggle refreshes listing");
  check(SendMessageW(list,LVM_GETSELECTEDCOUNT,0,0)==1,"selection retained on visibility toggle");
  SendMessageW(parent,WM_COMMAND,1200,0);
  check((unsigned)SendMessageW(list,LVM_GETITEMCOUNT,0,0)==expected,"second toggle restores preference");visited++;PostMessageW(parent,WM_COMMAND,IDCANCEL,0);
 }
 (void)w;return 0;
}
void mainCRTStartup(void){
 WCHAR dir[MAX_PATH],path[MAX_PATH];GetTempPathW(MAX_PATH,dir);lstrcatW(dir,L"MimeBatch8Hidden");CreateDirectoryW(dir,0);
 const WCHAR *names[]={L"normal.txt",L"hidden.txt",L"system.txt",L"both.txt"};
 DWORD attrs[]={FILE_ATTRIBUTE_NORMAL,FILE_ATTRIBUTE_HIDDEN,FILE_ATTRIBUTE_SYSTEM,FILE_ATTRIBUTE_HIDDEN|FILE_ATTRIBUTE_SYSTEM};
 for(unsigned i=0;i<4;i++){lstrcpyW(path,dir);lstrcatW(path,L"\\");lstrcatW(path,names[i]);HANDLE f=CreateFileW(path,GENERIC_WRITE,0,0,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,0);check(f!=INVALID_HANDLE_VALUE,"fixture file");if(f!=INVALID_HANDLE_VALUE)CloseHandle(f);SetFileAttributesW(path,attrs[i]);}
 SHELLSTATEW saved={0};SHGetSetSettings(&saved,SSF_SHOWALLOBJECTS|SSF_SHOWSUPERHIDDEN,FALSE);
 for(unsigned all=0;all<2;all++)for(unsigned super=0;super<2;super++)for(unsigned force=0;force<2;force++){
  SHELLSTATEW state={0};state.fShowAllObjects=all;state.fShowSuperHidden=super;SHGetSetSettings(&state,SSF_SHOWALLOBJECTS|SSF_SHOWSUPERHIDDEN,TRUE);
  WCHAR file[MAX_PATH]={0};OPENFILENAMEW ofn={0};ofn.lStructSize=sizeof(ofn);ofn.lpstrFile=file;ofn.nMaxFile=MAX_PATH;ofn.lpstrInitialDir=dir;
  ofn.Flags=OFN_EXPLORER|OFN_ENABLEHOOK|OFN_NOCHANGEDIR|(force?OFN_FORCESHOWHIDDEN:0);ofn.lpfnHook=hook;
  hidden_expected=force?2:all?(1+super):0;expected=2+hidden_expected;after_expected=force?4:all?2:3+super;
  check(!GetOpenFileNameW(&ofn)&&CommDlgExtendedError()==0,"dialog cancellation");
 }
 SHGetSetSettings(&saved,SSF_SHOWALLOBJECTS|SSF_SHOWSUPERHIDDEN,TRUE);
 check(visited==8,"all dialog configurations visited");
 for(unsigned i=0;i<4;i++){lstrcpyW(path,dir);lstrcatW(path,L"\\");lstrcatW(path,names[i]);SetFileAttributesW(path,FILE_ATTRIBUTE_NORMAL);DeleteFileW(path);}RemoveDirectoryW(dir);
 check(!failures,"REGRESSION PASS");ExitProcess(!!failures);
}
