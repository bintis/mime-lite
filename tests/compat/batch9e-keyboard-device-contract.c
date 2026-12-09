#include <mime/nt.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
static unsigned failures;
static void check(BOOL ok,const char *s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
/* ntddkbd ABI specified independently as bytes: no production structure. */
static unsigned u16(const BYTE *b){return b[0]|(unsigned)b[1]<<8;}
static unsigned u32(const BYTE *b){return u16(b)|u16(b+2)<<16;}
static HANDLE open_device(PCWSTR path){UNICODE_STRING n;RtlInitUnicodeString(&n,path);OBJECT_ATTRIBUTES oa;InitializeObjectAttributes(&oa,&n,OBJ_CASE_INSENSITIVE,0,0);IO_STATUS_BLOCK io;HANDLE h=0;NTSTATUS st=NtOpenFile(&h,SYNCHRONIZE,&oa,&io,FILE_SHARE_READ|FILE_SHARE_WRITE,FILE_SYNCHRONOUS_IO_NONALERT);return NT_SUCCESS(st)?h:0;}
void mainCRTStartup(void){
 HANDLE h=open_device(L"\\Device\\KeyboardClass0");check(h!=0,"open keyboard class device by native handle");BYTE out[48];IO_STATUS_BLOCK io={0};NTSTATUS st;
 if(h){
  for(unsigned size=0;size<28;size++){
   for(unsigned i=0;i<sizeof(out);i++)out[i]=0xa5;io.Information=0xdead;
   st=NtDeviceIoControlFile(h,0,0,0,&io,0xb0000,0,0,out,size);
   BOOL guard=TRUE;for(unsigned i=0;i<sizeof(out);i++)guard&=out[i]==0xa5;
   check(st==(NTSTATUS)0xc0000023&&io.Information==0&&guard,"short attribute buffer rejected without output write");
  }
  for(unsigned size=28;size<=40;size+=12){
   for(unsigned i=0;i<sizeof(out);i++)out[i]=0xa5;
   st=NtDeviceIoControlFile(h,0,0,0,&io,0xb0000,0,0,out,size);
   BOOL guard=TRUE;for(unsigned i=28;i<sizeof(out);i++)guard&=out[i]==0xa5;
   check(st==0&&io.Status==0&&io.Information==28&&guard,"keyboard attribute result is exactly 28 bytes in either ABI");
   check(out[0]==4&&out[1]==0&&u16(out+2)==1&&u16(out+4)==12&&u16(out+6)==3&&u16(out+8)==101&&u32(out+12)==1200,"independent enhanced keyboard identity, scan mode, counts and queue");
   check(u16(out+16)==0&&u16(out+18)==2&&u16(out+20)==250&&u16(out+22)==0&&u16(out+24)==30&&u16(out+26)==1000,"typematic fields at independent byte offsets");
  }
  st=NtDeviceIoControlFile(h,0,0,0,&io,0xb0004,0,0,out,sizeof(out));check(st==(NTSTATUS)0xc0000010&&io.Information==0,"unimplemented device request rejected");
  NtClose(h);st=NtDeviceIoControlFile(h,0,0,0,&io,0xb0000,0,0,out,sizeof(out));check(st==(NTSTATUS)0xc0000008,"closed device handle rejected");
 }
 HANDLE mouse=open_device(L"\\Device\\PointerClass0");check(mouse!=0,"open independent mouse device");if(mouse){st=NtDeviceIoControlFile(mouse,0,0,0,&io,0xb0000,0,0,out,sizeof(out));check(st==(NTSTATUS)0xc0000010,"keyboard request on mouse device rejected");NtClose(mouse);}
 check(!failures,"BATCH9E KEYBOARD DEVICE CONTRACT REGRESSION PASS");ExitProcess(failures?1:0);
}
