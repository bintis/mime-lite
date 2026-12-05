#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/commctrl.h>
#include <mime/win32/uxtheme.h>
#define W 160
#define H 80
static unsigned failures, brushes;
static HBRUSH background;
static const COLORREF bg=0x00c3b2a1;
static void check(BOOL ok,const char *s) {
 HANDLE out=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(out,ok?"PASS ":"FAIL ",5,0,0);
 WriteFile(out,s,lstrlenA(s),0,0);WriteFile(out,"\r\n",2,0,0);failures+=!ok;
}
static void number(const char *s,int a,int b,int c,int d) {
 char text[200];wsprintfA(text,"%s %d %d %d %d\r\n",s,a,b,c,d);WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),text,lstrlenA(text),0,0);
}
static LRESULT CALLBACK parent(HWND w,UINT m,WPARAM a,LPARAM b) {
 if(m==WM_CTLCOLORSTATIC){brushes++;SetTextColor((HDC)a,RGB(17,37,57));return (LRESULT)background;}
 return DefWindowProcW(w,m,a,b);
}
typedef struct {HDC dc;HBITMAP bm,old;DWORD *p;} SURFACE;
static SURFACE surface(void) {
 SURFACE s={.dc=CreateCompatibleDC(0)};
 BITMAPINFO bi={.bmiHeader={sizeof(BITMAPINFOHEADER),W,-H,1,32,BI_RGB}};
 s.bm=CreateDIBSection(s.dc,&bi,DIB_RGB_COLORS,(void**)&s.p,0,0);s.old=SelectObject(s.dc,s.bm);return s;
}
static void clear(SURFACE *s){RECT r={0,0,W,H};FillRect(s->dc,&r,background);}
static void drop(SURFACE *s){SelectObject(s->dc,s->old);DeleteObject(s->bm);DeleteDC(s->dc);}
static BOOL equal(SURFACE *a,SURFACE *b,int left,int right) {
 GdiFlush();unsigned diffs=0;int fx=-1,fy=-1;
 for(int y=0;y<H;y++)for(int x=left;x<right;x++)if((a->p[y*W+x]&0xffffff)!=(b->p[y*W+x]&0xffffff)){diffs++;if(fx<0){fx=x;fy=y;}}
 if(diffs)number("pixel mismatch count/first xy",diffs,fx,fy,0);return !diffs;
}
static void save(SURFACE *s,const WCHAR *name){
 BITMAPFILEHEADER fh={.bfType=0x4d42,.bfSize=sizeof(fh)+sizeof(BITMAPINFOHEADER)+W*H*4,.bfOffBits=sizeof(fh)+sizeof(BITMAPINFOHEADER)};
 BITMAPINFOHEADER bh={sizeof(bh),W,-H,1,32,BI_RGB};WCHAR output[1024];GetTempPathW(900,output);lstrcatW(output,name+3);HANDLE f=CreateFileW(output,GENERIC_WRITE,0,0,CREATE_ALWAYS,0,0);
 check(f!=INVALID_HANDLE_VALUE,"write pixel evidence to isolated temp directory");
 if(f!=INVALID_HANDLE_VALUE){WriteFile(f,&fh,sizeof(fh),0,0);WriteFile(f,&bh,sizeof(bh),0,0);WriteFile(f,s->p,W*H*4,0,0);CloseHandle(f);}
}
static void link_test(HWND owner,HFONT font,SURFACE *a,SURFACE *b) {
 INITCOMMONCONTROLSEX cc={sizeof(cc),ICC_LINK_CLASS};InitCommonControlsEx(&cc);
 HWND w=CreateWindowExW(0,L"SysLink",L"AA<a>BB CC</a>DD",WS_CHILD|WS_VISIBLE,0,0,W,H,owner,0,0,0);
 check(w!=0,"create SysLink contract window");SendMessageW(w,WM_SETFONT,(WPARAM)font,0);SetFocus(owner);
 clear(a);clear(b);SendMessageW(w,WM_PRINTCLIENT,(WPARAM)a->dc,PRF_CLIENT);
 HGDIOBJ old=SelectObject(b->dc,font);SetBkMode(b->dc,TRANSPARENT);SetTextColor(b->dc,RGB(17,37,57));
 TextOutW(b->dc,0,0,L"AA",2);TextOutW(b->dc,84,0,L"DD",2);
 LOGFONTW lf={0};GetObjectW(font,sizeof(lf),&lf);lf.lfUnderline=1;HFONT u=CreateFontIndirectW(&lf);SelectObject(b->dc,u);
 SetTextColor(b->dc,GetSysColor(COLOR_HOTLIGHT));TextOutW(b->dc,24,0,L"BB CC",5);
 check(brushes>0 && equal(a,b,0,W),"SysLink parent brush/plain color, adjacent text and continuous word-space underline pixels");
 save(a,L"C:\\9e-syslink.bmp");SelectObject(b->dc,old);DeleteObject(u);DestroyWindow(w);
}
static void checkbox_test(HWND owner,HFONT font,SURFACE *a,SURFACE *b) {
 const DWORD align[]={BS_TOP,BS_VCENTER,BS_BOTTOM};
 HDC imageDC=CreateCompatibleDC(0);BITMAPINFO bi={.bmiHeader={sizeof(BITMAPINFOHEADER),10,-8,1,32,BI_RGB}};DWORD *bits=0;
 HBITMAP image=CreateDIBSection(imageDC,&bi,DIB_RGB_COLORS,(void**)&bits,0,0);HGDIOBJ oi=SelectObject(imageDC,image);
 for(int i=0;i<80;i++)bits[i]=0x0026a348;
 SelectObject(imageDC,oi);
 BYTE maskbits[16]={0};HBITMAP mask=CreateBitmap(10,8,1,1,maskbits);ICONINFO ii={.fIcon=TRUE,.hbmMask=mask,.hbmColor=image};HICON icon=CreateIconIndirect(&ii);check(icon!=0,"create independent icon fixture");
 for(unsigned mode=0;mode<8;mode++)for(unsigned vertical=0;vertical<3;vertical++)for(unsigned right=0;right<2;right++)for(unsigned focus=0;focus<2;focus++){
  DWORD style=BS_CHECKBOX|align[vertical]|(right?BS_LEFTTEXT:0)|((mode==1||mode==7)?BS_MULTILINE:0)|((mode==2||mode==6)?BS_BITMAP:mode==4?BS_ICON:0);
  const WCHAR *text=mode==1?L"AA\nBB":mode==7?L"AAAAAA BBBBBB":L"AA";
  HWND w=CreateWindowExW(0,L"BUTTON",text,WS_CHILD|WS_VISIBLE|style,0,0,W,H,owner,0,0,0);
  SendMessageW(w,WM_SETFONT,(WPARAM)font,0);if(mode>=2 && mode<=5)SendMessageW(w,BM_SETIMAGE,mode>=4?IMAGE_ICON:IMAGE_BITMAP,(LPARAM)(mode>=4?(HANDLE)icon:(HANDLE)image));
  SetFocus(focus?w:owner);SendMessageW(w,WM_UPDATEUISTATE,MAKEWPARAM(UIS_CLEAR,UISF_HIDEFOCUS),0);
  clear(a);clear(b);SendMessageW(w,WM_PRINTCLIENT,(WPARAM)a->dc,PRF_CLIENT);
  /* Expected geometry is from the independent 1000-em fixture (20px line,
     12px advance), theme checkbox extent, and the button alignment contract. */
  SIZE box={GetSystemMetrics(SM_CXMENUCHECK),GetSystemMetrics(SM_CYMENUCHECK)};
  HTHEME theme=OpenThemeData(w,L"BUTTON");if(theme){GetThemePartSize(theme,a->dc,3,1,0,1,&box);CloseThemeData(theme);}
  int x=right?0:box.cx+6;BOOL only=mode==2||mode==4,mixed=mode==3||mode==5;int height=(mode==1||mode==7)?40:only?8:20;int width=only?10:mixed?40:mode==7?72:24;
  int y=vertical==0?0:vertical==2?H-height:(H-height)/2;
  if(height<box.cy)y=vertical==0?(25-box.cy)/2:vertical==2?H-25+(25-box.cy)/2:(H-box.cy)/2;
  if(!only)y++;
  if(mode==2||mode==3){SelectObject(imageDC,image);BitBlt(b->dc,x,y+(height-8)/2,10,8,imageDC,0,0,SRCCOPY);SelectObject(imageDC,oi);}
  if(mode==4||mode==5)DrawIconEx(b->dc,x,y+(height-8)/2,icon,10,8,0,0,DI_NORMAL);
  HGDIOBJ old=SelectObject(b->dc,font);SetTextColor(b->dc,GetSysColor(COLOR_BTNTEXT));SetBkMode(b->dc,TRANSPARENT);
  if(!only){int tx=x+(mixed?16:0);TextOutW(b->dc,tx,y,mode==7?L"AAAAAA":L"AA",mode==7?6:2);if(mode==1||mode==7)TextOutW(b->dc,tx,y+20,mode==7?L"BBBBBB":L"BB",mode==7?6:2);}
  if(focus){RECT r={x-1,y-1,x+width+1,y+height+1};RECT c={0,0,W,H};IntersectRect(&r,&r,&c);DrawFocusRect(b->dc,&r);}
  number("checkbox mode/vertical/right/focus",mode,vertical,right,focus);
  check(equal(a,b,right?0:box.cx+1,right?W-box.cx-1:W),"checkbox independent text/image/mixed/multiline alignment and focus pixel matrix");
  if(mode==3 && vertical==2 && !right && focus)save(a,L"C:\\9e-checkbox.bmp");
  SelectObject(b->dc,old);DestroyWindow(w);
 }
 SelectObject(imageDC,oi);DestroyIcon(icon);DeleteObject(mask);DeleteObject(image);DeleteDC(imageDC);
}
void mainCRTStartup(void) {
 WCHAR path[1024];GetModuleFileNameW(0,path,1024);WCHAR *p=path+lstrlenW(path);while(p>path && p[-1]!=L'\\')p--;lstrcpyW(p,L"9e-pixel.ttf");
 check(AddFontResourceExW(path,0x10,0)>0,"load independent rectangular glyph fixture");
 background=CreateSolidBrush(bg);WNDCLASSW wc={.lpfnWndProc=parent,.lpszClassName=L"9eControlsContract",.hInstance=GetModuleHandleW(0)};RegisterClassW(&wc);
 HWND owner=CreateWindowExW(0,wc.lpszClassName,L"pixel contracts",WS_OVERLAPPEDWINDOW|WS_VISIBLE,40,40,400,300,0,0,wc.hInstance,0);
 HFONT font=CreateFontW(-20,0,0,0,400,0,0,0,DEFAULT_CHARSET,0,0,NONANTIALIASED_QUALITY,0,L"Batch9E Pixel");SURFACE a=surface(),b=surface();
 HGDIOBJ old=SelectObject(a.dc,font);TEXTMETRICW tm;SIZE advance;GetTextMetricsW(a.dc,&tm);GetTextExtentPoint32W(a.dc,L"AA",2,&advance);
 number("fixture height/internal/AA width/ascent",tm.tmHeight,tm.tmInternalLeading,advance.cx,tm.tmAscent);
 check(tm.tmHeight==20 && !tm.tmInternalLeading && advance.cx==24,"fixture metrics match independent design");SelectObject(a.dc,old);
 link_test(owner,font,&a,&b);checkbox_test(owner,font,&a,&b);DestroyWindow(owner);DeleteObject(font);drop(&a);drop(&b);DeleteObject(background);RemoveFontResourceExW(path,0x10,0);
 check(!failures,"BATCH9E CONTROLS CONTRACT REGRESSION PASS");ExitProcess(failures?1:0);
}
