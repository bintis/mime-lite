#include <mime/ntuser.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
#include <mime/win32/wingdi.h>
static unsigned failures;
static void check(BOOL ok,const char *s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
#define N 32
static const BYTE masks[6][8]={{0,0,0,0,255,0,0,0},{16,16,16,16,16,16,16,16},{1,2,4,8,16,32,64,128},{128,64,32,16,8,4,2,1},{16,16,16,16,255,16,16,16},{129,66,36,24,24,36,66,129}};
static void reset(DWORD *p){GdiFlush();for(int i=0;i<N*N;i++)p[i]=0x000000ff;}
static BOOL same(DWORD *a,DWORD *b){GdiFlush();for(int i=0;i<N*N;i++)if((a[i]&0xffffff)!=(b[i]&0xffffff))return FALSE;return TRUE;}
static void hatch(HDC dc,DWORD *p){
 HRGN clip=CreateRectRgn(2,2,14,14),region=CreateRectRgn(0,0,16,16);SelectClipRgn(dc,clip);SetBkMode(dc,TRANSPARENT);SetBkColor(dc,RGB(0,255,0));HGDIOBJ pen=SelectObject(dc,GetStockObject(NULL_PEN));
 for(int h=0;h<6;h++)for(int mode=0;mode<5;mode++){
  HBRUSH brush=CreateHatchBrush(h,RGB(255,0,0));HGDIOBJ old=SelectObject(dc,brush);reset(p);BOOL ok;
  switch(mode){case 0:ok=PatBlt(dc,0,0,16,16,PATCOPY);break;case 1:ok=FillRgn(dc,region,brush);break;case 2:ok=Rectangle(dc,0,0,16,16);break;case 3:{POINT pts[]={{0,0},{16,0},{16,16},{0,16}};ok=Polygon(dc,pts,4);break;}default:BeginPath(dc);Rectangle(dc,0,0,16,16);EndPath(dc);ok=FillPath(dc);break;}
  GdiFlush();for(int y=0;y<N;y++)for(int x=0;x<N;x++){
   DWORD want=0xff;if(x>=2&&x<14&&y>=2&&y<14){if(masks[h][y%8]&(1<<(x%8)))want=0xff0000;}
   if((p[y*N+x]&0xffffff)!=want)ok=FALSE;
  }
  check(ok,"independent hatch bitmap: pattern/shape/region/path transparent, clip preserved");SelectObject(dc,old);DeleteObject(brush);
 }
 SelectObject(dc,pen);SelectClipRgn(dc,0);DeleteObject(clip);DeleteObject(region);
}
static void flood(HDC dc,DWORD *p){
 HBRUSH brush=CreateSolidBrush(RGB(255,0,0));HGDIOBJ old=SelectObject(dc,brush);HRGN clip=CreateRectRgn(0,0,16,16),hole=CreateRectRgn(5,5,7,7);CombineRgn(clip,clip,hole,RGN_DIFF);SelectClipRgn(dc,clip);SetBkMode(dc,OPAQUE);
 for(int mode=0;mode<2;mode++){
  reset(p);for(int y=2;y<=13;y++)for(int x=2;x<=13;x++)p[y*N+x]=(x==2||x==13||y==2||y==13||x==8)?0:0xffffff;
  BOOL ok=ExtFloodFill(dc,3,3,mode?RGB(255,255,255):0,mode?FLOODFILLSURFACE:FLOODFILLBORDER);GdiFlush();
  for(int y=0;y<N;y++)for(int x=0;x<N;x++){
   DWORD want=0xff;if(x>=2&&x<=13&&y>=2&&y<=13)want=(x==2||x==13||y==2||y==13||x==8)?0:0xffffff;
   if(x>=3&&x<8&&y>=3&&y<13&&!(x>=5&&x<7&&y>=5&&y<7))want=0xff0000;
   if((p[y*N+x]&0xffffff)!=want)ok=FALSE;
  }
  check(ok,"flood border/surface follows four-neighbor region and nonrectangular clip");
 }
 check(!ExtFloodFill(dc,5,5,RGB(255,255,255),FLOODFILLSURFACE),"seed inside clip hole is rejected");
 check(!ExtFloodFill(dc,-1,0,0,FLOODFILLBORDER),"out-of-clip negative seed rejected");
 reset(p);p[2*N+2]=0xffffff;p[3*N+3]=0xffffff;check(ExtFloodFill(dc,2,2,RGB(255,255,255),FLOODFILLSURFACE),"isolated diagonal seed accepted");GdiFlush();check((p[2*N+2]&0xffffff)==0xff0000&&(p[3*N+3]&0xffffff)==0xffffff,"flood does not cross a corner");
 reset(p);SetROP2(dc,R2_XORPEN);check(ExtFloodFill(dc,0,0,RGB(0,0,255),FLOODFILLSURFACE),"flood accepts ROP2");GdiFlush();check((p[0]&0xffffff)==0xff00ff,"flood brush passes through XOR drawing mode");SetROP2(dc,R2_COPYPEN);
 reset(p);check(ExtFloodFill(dc,0,0,RGB(255,255,255),2),"native-compatible kind beyond SURFACE takes mismatching seed");GdiFlush();check((p[0]&0xffffff)==0xff0000&&(p[1]&0xffffff)==0xff,"extended kind changes only qualifying connectivity");
 check(!NtGdiExtFloodFill((HDC)0x12345678,0,0,0,0),"native invalid DC rejected");
 SelectClipRgn(dc,0);SelectObject(dc,old);DeleteObject(brush);DeleteObject(clip);DeleteObject(hole);
}
void mainCRTStartup(void){
 BYTE buf[16];const BYTE caps[6]={6,0,3,0,9,4};
 for(unsigned n=0;n<12;n++){for(int i=0;i<16;i++)buf[i]=0xa5;BOOL ok=GetRasterizerCaps((RASTERIZER_STATUS*)buf,n);BOOL match=ok==(n>0);for(unsigned i=0;i<16;i++)match&=buf[i]==(i<n&&i<6?caps[i]:0xa5);check(match,"rasterizer caps exact bytes and every short-buffer guard");}
 check(!GetRasterizerCaps(0,6),"null rasterizer output rejected");
 HDC a=CreateCompatibleDC(0),b=CreateCompatibleDC(0);BITMAPINFO bi={.bmiHeader={sizeof(BITMAPINFOHEADER),N,-N,1,32,BI_RGB}};DWORD *pa,*pb;HBITMAP ba=CreateDIBSection(a,&bi,0,(void**)&pa,0,0),bb=CreateDIBSection(b,&bi,0,(void**)&pb,0,0);HGDIOBJ oa=SelectObject(a,ba),ob=SelectObject(b,bb);
 hatch(a,pa);flood(a,pa);
 SetBkMode(a,TRANSPARENT);SetBkMode(b,TRANSPARENT);SetBkColor(a,RGB(255,255,255));SetBkColor(b,RGB(255,255,255));
 reset(pa);reset(pb);int dx[]={7,9};POLYTEXTW runs[]={{1,1,2,L"AB",ETO_CLIPPED,{0,0,12,18},dx},{2,20,1,L"C",ETO_OPAQUE|ETO_CLIPPED,{0,18,18,30},0}};
 BOOL ok=PolyTextOutW(a,runs,2);for(int i=0;i<2;i++)ok&=ExtTextOutW(b,runs[i].x,runs[i].y,runs[i].uiFlags,&runs[i].rcl,runs[i].lpstr,runs[i].n,runs[i].pdx);
 check(ok&&same(pa,pb),"PolyTextOutW matches independent ordered ext-text runs with dx, opaque and clipped rectangles");
 reset(pa);reset(pb);POLYTEXTA aruns[]={{1,1,2,"AB",ETO_CLIPPED,{0,0,12,18},dx},{2,20,1,"C",ETO_OPAQUE|ETO_CLIPPED,{0,18,18,30},0}};ok=PolyTextOutA(a,aruns,2);for(int i=0;i<2;i++)ok&=ExtTextOutA(b,aruns[i].x,aruns[i].y,aruns[i].uiFlags,&aruns[i].rcl,aruns[i].lpstr,aruns[i].n,aruns[i].pdx);check(ok&&same(pa,pb),"PolyTextOutA preserves ordered run pixels");
 check(PolyTextOutW(a,0,0)&&!PolyTextOutW(a,0,1)&&!PolyTextOutA(a,aruns,-1),"PolyTextOut zero, null and negative counts");
 SelectObject(a,oa);SelectObject(b,ob);DeleteObject(ba);DeleteObject(bb);DeleteDC(a);DeleteDC(b);check(!failures,"BATCH9E FILL CONTRACT REGRESSION PASS");ExitProcess(failures?1:0);
}
