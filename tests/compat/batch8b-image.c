#include <mime/win32/winbase.h>
#include <mime/ntapi.h>
#undef memset
void *memset(void *p,int c,SIZE_T n){volatile UCHAR *b=p;for(SIZE_T i=0;i<n;i++)b[i]=(UCHAR)c;return p;}
static unsigned failures;
static void check(BOOL ok,const char *label){DWORD w;WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0);WriteFile(GetStdHandle((DWORD)-11),label,lstrlenA(label),&w,0);WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0);failures+=!ok;}
static UCHAR bytes[0x1400];
static void image(BOOL code){
 memset(bytes,0,sizeof(bytes));IMAGE_DOS_HEADER *dos=(void*)bytes;dos->e_magic=IMAGE_DOS_SIGNATURE;dos->e_lfanew=0x80;
#ifdef _WIN64
 IMAGE_NT_HEADERS64 *nt=(void*)(bytes+0x80);nt->FileHeader.Machine=IMAGE_FILE_MACHINE_AMD64;nt->OptionalHeader.Magic=IMAGE_NT_OPTIONAL_HDR64_MAGIC;
#else
 IMAGE_NT_HEADERS32 *nt=(void*)(bytes+0x80);nt->FileHeader.Machine=IMAGE_FILE_MACHINE_I386;nt->OptionalHeader.Magic=IMAGE_NT_OPTIONAL_HDR32_MAGIC;
#endif
 nt->Signature=IMAGE_NT_SIGNATURE;nt->FileHeader.NumberOfSections=3;nt->FileHeader.SizeOfOptionalHeader=sizeof(nt->OptionalHeader);nt->FileHeader.Characteristics=IMAGE_FILE_DLL|IMAGE_FILE_EXECUTABLE_IMAGE;
 nt->OptionalHeader.ImageBase=0x17000000;nt->OptionalHeader.SectionAlignment=0x1000;nt->OptionalHeader.FileAlignment=0x200;nt->OptionalHeader.SizeOfImage=0x4000;nt->OptionalHeader.SizeOfHeaders=0x400;
 nt->OptionalHeader.MajorSubsystemVersion=6;nt->OptionalHeader.Subsystem=3;nt->OptionalHeader.NumberOfRvaAndSizes=16;
 IMAGE_SECTION_HEADER *sec=IMAGE_FIRST_SECTION(nt);
 sec[0].VirtualAddress=0x1000;sec[0].Misc.VirtualSize=0x101;sec[0].SizeOfRawData=0x600;sec[0].PointerToRawData=0x400;sec[0].Characteristics=IMAGE_SCN_MEM_READ|(code?IMAGE_SCN_MEM_EXECUTE:0);
 sec[1].VirtualAddress=0x2000;sec[1].Misc.VirtualSize=0x1000;sec[1].Characteristics=IMAGE_SCN_MEM_READ|IMAGE_SCN_MEM_WRITE;
 sec[2].VirtualAddress=0x3000;sec[2].Misc.VirtualSize=0x100;sec[2].SizeOfRawData=0x800;sec[2].PointerToRawData=0xa00;sec[2].Characteristics=IMAGE_SCN_MEM_READ|IMAGE_SCN_MEM_WRITE;
 for(unsigned i=0x400;i<0xa00;i++)bytes[i]=0x5a;for(unsigned i=0xa00;i<0x1200;i++)bytes[i]=0x6b;
 WCHAR path[MAX_PATH];GetTempPathW(MAX_PATH,path);lstrcatW(path,code?L"b8-code.dll":L"b8-resource.dll");
 HANDLE f=CreateFileW(path,GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ,0,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,0);DWORD n;
 check(f!=INVALID_HANDLE_VALUE&&WriteFile(f,bytes,sizeof(bytes),&n,0),"synthetic PE fixture");HANDLE secobj=0;
 NTSTATUS st=NtCreateSection(&secobj,SECTION_ALL_ACCESS,0,0,PAGE_READONLY,SEC_IMAGE,f);check(NT_SUCCESS(st),"SEC_IMAGE create");
 if(NT_SUCCESS(st)){
  SECTION_IMAGE_INFORMATION info={0};st=NtQuerySection(secobj,1 /* SectionImageInformation */,&info,sizeof(info),0);check(NT_SUCCESS(st)&&info.ImageContainsCode==code,"ImageContainsCode reflects executable section");
  void *a=0,*b=0;SIZE_T size=0;st=NtMapViewOfSection(secobj,NtCurrentProcess(),&a,0,0,0,&size,ViewUnmap,0,PAGE_READONLY);check(NT_SUCCESS(st)&&a,"first image mapping");
  if(NT_SUCCESS(st)&&a){volatile UCHAR *v=a;check(v[0x1100]==0x5a&&v[0x1101]==0x5a&&v[0x15ff]==0x5a,"raw tail beyond VirtualSize");check(v[0x1600]==0&&v[0x1fff]==0&&v[0x2000]==0&&v[0x2fff]==0,"aligned zero fill and bss");check(v[0x3101]==0x6b&&v[0x37ff]==0x6b&&v[0x3800]==0,"raw offsets after bss gap");
   size=0;st=NtMapViewOfSection(secobj,NtCurrentProcess(),&b,0,0,0,&size,ViewUnmap,0,PAGE_READONLY);check(NT_SUCCESS(st)&&b&&b!=a,"preferred-base conflict fallback");if(b){check(((UCHAR*)b)[0x15ff]==0x5a,"fallback raw tail");NtUnmapViewOfSection(NtCurrentProcess(),b);}NtUnmapViewOfSection(NtCurrentProcess(),a);
  }NtClose(secobj);
 }
 CloseHandle(f);DeleteFileW(path);
}
static void exited(void){
 WCHAR exe[MAX_PATH];GetModuleFileNameW(0,exe,MAX_PATH);STARTUPINFOW si={.cb=sizeof(si)};PROCESS_INFORMATION pi={0};
 check(CreateProcessW(exe,0,0,0,FALSE,CREATE_SUSPENDED,0,0,&si,&pi),"suspended child");if(!pi.hProcess)return;
 check(TerminateProcess(pi.hProcess,0)&&WaitForSingleObject(pi.hProcess,5000)==WAIT_OBJECT_0,"child exits");
 void *base=0;SIZE_T size=4096;NTSTATUS st=NtAllocateVirtualMemory(pi.hProcess,&base,0,&size,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
 check(st==STATUS_PROCESS_IS_TERMINATING&&!base,"allocation after exit rejected");MEMORY_BASIC_INFORMATION mbi;SIZE_T got=0;
 st=NtQueryVirtualMemory(pi.hProcess,(void*)0x10000,MemoryBasicInformation,&mbi,sizeof(mbi),&got);check(st==STATUS_PROCESS_IS_TERMINATING,"query after exit rejected");
 HANDLE section=0;LARGE_INTEGER max={.QuadPart=4096};st=NtCreateSection(&section,SECTION_ALL_ACCESS,0,&max,PAGE_READWRITE,SEC_COMMIT,0);check(NT_SUCCESS(st),"data section");
 if(section){base=0;size=0;st=NtMapViewOfSection(section,pi.hProcess,&base,0,0,0,&size,ViewUnmap,0,PAGE_READWRITE);check(st==STATUS_PROCESS_IS_TERMINATING&&!base,"view after exit rejected");NtClose(section);}CloseHandle(pi.hThread);CloseHandle(pi.hProcess);
}
void mainCRTStartup(void){image(FALSE);image(TRUE);exited();check(!failures,"REGRESSION PASS");ExitProcess(!!failures);}
