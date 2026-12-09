/* Load source-built keyboard DLLs through the regular loader; win32k captures
 * their tables from the file rather than retaining pointers into this process. */
#include "user32_private.h"
#include <mime/kbd.h>

typedef struct LAYOUT_FILES {
    KBDTABLE_MULTI Multi;
    WCHAR Name[32];
    struct { ULONG64 File; ULONG TableOffset, MakerOffset; } Files[KBDTABLE_MULTI_MAX];
    ULONG Flags, OverrideType, OverrideSubtype;
} LAYOUT_FILES;

typedef struct LOADED_FILE { HMODULE Module; HANDLE File; ULONG Table, Maker; } LOADED_FILE;

static BOOL layout_file(PCWSTR name, LOADED_FILE *out)
{
    /* Registry layout values name a file in System32, never an arbitrary path. */
    if (!name || !name[0]) return FALSE;
    for (PCWSTR p = name; *p; p++) if (*p == L'/' || *p == L'\\' || *p == L':') return FALSE;
    WCHAR path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (!n || n + 1 + lstrlenW(name) >= MAX_PATH) return FALSE;
    path[n++] = L'\\';lstrcpyW(path+n, name);
    out->Module = LoadLibraryExW(path, nullptr, 0);
    if (!out->Module) return FALSE;
    const void *(*descriptor)(void) = (void *)GetProcAddress(out->Module, "KbdLayerDescriptor");
    const void *(*maker)(void) = (void *)GetProcAddress(out->Module, "KbdNlsLayerDescriptor");
    if (!descriptor) { FreeLibrary(out->Module);out->Module = nullptr;return FALSE; }
    ULONG_PTR table = (ULONG_PTR)descriptor(), base = (ULONG_PTR)out->Module;
    ULONG_PTR nls = maker ? (ULONG_PTR)maker() : 0;
    const IMAGE_DOS_HEADER *dos = (const void *)base;
    const IMAGE_NT_HEADERS *pe = (const void *)(base + dos->e_lfanew);
    ULONG image = pe->OptionalHeader.SizeOfImage;
    if (table < base || table - base >= image || (nls && (nls < base || nls - base >= image))) {
        FreeLibrary(out->Module);out->Module = nullptr;return FALSE;
    }
    out->Table = (ULONG)(table - base);out->Maker = nls ? (ULONG)(nls - base) : 0;
    out->File = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, 0, nullptr);
    if (out->File == INVALID_HANDLE_VALUE) { FreeLibrary(out->Module);out->Module = nullptr;return FALSE; }
    return TRUE;
}
static void close_layout(LOADED_FILE *f)
{
    if (f->Module) { CloseHandle(f->File);FreeLibrary(f->Module); }
}

