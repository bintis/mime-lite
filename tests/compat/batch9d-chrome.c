#include <mime/win32/winuser.h>
#include <mime/win32/commdlg.h>
#include <mime/win32/commctrl.h>
#include <mime/win32/shobjidl.h>
#include <mime/win32/uxtheme.h>
#include <mime/win32/winactctx.h>
static unsigned failures,visited,mode;static HWND owner;static WCHAR folder[MAX_PATH];
static void check(BOOL ok,const char*s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
static BOOL same(const WCHAR*a,const WCHAR*b){while(*a&&*a==*b){a++;b++;}return *a==*b;}
static BOOL has_text(const WCHAR*a,const WCHAR*b){while(*a){const WCHAR*x=a,*y=b;while(*x&&*y&&*x==*y){x++;y++;}if(!*y)return TRUE;a++;}return FALSE;}
static void controls_manifest(void){
 HANDLE ctx=0;check(GetCurrentActCtx(&ctx),"dialog runs under an activation context");
 BOOL found=FALSE;
 if(ctx){
  for(ULONG i=1;i<32;i++){
   BYTE buffer[8192];SIZE_T written=0;ULONG index=i;
   if(!QueryActCtxW(0,ctx,&index,AssemblyDetailedInformationInActivationContext,buffer,sizeof(buffer),&written))break;
   ACTIVATION_CONTEXT_ASSEMBLY_DETAILED_INFORMATION*info=(void*)buffer;
   if(info->lpAssemblyEncodedAssemblyIdentity&&
      has_text(info->lpAssemblyEncodedAssemblyIdentity,L"Microsoft.Windows.Common-Controls")&&
      has_text(info->lpAssemblyEncodedAssemblyIdentity,L"version=\"6.0.0.0\""))found=TRUE;
  }
  ReleaseActCtx(ctx);
 }
 check(found,"comctl32 version 6 assembly is present in the dialog context");
}
static void dump(HWND window){
 RECT r;GetWindowRect(window,&r);LONG w=r.right-r.left,h=r.bottom-r.top;if(w<=0||h<=0||w>2048||h>2048)return;
 BITMAPINFO info={.bmiHeader={.biSize=sizeof(BITMAPINFOHEADER),.biWidth=w,.biHeight=-h,.biPlanes=1,.biBitCount=32,.biCompression=BI_RGB}};
 void*bits=0;HDC dc=CreateCompatibleDC(0);HBITMAP bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,0,0);HGDIOBJ old=SelectObject(dc,bitmap);
 RedrawWindow(window,0,0,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN|RDW_UPDATENOW);check(PrintWindow(window,dc,0),"capture complete dialog");
 WCHAR path[MAX_PATH];GetTempPathW(MAX_PATH,path);lstrcatW(path,sizeof(void*)==8?L"batch9-filedlg-x64.bmp":L"batch9-filedlg-x86.bmp");
 HANDLE file=CreateFileW(path,GENERIC_WRITE,0,0,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,0);
 if(file!=INVALID_HANDLE_VALUE){BITMAPFILEHEADER header={.bfType=0x4d42,.bfSize=54+w*h*4,.bfOffBits=54};WriteFile(file,&header,14,0,0);WriteFile(file,&info.bmiHeader,40,0,0);WriteFile(file,bits,w*h*4,0,0);CloseHandle(file);}
 check(file!=INVALID_HANDLE_VALUE,"save dialog capture");SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);
}
static UINT_PTR CALLBACK hook(HWND child,UINT message,WPARAM wp,LPARAM lp){
 if(message==WM_NOTIFY&&((NMHDR*)lp)->code==CDN_INITDONE){controls_manifest();SetTimer(child,77,50,0);return 0;}
 if(message!=WM_TIMER||wp!=77)return 0;KillTimer(child,77);visited++;
 HWND d=GetParent(child),list=GetDlgItem(d,1006),address=GetDlgItem(d,1004),search=GetDlgItem(d,1014),name=GetDlgItem(d,1008);
 check(!IsWindowEnabled(owner),"owner disabled only during modal dialog");
 COMBOBOXINFO combo={.cbSize=sizeof(combo)};check(GetComboBoxInfo(name,&combo)&&GetFocus()==combo.hwndItem,"explicit initial filename focus survives activation");
 if(!mode){
  WCHAR cls[80];GetClassNameW(address,cls,80);check(same(cls,L"MimeFileDialogAddress"),"breadcrumb address control");GetClassNameW(search,cls,80);check(same(cls,L"MimeFileDialogSearch"),"search control");GetClassNameW(name,cls,80);check(same(cls,L"ComboBox"),"editable filename history combo");
  check(SendMessageW(list,LVM_GETITEMCOUNT,0,0)==3,"fixture directory listing");
  SetWindowTextW(search,L"alpha");check(SendMessageW(list,LVM_GETITEMCOUNT,0,0)==1,"search filters by file name");
  SetWindowTextW(search,L"");check(SendMessageW(list,LVM_GETITEMCOUNT,0,0)==3,"clearing search restores directory");
  check(SendMessageW(list,LVM_GETVIEW,0,0)==LV_VIEW_DETAILS,"initial details view");
  SendMessageW(d,WM_COMMAND,1016,0);check(SendMessageW(list,LVM_GETVIEW,0,0)==LV_VIEW_ICON,"large icon view");
  SendMessageW(d,WM_COMMAND,1016,0);check(SendMessageW(list,LVM_GETVIEW,0,0)==LV_VIEW_DETAILS,"return to details view");
  SendMessageW(d,WM_COMMAND,1018,0);check(IsWindowVisible(GetDlgItem(d,1019)),"preview pane opens");
  for(int i=0;i<3;i++){WCHAR text[260]={0};LVITEMW item={.pszText=text,.cchTextMax=260};SendMessageW(list,LVM_GETITEMTEXTW,i,(LPARAM)&item);if(same(text,L"alpha.txt")||same(text,L"alpha")){item.stateMask=LVIS_SELECTED|LVIS_FOCUSED;item.state=item.stateMask;SendMessageW(list,LVM_SETITEMSTATE,i,(LPARAM)&item);}}
  check(SendMessageW(list,LVM_GETSELECTEDCOUNT,0,0)==1,"preview file selected");
  MoveWindow(d,50,50,900,650,TRUE);RECT a,s;GetWindowRect(address,&a);GetWindowRect(search,&s);check(a.right<s.left&&a.top==s.top,"resized address and search do not overlap");
  const WCHAR*themes[]={L"MimeFileDialogNavigation",L"BreadcrumbBar",L"SearchBox",L"CommandModule"};
  HDC dc=GetDC(d);for(unsigned i=0;i<4;i++){HTHEME t=OpenThemeData(d,themes[i]);SIZE size={0};check(t&&GetThemePartSize(t,dc,1,1,0,TS_TRUE,&size)==S_OK&&size.cx>0&&size.cy>0,"file dialog theme assets present");if(t)CloseThemeData(t);}ReleaseDC(d,dc);
  dump(d);PostMessageW(d,WM_COMMAND,IDCANCEL,0);
 }else{if(mode==1){HWND type=GetDlgItem(d,1010);check(type&&SendMessageW(type,CB_GETCOUNT,0,0)==2,"filter combo present with both types");SendMessageW(type,CB_SETCURSEL,1,0);SendMessageW(d,WM_COMMAND,MAKEWPARAM(1010,CBN_SELCHANGE),(LPARAM)type);check(SendMessageW(list,LVM_GETITEMCOUNT,0,0)==2,"filter switch preserves folder and matching file");}SetWindowTextW(name,mode==1?L"alpha.txt":L"newdraft");PostMessageW(d,WM_COMMAND,IDOK,0);}
 return 0;
}
static void classic(void){
 GetTempPathW(MAX_PATH,folder);lstrcatW(folder,L"MimeBatch9Chrome");CreateDirectoryW(folder,0);WCHAR path[MAX_PATH];
 for(unsigned i=0;i<2;i++){lstrcpyW(path,folder);lstrcatW(path,i?L"\\beta.log":L"\\alpha.txt");HANDLE f=CreateFileW(path,GENERIC_WRITE,0,0,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,0);const char*text="Mime file dialog preview\r\nSearch, views and preserved local preferences.\r\n";if(f!=INVALID_HANDLE_VALUE){WriteFile(f,text,lstrlenA(text),0,0);CloseHandle(f);}}
 lstrcpyW(path,folder);lstrcatW(path,L"\\subfolder");CreateDirectoryW(path,0);
 owner=CreateWindowExW(0,L"STATIC",L"Batch9 dialog owner",WS_OVERLAPPEDWINDOW,0,0,200,100,0,0,GetModuleHandleW(0),0);
 for(mode=0;mode<3;mode++){WCHAR file[MAX_PATH]={0};OPENFILENAMEW ofn={.lStructSize=sizeof(ofn),.hwndOwner=owner,.lpstrFile=file,.nMaxFile=MAX_PATH,.lpstrInitialDir=folder,.lpstrTitle=L"Mime Batch 9 file dialog",.Flags=OFN_EXPLORER|OFN_ENABLEHOOK|OFN_NOCHANGEDIR|OFN_PATHMUSTEXIST,.lpfnHook=hook,.lpstrDefExt=L"txt"};
  if(mode==1){ofn.lpstrFilter=L"All files\0*.*\0Text files\0*.txt\0\0";ofn.nFilterIndex=1;}
  BOOL ok=mode==2?GetSaveFileNameW(&ofn):GetOpenFileNameW(&ofn);check(mode?ok:!ok&&!CommDlgExtendedError(),"classic open save cancel result");check(IsWindowEnabled(owner),"owner enabled after dialog");
  if(mode==1)check(ofn.nFilterIndex==2,"selected filter index returned");
  if(mode){lstrcpyW(path,folder);lstrcatW(path,mode==1?L"\\alpha.txt":L"\\newdraft.txt");check(same(file,path),"selected or extended path returned");}
 }
 DestroyWindow(owner);check(visited==3,"all dialog actions completed");
 for(unsigned i=0;i<2;i++){lstrcpyW(path,folder);lstrcatW(path,i?L"\\beta.log":L"\\alpha.txt");DeleteFileW(path);}lstrcpyW(path,folder);lstrcatW(path,L"\\subfolder");RemoveDirectoryW(path);RemoveDirectoryW(folder);
}
/* Unadvise/release while inside a callback must keep its sink and dialog alive. */
static LONG refs;static DWORD cookie;static BOOL inside,called;static IFileDialogEvents sink;
static ULONG STDMETHODCALLTYPE add(IFileDialogEvents*t){return InterlockedIncrement(&refs);}
static ULONG STDMETHODCALLTYPE release(IFileDialogEvents*t){LONG r=InterlockedDecrement(&refs);if(!r&&inside)check(FALSE,"sink destroyed inside active callback");return r;}
static HRESULT STDMETHODCALLTYPE qi(IFileDialogEvents*t,REFIID id,void**out){*out=0;if(IsEqualIID(id,&IID_IUnknown)||IsEqualIID(id,&IID_IFileDialogEvents)){*out=t;add(t);return S_OK;}return E_NOINTERFACE;}
static HRESULT STDMETHODCALLTYPE noop(IFileDialogEvents*t,IFileDialog*d){return S_OK;}
static HRESULT STDMETHODCALLTYPE changing(IFileDialogEvents*t,IFileDialog*d,IShellItem*f){return S_OK;}
static HRESULT STDMETHODCALLTYPE share(IFileDialogEvents*t,IFileDialog*d,IShellItem*i,FDE_SHAREVIOLATION_RESPONSE*r){*r=FDESVR_DEFAULT;return S_OK;}
static HRESULT STDMETHODCALLTYPE overwrite(IFileDialogEvents*t,IFileDialog*d,IShellItem*i,FDE_OVERWRITE_RESPONSE*r){*r=FDEOR_DEFAULT;return S_OK;}
static HRESULT STDMETHODCALLTYPE changed(IFileDialogEvents*t,IFileDialog*d){if(called)return S_OK;called=TRUE;inside=TRUE;check(d->lpVtbl->Show(d,0)==E_UNEXPECTED,"reentrant Show refused");check(d->lpVtbl->Unadvise(d,cookie)==S_OK&&refs>0,"active sink retained after Unadvise");d->lpVtbl->Close(d,(HRESULT)0x800704c7);inside=FALSE;return S_OK;}
static const IFileDialogEventsVtbl vtable={qi,add,release,noop,changing,changed,noop,share,noop,overwrite};
static void com_events(DWORD apartment){
 check(SUCCEEDED(CoInitializeEx(0,apartment)),"initialize callback apartment");IFileDialog*d=0;
 check(CoCreateInstance(&CLSID_FileOpenDialog,0,CLSCTX_INPROC_SERVER,&IID_IFileOpenDialog,(void**)&d)==S_OK&&d,"create callback dialog");
 if(d){sink.lpVtbl=&vtable;refs=1;called=inside=FALSE;check(d->lpVtbl->Advise(d,&sink,&cookie)==S_OK,"advise callback");release(&sink);HRESULT hr=d->lpVtbl->Show(d,0);check(hr==(HRESULT)0x800704c7&&called,"callback closes dialog");check(refs==0,"event references released");d->lpVtbl->Release(d);}CoUninitialize();
}
void mainCRTStartup(void){classic();com_events(COINIT_APARTMENTTHREADED);com_events(COINIT_MULTITHREADED);check(!failures,"BATCH9D CHROME REGRESSION PASS");ExitProcess(failures?1:0);}
