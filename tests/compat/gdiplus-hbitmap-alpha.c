
#include <mime/win32/gdiplus.h>
static unsigned failures;
static void check(BOOL ok, const char *label) {
    DWORD n=0,w; while(label[n])n++;
    WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0);
    WriteFile(GetStdHandle((DWORD)-11),label,n,&w,0);
    WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0); if(!ok)failures++;
}
void mainCRTStartup(void) {
    GdiplusStartupInput input={1}; ULONG_PTR token=0;
    check(GdiplusStartup(&token,&input,0)==Ok,"startup");
    ARGB pixels[]={0x00ffffff,0x68686868,0xffad1e13,0x80804020};
    GpBitmap *bitmap=0;
    check(GdipCreateBitmapFromScan0(4,1,16,PixelFormat32bppARGB,(BYTE*)pixels,&bitmap)==Ok,"create ARGB");
    const ARGB backgrounds[]={0,0x00ff00ff,0x80ff00ff,0xffff00ff};
    const ARGB expected[][4]={
        {0,0x682a2a2a,0xffad1e13,0x80402010},
        {0x00ff00ff,0x68c12ac1,0xffad1e13,0x80bf208f},
        {0x00ff00ff,0x68c12ac1,0xffad1e13,0x80bf208f},
        {0x00ff00ff,0x68c12ac1,0xffad1e13,0x80bf208f},
    };
    if(bitmap) for(unsigned j=0;j<4;j++) {
        HBITMAP hb=0; BITMAP bm={0};
        check(GdipCreateHBITMAPFromBitmap(bitmap,&hb,backgrounds[j])==Ok,"convert");
        check(hb && GetObjectW(hb,sizeof(bm),&bm)==sizeof(bm) && bm.bmBits,"DIB pixels available");
        if(bm.bmBits)for(unsigned i=0;i<4;i++)check(((ARGB*)bm.bmBits)[i]==expected[j][i],"pixel preserves source alpha and correct RGB");
        if(hb)DeleteObject(hb);
    }
    if(bitmap)GdipDisposeImage((GpImage*)bitmap);
    GdiplusShutdown(token);
    check(!failures,"REGRESSION PASS"); ExitProcess(!!failures);
}