HKL UserLoadKeyboardLayout(PCWSTR name, UINT flags)
{
    if (!name) { SetLastError(ERROR_INVALID_PARAMETER);return nullptr; }
    ULONG id = 0;
    for (int i = 0; i < 8; i++) {
        WCHAR c = name[i];ULONG d = c >= L'0' && c <= L'9' ? c-L'0' : (c|32)>=L'a' && (c|32)<=L'f' ? (c|32)-L'a'+10 : 16;
        if (d > 15) { SetLastError(ERROR_INVALID_PARAMETER);return nullptr; }
        id = id * 16 + d;
    }
    if (name[8] || !id || (flags & 0x1F00FC60)) { SetLastError(ERROR_INVALID_PARAMETER);return nullptr; }
    WCHAR path[160] = L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\Keyboard Layouts\\";
    lstrcatW(path,name);UNICODE_STRING keyname;RtlInitUnicodeString(&keyname,path);OBJECT_ATTRIBUTES oa;
    InitializeObjectAttributes(&oa,&keyname,OBJ_CASE_INSENSITIVE,nullptr,nullptr);HANDLE key;
    if (!NT_SUCCESS(NtOpenKey(&key,KEY_QUERY_VALUE,&oa))) { SetLastError(ERROR_FILE_NOT_FOUND);return nullptr; }
    struct { ULONG Title,Type,Length;WCHAR Text[256]; } value = {};
    UNICODE_STRING vn;RtlInitUnicodeString(&vn,L"Layout File");ULONG need;
    NTSTATUS status = NtQueryValueKey(key,&vn,2,&value,sizeof(value),&need);NtClose(key);
    if (!NT_SUCCESS(status) || value.Type != REG_SZ || value.Length < 2 || value.Length > sizeof(value.Text) || (value.Length&1)) {
        SetLastError(ERROR_INVALID_DATA);return nullptr;
    }
    value.Text[255]=0;
    HKL hkl=(HKL)(LONG_PTR)(LONG)((id&0xffff) | ((id>>16 ? 0xf000u | ((id>>16)&0xfff) : id&0xffff)<<16));
    LOADED_FILE primary = {}, extras[KBDTABLE_MULTI_MAX] = {};
    if (!layout_file(value.Text,&primary)) { SetLastError(ERROR_FILE_NOT_FOUND);return nullptr; }
    LAYOUT_FILES files = {};
    BOOL (WINAPI *multi)(KBDTABLE_MULTI *) = (void *)GetProcAddress(primary.Module,"KbdLayerMultiDescriptor");
    if (multi && multi(&files.Multi)) {
        if (files.Multi.nTables>KBDTABLE_MULTI_MAX) files.Multi.nTables=KBDTABLE_MULTI_MAX;
        for (UINT i=0;i<files.Multi.nTables;i++) {
            files.Multi.aKbdTables[i].wszDllName[31]=0;
            if (layout_file(files.Multi.aKbdTables[i].wszDllName,&extras[i])) {
                files.Files[i].File=(ULONG_PTR)extras[i].File;
                files.Files[i].TableOffset=extras[i].Table;files.Files[i].MakerOffset=extras[i].Maker;
            }
        }
    }
    BOOL (WINAPI *real)(HANDLE,WCHAR *,const CLIENTKEYBOARDTYPE *,void *)=(void *)GetProcAddress(primary.Module,"KbdLayerRealDllFile");
    WCHAR realname[256]={};
    if (real && real(hkl,realname,nullptr,nullptr)) {
        LOADED_FILE replacement={};realname[255]=0;
        if (layout_file(realname,&replacement)) { close_layout(&primary);primary=replacement; }
    }
    /* The port configuration can pin a layout's table choice independently of the
     * keyboard that last typed. It belongs to the guest installation. */
    RtlInitUnicodeString(&keyname,L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\i8042prt\\Parameters");
    InitializeObjectAttributes(&oa,&keyname,OBJ_CASE_INSENSITIVE,nullptr,nullptr);
    if(NT_SUCCESS(NtOpenKey(&key,KEY_QUERY_VALUE,&oa))){
        const WCHAR*names[]={L"OverrideKeyboardType",L"OverrideKeyboardSubtype"};
        ULONG*outputs[]={&files.OverrideType,&files.OverrideSubtype};
        for(int i=0;i<2;i++){struct{ULONG Title,Type,Length,Data;}d={};RtlInitUnicodeString(&vn,names[i]);
            if(NT_SUCCESS(NtQueryValueKey(key,&vn,2,&d,sizeof(d),&need))&&d.Type==REG_DWORD&&d.Length==4)*outputs[i]=d.Data;}
        NtClose(key);
    }
    UNICODE_STRING layout;RtlInitUnicodeString(&layout,name);
    HKL result=NtUserLoadKeyboardLayoutEx(primary.File,primary.Table,primary.Maker,&files,nullptr,&layout,hkl,flags);
    for (UINT i=0;i<KBDTABLE_MULTI_MAX;i++) close_layout(&extras[i]);close_layout(&primary);
    if (!result) SetLastError(ERROR_INVALID_DATA);
    return result;
}
