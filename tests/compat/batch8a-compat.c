#include <mime/win32/winuser.h>
#include <mime/win32/gdiplus.h>
#include <mime/win32/winsock2.h>
int _fltused;
static unsigned failures;
static void check(BOOL ok, const char *label) {
    DWORD n=0,w; while(label[n])n++;
    WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0);
    WriteFile(GetStdHandle((DWORD)-11),label,n,&w,0);
    WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0); if(!ok)failures++;
}
typedef struct EXAI {
    int flags,family,socktype,protocol; SIZE_T addrlen;
    WCHAR *canon; struct sockaddr *addr; void *blob; SIZE_T bloblen; GUID *provider;
    struct EXAI *next;
} EXAI;
typedef INT (WINAPI *RESOLVE)(const void*,const void*,DWORD,GUID*,const EXAI*,EXAI**,void*,LPOVERLAPPED,void*,LPHANDLE);
typedef void (WINAPI *FREEAI)(EXAI*);
static void names(void) {
    WSADATA data; WSAStartup(0x202,&data);
    HMODULE dll=LoadLibraryW(L"ws2_32.dll");
    RESOLVE wide=(RESOLVE)GetProcAddress(dll,"GetAddrInfoExW"),ansi=(RESOLVE)GetProcAddress(dll,"GetAddrInfoExA");
    FREEAI freeai=(FREEAI)GetProcAddress(dll,"FreeAddrInfoExW");
    check(wide&&ansi&&freeai,"extended resolver exports");
    if(wide&&ansi&&freeai) {
        for(int a=0;a<2;a++)for(unsigned f=0;f<4;f++) {
            EXAI hint={.flags=(int)(2|0x20000|(f<<30)),.family=AF_INET,.socktype=SOCK_STREAM},*out=0;
            int rc=(a?ansi:wide)(a?(const void*)"localhost":L"localhost",0,12,0,&hint,&out,0,0,0,0);
            check(rc==0&&out&&out->family==AF_INET&&out->canon,"A/W canonical + FQDN + extended hint bits");
            if(out)freeai(out);
        }
        EXAI hint={.flags=2},*out=0;
        check(wide(0,0,12,0,&hint,&out,0,0,0,0)!=0&&!out,"canonical null name rejected");
        hint.flags=0; hint.addrlen=1;
        check(wide(L"localhost",0,12,0,&hint,&out,0,0,0,0)!=0,"invalid hint field rejected");
    }
    WSACleanup();
}
static void regions(void) {
    HWND w=CreateWindowExW(0,L"STATIC",L"batch8 region",WS_OVERLAPPEDWINDOW|WS_VISIBLE,20,20,180,120,0,0,GetModuleHandleW(0),0);
    check(w!=0,"region window");
    ValidateRect(w,0); HRGN r=CreateRectRgn(1,2,10,12),out=CreateRectRgn(0,0,0,0);
    SetLastError(0x1234); check(!InvalidateRgn(0,r,FALSE)&&GetLastError()==0x1234,"InvalidateRgn null window no LastError side effect");
    check(!ValidateRgn(0,r)&&GetLastError()==0x1234,"ValidateRgn null window");
    check(GetUpdateRgn(w,out,FALSE)==NULLREGION,"null region call leaves other window unchanged");
    check(InvalidateRgn(w,r,FALSE)&&GetUpdateRgn(w,out,FALSE)!=NULLREGION,"valid region invalidates");
    check(ValidateRgn(w,r)&&GetUpdateRgn(w,out,FALSE)==NULLREGION,"valid region validates");
    DeleteObject(r);DeleteObject(out);DestroyWindow(w);
}
static void graphics(void) {
    ULONG_PTR token=0; GdiplusStartupInput in={1};check(GdiplusStartup(&token,&in,0)==Ok,"GDI+ startup");
    for(int sign=-1;sign<=1;sign+=2) {
        BITMAPINFO bi={0};bi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);bi.bmiHeader.biWidth=64;
        bi.bmiHeader.biHeight=sign*48;bi.bmiHeader.biPlanes=1;bi.bmiHeader.biBitCount=32;
        void *pixels=0;HDC dc=CreateCompatibleDC(0);HBITMAP bm=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&pixels,0,0);
        HGDIOBJ old=SelectObject(dc,bm);GpGraphics *g=0;GpRectF b;
        HRGN clip=CreateRectRgn(8,10,28,30);SelectClipRgn(dc,clip);
        check(GdipCreateFromHDC(dc,&g)==Ok,"GDI+ DIB graphics");
        check(GdipGetVisibleClipBounds(g,&b)==Ok&&b.X==8&&b.Y==10&&b.Width==20&&b.Height==20,"visible bounds intersect DC clip");
        GdipDeleteGraphics(g);SelectClipRgn(dc,0);SetViewportOrgEx(dc,5,7,0);SelectClipRgn(dc,clip);
        check(GdipCreateFromHDC(dc,&g)==Ok,"viewport graphics");
        RECT cb;GetClipBox(dc,&cb);
        check(GdipGetVisibleClipBounds(g,&b)==Ok&&b.X==cb.left&&b.Y==cb.top&&b.Width==20&&b.Height==20,"viewport clip coordinates");
        GdipDeleteGraphics(g);SetViewportOrgEx(dc,0,0,0);SetRectRgn(clip,0,0,0,0);SelectClipRgn(dc,clip);
        GdipCreateFromHDC(dc,&g);check(GdipGetVisibleClipBounds(g,&b)==Ok&&b.Width==0&&b.Height==0,"empty clip");GdipDeleteGraphics(g);
        SelectClipRgn(dc,0);GdipCreateFromHDC(dc,&g);GpSolidFill *brush=0;GdipCreateSolidFill(0xffff0000,&brush);
        GdipFillRectangleI(g,(GpBrush*)brush,0,0,64,1);GdipDeleteBrush((GpBrush*)brush);GdipDeleteGraphics(g);GdiFlush();
        unsigned *p=pixels;unsigned top=sign<0?0:64*47,bottom=sign<0?64*47:0;
        check((p[top]&0xffffff)==0xff0000&&(p[bottom]&0xffffff)==0,"positive/negative DIB top and bottom row pixels");
        DeleteObject(clip);SelectObject(dc,old);DeleteObject(bm);DeleteDC(dc);
    }
    GdiplusShutdown(token);
}
void mainCRTStartup(void) {names();regions();graphics();check(!failures,"REGRESSION PASS");ExitProcess(!!failures);}
