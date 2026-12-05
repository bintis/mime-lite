#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>
static int failures,enumerated;
static void check(BOOL ok,const char *s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
static int CALLBACK cb(const LOGFONTW *lf,const TEXTMETRICW *tm,DWORD type,LPARAM p){enumerated++;check(type==RASTER_FONTTYPE&&tm->tmHeight==12&&tm->tmAveCharWidth==8&&!(tm->tmPitchAndFamily&TMPF_TRUETYPE),"FNT enumeration reports raster type and native strike metrics");return 1;}
void mainCRTStartup(void){
 WCHAR path[1024];GetModuleFileNameW(0,path,1024);WCHAR *q=path+lstrlenW(path);while(q>path&&q[-1]!='\\')q--;lstrcpyW(q,L"9e-raster.fon");check(AddFontResourceExW(path,0x10,0)==1,"load independent NE/FNT resource");HDC dc=CreateCompatibleDC(0);LOGFONTW lf={.lfCharSet=DEFAULT_CHARSET};lstrcpyW(lf.lfFaceName,L"9E Raster");EnumFontFamiliesExW(dc,&lf,cb,0,0);check(enumerated==1,"one raster face enumerable");
 BITMAPINFO bi={.bmiHeader={sizeof(BITMAPINFOHEADER),96,-64,1,32,BI_RGB}};DWORD *pixels;HBITMAP bm=CreateDIBSection(dc,&bi,0,(void**)&pixels,0,0),old=SelectObject(dc,bm);SetBkMode(dc,TRANSPARENT);SetTextColor(dc,0);HGDIOBJ stock=GetCurrentObject(dc,OBJ_FONT);const BYTE rows[12]={0,0x7e,0x42,0x42,0x42,0x42,0x42,0x42,0x42,0x7e,0,0};
 for(int k=1;k<=3;k++)for(int bold=0;bold<=1;bold++){
  HFONT f=CreateFontW(12*k,8*k,0,0,bold?700:400,0,0,0,DEFAULT_CHARSET,0,0,NONANTIALIASED_QUALITY,0,L"9E Raster");SelectObject(dc,f);TEXTMETRICW tm;GetTextMetricsW(dc,&tm);SIZE size;GetTextExtentPoint32W(dc,L"A",1,&size);check(tm.tmHeight==12*k&&tm.tmAscent==9*k&&tm.tmAveCharWidth==(8+bold)*k&&size.cx==(8+bold)*k,"integer raster scaling stretches added bold pixel in metrics and advance");
  BYTE buffer[1024];UINT n=GetOutlineTextMetricsW(dc,0,0);OUTLINETEXTMETRICW *o=(void*)buffer;check(n>=sizeof(*o)&&n<1024&&GetOutlineTextMetricsW(dc,n,o)==n&&o->otmEMSquare==10&&o->otmAscent==9*k&&o->otmDescent==-3*k&&o->otmsCapEmHeight==5*k&&o->otmsUnderscoreSize==k,"raster font supplies independently known outline metrics");
  PatBlt(dc,0,0,96,64,WHITENESS);check(TextOutW(dc,10,10,L"A",1),"draw FNT glyph");GdiFlush();BOOL ok=TRUE;for(int y=0;y<12*k;y++)for(int x=0;x<(8+bold)*k;x++){BOOL ink=FALSE;for(int b=0;b<=(bold?k:0);b++){int sx=x-b;if(sx>=0&&sx<8*k&&(rows[y/k]&(0x80>>(sx/k))))ink=TRUE;}if((pixels[(y+10)*96+x+10]&0xffffff)!=(ink?0:0xffffff))ok=FALSE;}check(ok,"every raster output pixel equals hand bitmap scaled and bold-smeared");
  WORD indices[2];check(GetGlyphIndicesW(dc,L"AZ",2,indices,GGI_MARK_NONEXISTING_GLYPHS)==2&&indices[0]==65&&indices[1]==0xffff,"raster glyph and missing character indices");check(GetFontData(dc,0,0,0,0)==GDI_ERROR,"raster font rejects SFNT table query");SelectObject(dc,stock);DeleteObject(f);
 }
 SelectObject(dc,old);DeleteObject(bm);DeleteDC(dc);check(RemoveFontResourceExW(path,0x10,0),"unregister raster resource");check(!failures,"BATCH9E RASTER CONTRACT REGRESSION PASS");ExitProcess(failures?1:0);
}
