#include <mime/ntuser.h>
#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winuser.h>
static unsigned failures,seen;
static const WCHAR base[]=L"Batch9NameXXXXXXXXXXXXXXXXXXXXX";
static void check(BOOL ok,const char *s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
static void path(WCHAR *out,PCWSTR file){GetModuleFileNameW(0,out,1024);WCHAR *p=out+lstrlenW(out);while(p>out&&p[-1]!=L'\\')p--;lstrcpyW(p,file);}
static int CALLBACK count(const LOGFONTW *f,const TEXTMETRICW *m,DWORD type,LPARAM data){const ENUMLOGFONTEXW *e=(const ENUMLOGFONTEXW*)f;seen++;check(f->lfFaceName[31]==0&&e->elfFullName[63]==0,"enumerated family/full strings are terminated at ABI bounds");return 1;}
static PCWSTR otm_string(BYTE *bytes,UINT size,PSTR offset){ULONG_PTR at=(ULONG_PTR)offset;if(at<sizeof(OUTLINETEXTMETRICW)||at>=size||at%2)return 0;for(UINT n=at;n+1<size;n+=2)if(!bytes[n]&&!bytes[n+1])return (PCWSTR)(bytes+at);return 0;}
static void instance(HDC dc,PCWSTR family,LONG weight,PCWSTR expected_family,PCWSTR expected_style){
 HFONT font=CreateFontW(-40,0,0,0,weight,0,0,0,DEFAULT_CHARSET,0,0,NONANTIALIASED_QUALITY,0,family);HGDIOBJ old=SelectObject(dc,font);UINT need=GetOutlineTextMetricsW(dc,0,0);BYTE bytes[2048];for(int i=0;i<2048;i++)bytes[i]=0xa5;
 BOOL ok=need>sizeof(OUTLINETEXTMETRICW)&&need<sizeof(bytes)-1 && GetOutlineTextMetricsW(dc,need,(OUTLINETEXTMETRICW*)bytes)==need;
 OUTLINETEXTMETRICW *o=(OUTLINETEXTMETRICW*)bytes;PCWSTR fam=ok?otm_string(bytes,need,o->otmpFamilyName):0,face=ok?otm_string(bytes,need,o->otmpFaceName):0,style=ok?otm_string(bytes,need,o->otmpStyleName):0,full=ok?otm_string(bytes,need,o->otmpFullName):0;
 check(ok&&bytes[need]==0xa5&&fam&&face&&style&&full,"OTM size, four bounded offsets and exact output guard");
 check(fam&&style&&!lstrcmpW(fam,expected_family)&&!lstrcmpW(style,expected_style),"named instance supplies its own OTM family and style");
 check(face&&full&&!lstrcmpW(face,expected_family)&&!lstrcmpW(full,expected_family),"named instance supplies its own complete OTM face and full name");
 SelectObject(dc,old);DeleteObject(font);
}
void mainCRTStartup(void){
 PCWSTR files[]={L"9e-name30.ttf",L"9e-name31.ttf",L"9e-name32.ttf",L"9e-alias.ttf",L"9e-order.ttf"};WCHAR file[1024];
 for(int i=0;i<5;i++){path(file,files[i]);check(AddFontResourceExW(file,0x10,0)>0,"load independent boundary/alias/variable font");}
 HDC dc=CreateCompatibleDC(0);LOGFONTW lf={.lfCharSet=DEFAULT_CHARSET};lstrcpyW(lf.lfFaceName,base);seen=0;EnumFontFamiliesExW(dc,&lf,count,0,0);check(seen>=2,"31-character family enumerates colliding 32-character and alias faces");
 lf.lfFaceName[30]=0;seen=0;EnumFontFamiliesExW(dc,&lf,count,0,0);check(seen>=1,"30-character family remains enumerable");
 WCHAR query[34];for(int i=0;i<34;i++)query[i]=0x5353;for(int i=0;i<31;i++)query[i]=base[i];query[31]=0;
 ULONG size=0,n=NtGdiEnumFonts(dc,0,0,32,query,DEFAULT_CHARSET,&size,0);check(n>=2&&size==n*sizeof(MIME_FONT_ENUM_RECORD),"native 32-count including terminator accepts 31-character family");
 BYTE *records=HeapAlloc(GetProcessHeap(),0,size+16);for(ULONG i=0;i<size+16;i++)records[i]=0xa5;ULONG need=size;check(NtGdiEnumFonts(dc,0,0,32,query,DEFAULT_CHARSET,&need,records)==n&&need==size,"native exact enumeration buffer");BOOL guard=TRUE;for(ULONG i=size;i<size+16;i++)guard&=records[i]==0xa5;check(guard,"native enumeration trailing guard");
 query[31]=0x5353;need=0;check(NtGdiEnumFonts(dc,0,0,32,query,DEFAULT_CHARSET,&need,0)==n,"maximum native count terminates captured name without reading past 31 characters");need=0x12345678;check(!NtGdiEnumFonts(dc,0,0,33,query,DEFAULT_CHARSET,&need,0)&&need==0x12345678,"overlength native name rejected without output modification");HeapFree(GetProcessHeap(),0,records);
 instance(dc,L"Batch9E Ordered Zulu",550,L"Batch9E Ordered Zulu",L"Zulu");
 instance(dc,L"Batch9E Ordered Alpha",700,L"Batch9E Ordered Alpha",L"Alpha");
 instance(dc,L"Batch9E Ordered",625,L"Batch9E Ordered Zulu",L"Zulu");
 instance(dc,L"九E顺序字体 首序",550,L"Batch9E Ordered Zulu",L"Zulu");
 HFONT localized=CreateFontW(-40,0,0,0,550,0,0,0,DEFAULT_CHARSET,0,0,NONANTIALIASED_QUALITY,0,L"九E顺序字体 首序");HGDIOBJ old=SelectObject(dc,localized);WCHAR face[32]={0};check(GetTextFaceW(dc,32,face)&&!lstrcmpW(face,L"九E顺序字体 首序"),"localized instance alias preserves requested full spelling");SelectObject(dc,old);DeleteObject(localized);
 DeleteDC(dc);for(int i=0;i<5;i++){path(file,files[i]);RemoveFontResourceExW(file,0x10,0);}check(!failures,"BATCH9E FONT NAMES CONTRACT REGRESSION PASS");ExitProcess(failures?1:0);
}
