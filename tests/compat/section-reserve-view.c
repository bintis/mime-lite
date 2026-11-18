#include <mime/win32/winbase.h>
#include <mime/ntrtl.h>

typedef NTSTATUS(NTAPI *PFN_NtCreateSection)(PHANDLE, ACCESS_MASK, PVOID, PLARGE_INTEGER, ULONG, ULONG, HANDLE);
typedef NTSTATUS(NTAPI *PFN_NtMapViewOfSection)(HANDLE, HANDLE, PVOID *, ULONG_PTR, SIZE_T, PLARGE_INTEGER, PSIZE_T,
                                                ULONG, ULONG, ULONG);
typedef NTSTATUS(NTAPI *PFN_NtClose)(HANDLE);

#ifndef SEC_RESERVE
#define SEC_RESERVE 0x04000000
#endif
#ifndef SEC_COMMIT
#define SEC_COMMIT 0x08000000
#endif
#ifndef STATUS_INVALID_VIEW_SIZE
#define STATUS_INVALID_VIEW_SIZE ((NTSTATUS)0xC000001FL)
#endif

static unsigned failures;

static void check(BOOL ok, const char *text)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, text, lstrlenA(text), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

void mainCRTStartup(void)
{
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    PFN_NtCreateSection pNtCreateSection = (PFN_NtCreateSection)GetProcAddress(nt, "NtCreateSection");
    PFN_NtMapViewOfSection pNtMapViewOfSection = (PFN_NtMapViewOfSection)GetProcAddress(nt, "NtMapViewOfSection");
    PFN_NtClose pNtClose = (PFN_NtClose)GetProcAddress(nt, "NtClose");
    check(pNtCreateSection && pNtMapViewOfSection && pNtClose, "resolved ntdll section APIs");

    wchar_t dir[MAX_PATH], path[MAX_PATH];
    DWORD dlen = GetTempPathW(MAX_PATH, dir);
    check(dlen > 0 && dlen < MAX_PATH - 32, "GetTempPathW");
    lstrcpyW(path, dir);
    lstrcatW(path, L"sec-reserve-view.tmp");
    DeleteFileW(path);

    HANDLE hf = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(hf != INVALID_HANDLE_VALUE, "CreateFileW temp file");

    BYTE init_buf[8192];
    for (unsigned i = 0; i < sizeof(init_buf); i++)
        init_buf[i] = (BYTE)((i & 0xFF) ^ 0x33);
    DWORD wr = 0;
    check(WriteFile(hf, init_buf, sizeof(init_buf), &wr, nullptr) && wr == sizeof(init_buf),
          "WriteFile initial 8 KiB");

    /* 1. SEC_RESERVE file section (MaximumSize=NULL -> 8 KiB) + MEM_RESERVE view of 128 KiB */
    HANDLE sec = nullptr;
    NTSTATUS st = pNtCreateSection(&sec, SECTION_MAP_READ | SECTION_MAP_WRITE, nullptr, nullptr, PAGE_READWRITE,
                                   SEC_RESERVE, hf);
    check(st == 0 && sec != nullptr, "NtCreateSection(SEC_RESERVE, NULL max, 8 KiB file)");

    PVOID base = nullptr;
    SIZE_T vs = 0x20000;
    st = pNtMapViewOfSection(sec, (HANDLE)(LONG_PTR)-1, &base, 0, 0, nullptr, &vs, 2 /* ViewUnmap */, MEM_RESERVE,
                             PAGE_READWRITE);
    check(st == 0 && base != nullptr && vs == 0x20000,
          "NtMapViewOfSection(MEM_RESERVE, 128 KiB > 8 KiB file)");

    if (st == 0 && base) {
        volatile BYTE *bytes = (volatile BYTE *)base;
        check(bytes[0] == init_buf[0] && bytes[4096] == init_buf[4096] && bytes[8191] == init_buf[8191],
              "Initial file pages in MEM_RESERVE view are readable");

        MEMORY_BASIC_INFORMATION mbi = {};
        check(VirtualQuery((BYTE *)base + 8192, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_RESERVE &&
                  mbi.Type == MEM_MAPPED,
              "Tail beyond initial file size reports MEM_RESERVE | MEM_MAPPED");

        /* 2. Extend file via WriteFile at offset 8192, commit via VirtualAlloc(MEM_COMMIT), and read */
        BYTE page2[4096];
        for (unsigned i = 0; i < sizeof(page2); i++)
            page2[i] = 0x5A;
        LARGE_INTEGER off = {.QuadPart = 8192};
        check(SetFilePointerEx(hf, off, nullptr, FILE_BEGIN) && WriteFile(hf, page2, sizeof(page2), &wr, nullptr) &&
                  wr == sizeof(page2),
              "Extend file with WriteFile at 8192");

        LPVOID c2 = VirtualAlloc((BYTE *)base + 8192, 4096, MEM_COMMIT, PAGE_READONLY);
        check(c2 == (BYTE *)base + 8192, "VirtualAlloc(MEM_COMMIT, PAGE_READONLY) on extended page");
        check(VirtualQuery((BYTE *)base + 8192, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_COMMIT,
              "Committed tail page reports MEM_COMMIT");
        check(bytes[8192] == 0x5A && bytes[12287] == 0x5A,
              "Committed tail page reflects WriteFile growth");

        /* 3. Commit another page writable, write through view, flush, and read back from file handle */
        LPVOID c3 = VirtualAlloc((BYTE *)base + 12288, 4096, MEM_COMMIT, PAGE_READWRITE);
        check(c3 == (BYTE *)base + 12288, "VirtualAlloc(MEM_COMMIT, PAGE_READWRITE) on page 3");
        for (unsigned i = 0; i < 4096; i++)
            bytes[12288 + i] = 0x7C;
        check(FlushViewOfFile((BYTE *)base + 12288, 4096), "FlushViewOfFile on extended page");

        BYTE rb[4096] = {};
        DWORD rd = 0;
        off.QuadPart = 12288;
        check(SetFilePointerEx(hf, off, nullptr, FILE_BEGIN) && ReadFile(hf, rb, sizeof(rb), &rd, nullptr) &&
                  rd == sizeof(rb) && rb[0] == 0x7C && rb[4095] == 0x7C,
              "Write through committed extended view reaches file");

        UnmapViewOfFile(base);
    }
    if (sec)
        pNtClose(sec);

    /* 4. SEC_COMMIT without MEM_RESERVE must still fail with STATUS_INVALID_VIEW_SIZE when ViewSize > FileSize */
    HANDLE sec_commit = nullptr;
    st = pNtCreateSection(&sec_commit, SECTION_MAP_READ, nullptr, nullptr, PAGE_READONLY, SEC_COMMIT, hf);
    check(st == 0 && sec_commit != nullptr, "NtCreateSection(SEC_COMMIT) succeeds");
    if (sec_commit) {
        PVOID b2 = nullptr;
        SIZE_T vs2 = 0x20000;
        NTSTATUS st2 = pNtMapViewOfSection(sec_commit, (HANDLE)(LONG_PTR)-1, &b2, 0, 0, nullptr, &vs2, 2, 0, PAGE_READONLY);
        check(st2 == STATUS_INVALID_VIEW_SIZE, "SEC_COMMIT without MEM_RESERVE rejects ViewSize > SectionSize");
        if (b2)
            UnmapViewOfFile(b2);
        pNtClose(sec_commit);
    }

    /* 5. Pagefile SEC_RESERVE reserves until VirtualAlloc(MEM_COMMIT) */
    HANDLE psec = nullptr;
    LARGE_INTEGER pmax = {.QuadPart = 0x10000};
    st = pNtCreateSection(&psec, SECTION_MAP_READ | SECTION_MAP_WRITE, nullptr, &pmax, PAGE_READWRITE, SEC_RESERVE,
                          nullptr);
    check(st == 0 && psec != nullptr, "NtCreateSection(SEC_RESERVE, pagefile) succeeds");
    if (psec) {
        PVOID pb = nullptr;
        SIZE_T pvs = 0x10000;
        st = pNtMapViewOfSection(psec, (HANDLE)(LONG_PTR)-1, &pb, 0, 0, nullptr, &pvs, 2, 0, PAGE_READWRITE);
        check(st == 0 && pb != nullptr && pvs == 0x10000, "Map pagefile SEC_RESERVE succeeds");
        if (pb) {
            MEMORY_BASIC_INFORMATION mbi = {};
            check(VirtualQuery(pb, &mbi, sizeof(mbi)) == sizeof(mbi) && mbi.State == MEM_RESERVE,
                  "Pagefile SEC_RESERVE view initially MEM_RESERVE");
            check(VirtualAlloc(pb, 4096, MEM_COMMIT, PAGE_READWRITE) == pb,
                  "VirtualAlloc(MEM_COMMIT) commits pagefile SEC_RESERVE page");
            *(volatile DWORD *)pb = 0xDEADBEEFu;
            check(*(volatile DWORD *)pb == 0xDEADBEEFu, "Committed pagefile SEC_RESERVE page is writable");
            UnmapViewOfFile(pb);
        }
        pNtClose(psec);
    }

    CloseHandle(hf);
    DeleteFileW(path);
    if (!failures)
        check(TRUE, "REGRESSION PASS section-reserve-view");
    ExitProcess(failures ? 1 : 0);
}
