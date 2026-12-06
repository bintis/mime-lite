#include <mime/win32/winbase.h>
#include <mime/ntapi.h>
static unsigned failures;
static void check(BOOL ok,const char *s){HANDLE h=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(h,ok?"PASS ":"FAIL ",5,0,0);WriteFile(h,s,lstrlenA(s),0,0);WriteFile(h,"\r\n",2,0,0);failures+=!ok;}
static BOOL trial(unsigned mode)
{
 WCHAR path[MAX_PATH],line[MAX_PATH+40];GetModuleFileNameW(0,path,MAX_PATH);_snwprintf(line,RTL_NUMBER_OF(line),L"\"%ls\" child",path);
 STARTUPINFOW si={.cb=sizeof(si)};PROCESS_INFORMATION pi={};if(!CreateProcessW(path,line,0,0,FALSE,CREATE_SUSPENDED,0,0,&si,&pi))return FALSE;
 PROCESS_BASIC_INFORMATION pbi={};PVOID base=0;SIZE_T got=0;BOOL ok=NtQueryInformationProcess(pi.hProcess,ProcessBasicInformation,&pbi,sizeof(pbi),0)>=0&&ReadProcessMemory(pi.hProcess,(BYTE*)pbi.PebBaseAddress+offsetof(PEB,ImageBaseAddress),&base,sizeof(base),&got);
 IMAGE_DOS_HEADER dos;IMAGE_NT_HEADERS nt;
 ok=ok&&ReadProcessMemory(pi.hProcess,base,&dos,sizeof(dos),&got)&&ReadProcessMemory(pi.hProcess,(BYTE*)base+dos.e_lfanew,&nt,sizeof(nt),&got);
 IMAGE_IMPORT_DESCRIPTOR table[32]={};ULONG count=0;IMAGE_DATA_DIRECTORY dir=nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
 if(ok){for(;count<29;count++){if(!ReadProcessMemory(pi.hProcess,(BYTE*)base+dir.VirtualAddress+count*sizeof(table[0]),&table[count],sizeof(table[0]),&got)){ok=FALSE;break;}if(!table[count].Name)break;}ok=ok&&count<29;}
 BYTE block[4096]={};PVOID remote=0;ULONG rva=0;
 if(ok){ULONG_PTR begin=((ULONG_PTR)base+nt.OptionalHeader.SizeOfImage+65535)&~(ULONG_PTR)65535;for(unsigned i=0;i<256&&!remote;i++)remote=VirtualAllocEx(pi.hProcess,(PVOID)(begin+i*65536),sizeof(block),MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);ok=remote&&(ULONG_PTR)remote>(ULONG_PTR)base&&(ULONG_PTR)remote-(ULONG_PTR)base<=0xffffffffu;}
 if(ok){rva=(ULONG)((BYTE*)remote-(BYTE*)base);memcpy(block,table,(count+1)*sizeof(table[0]));
  /* Add a benign dependency with both name and thunk arrays beyond SizeOfImage. */
  IMAGE_IMPORT_DESCRIPTOR *extra=(void*)block;extra[count]=(IMAGE_IMPORT_DESCRIPTOR){.OriginalFirstThunk=rva+3072,.Name=rva+3000,.FirstThunk=rva+3104};
  memcpy(block+3000,"kernel32.dll",13);IMAGE_THUNK_DATA *lookup=(void*)(block+3072),*iat=(void*)(block+3104);lookup[0].u1.AddressOfData=iat[0].u1.AddressOfData=rva+3140;memcpy(block+3142,"GetCurrentProcessId",20);
  dir.VirtualAddress=rva;dir.Size=(count+2)*sizeof(table[0]);
  ok=WriteProcessMemory(pi.hProcess,remote,block,sizeof(block),&got);
  if(mode==1){DWORD old;ok=ok&&VirtualProtectEx(pi.hProcess,remote,4096,PAGE_NOACCESS,&old);}
  if(mode==2)dir.Size=(count+1)*sizeof(table[0]); /* no terminator in the advertised table */
  if(mode==3)dir.VirtualAddress+=65536; /* unallocated */
  if(mode==4)dir.Size=1;
  if(mode==5){DWORD old;ok=ok&&VirtualProtectEx(pi.hProcess,remote,4096,PAGE_READWRITE|PAGE_GUARD,&old);}
  if(mode==6){ok=ok&&VirtualFreeEx(pi.hProcess,remote,4096,MEM_DECOMMIT);}
  if(mode==7)dir.Size=65536+sizeof(table[0]); /* declared range reaches unallocated memory */
  if(mode==8){
   /* A directory beginning inside the image must still fit SizeOfImage. */
   dir=nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
   ULONG truncated=dir.VirtualAddress+dir.Size-1;DWORD old,ignored;
   PVOID field=(BYTE*)base+dos.e_lfanew+offsetof(IMAGE_NT_HEADERS,OptionalHeader.SizeOfImage);
   ok=ok&&VirtualProtectEx(pi.hProcess,field,sizeof(truncated),PAGE_READWRITE,&old)&&WriteProcessMemory(pi.hProcess,field,&truncated,sizeof(truncated),&got);
   if(ok)ok=VirtualProtectEx(pi.hProcess,field,sizeof(truncated),old,&ignored);
  }
  PVOID target=(BYTE*)base+dos.e_lfanew+offsetof(IMAGE_NT_HEADERS,OptionalHeader.DataDirectory)+IMAGE_DIRECTORY_ENTRY_IMPORT*sizeof(IMAGE_DATA_DIRECTORY);DWORD old;
  ok=ok&&VirtualProtectEx(pi.hProcess,target,sizeof(dir),PAGE_READWRITE,&old)&&WriteProcessMemory(pi.hProcess,target,&dir,sizeof(dir),&got);DWORD ignored;if(ok)ok=VirtualProtectEx(pi.hProcess,target,sizeof(dir),old,&ignored);
 }
 DWORD code=99;
 if(ok){ResumeThread(pi.hThread);ok=WaitForSingleObject(pi.hProcess,8000)==WAIT_OBJECT_0&&GetExitCodeProcess(pi.hProcess,&code);}
 if(!ok)TerminateProcess(pi.hProcess,99);
 CloseHandle(pi.hThread);CloseHandle(pi.hProcess);
 return ok&&(mode?code==0xc000007b:code==0);
}
void mainCRTStartup(void)
{
 if(wcsstr(GetCommandLineW(),L" child")){FILETIME time;GetSystemTimeAsFileTime(&time);ExitProcess(GetCurrentProcessId()&&time.dwHighDateTime?0:91);}
 check(trial(0),"resolve relocated table and added dependency outside SizeOfImage");
 check(trial(1),"reject inaccessible external import table before entry");
 check(trial(2),"reject table without an in-bounds terminator before entry");
 check(trial(3),"reject unallocated external import table before entry");
 check(trial(4),"reject truncated external import table before entry");
 check(trial(5),"reject guarded external import table before entry");
 check(trial(6),"reject reserved but uncommitted external import table before entry");
 check(trial(7),"validate the entire declared external import range");
 check(trial(8),"reject an in-image import directory exceeding SizeOfImage");
 check(!failures,"BATCH9D EXTENDED IMPORT REGRESSION PASS");ExitProcess(failures?1:0);
}
