#include <mime/win32/objbase.h>
#include <mime/win32/winbase.h>
static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
typedef struct {
  USHORT Size, HeaderType, Flags, EventProperty;
  ULONG ThreadId, ProcessId;
  LONGLONG TimeStamp;
  GUID ProviderId;
  USHORT Id;
  UCHAR Version, Channel, Level, Opcode;
  USHORT Task;
  ULONGLONG Keyword;
  ULONG64 ProcessorTime;
  GUID ActivityId;
  ULONG BufferContext;
  USHORT ExtendedDataCount, UserDataLength;
  PVOID ExtendedData, UserData, UserContext;
} EVENT;
typedef struct {
  ULONGLONG Name;
  ULONG Index, Reserved;
} PROPERTY;
typedef ULONG(WINAPI *GET)(void *, ULONG, void *, ULONG, PROPERTY *, ULONG,
                           BYTE *);
typedef ULONG(WINAPI *GET_SIZE)(void *, ULONG, void *, ULONG, PROPERTY *,
                                ULONG *);
void mainCRTStartup(void) {
  HMODULE m = LoadLibraryW(L"tdh.dll");
  GET get = m ? (GET)GetProcAddress(m, "TdhGetProperty") : 0;
  GET_SIZE size = m ? (GET_SIZE)GetProcAddress(m, "TdhGetPropertySize") : 0;
  check(get && size, "TDH property exports");
  WCHAR file[1024];
  GetModuleFileNameW(0, file, 1024);
  WCHAR *p = file + lstrlenW(file);
  while (p > file && p[-1] != L'\\')
    p--;
#ifdef _WIN64
  lstrcpyW(p, L"tdh-fixture-x64.dll");
#else
  lstrcpyW(p, L"tdh-fixture-x86.dll");
#endif
  const WCHAR *key = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\WINEVT\\Pu"
                     L"blishers\\{44332211-6655-8877-9900-112233445566}";
  HKEY k = 0;
  check(RegCreateKeyExW(HKEY_LOCAL_MACHINE, key, 0, 0, 0, KEY_ALL_ACCESS, 0, &k,
                        0) == 0,
        "register disposable publisher");
  if (k) {
    RegSetValueExW(k, L"ResourceFileName", 0, REG_SZ, (BYTE *)file,
                   (lstrlenW(file) + 1) * 2);
    RegCloseKey(k);
  }
  BYTE data[] = {0x78, 0x56, 0x34, 0x12, 'h', 0, 'e', 0, 'l', 0,
                 'l',  0,    'o',  0,    0,   0, 'x', 0, 0,   0,
                 'l',  0,    'o',  0,    'n', 0, 'g', 0, 0,   0};
  EVENT e = {.Size = 80,
             .ProviderId = {0x44332211,
                            0x6655,
                            0x8877,
                            {0x99, 0, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66}},
             .Id = 7,
             .Version = 1,
             .UserDataLength = sizeof(data),
             .UserData = data};
  PROPERTY count = {(ULONG_PTR)L"Count", 0xffffffff, 0},
           text = {(ULONG_PTR)L"Text", 0xffffffff, 0};
  if (get && size) {
    ULONG n = 0, v = 0;
    check(!size(&e, 0, 0, 1, &count, &n) && n == 4,
          "fixed scalar property size");
    check(!get(&e, 0, 0, 1, &count, 4, (BYTE *)&v) && v == 0x12345678,
          "fixed scalar property value");
    check(!size(&e, 0, 0, 1, &text, &n) && n == 12, "UTF16 property size");
    WCHAR out[16];
    check(!get(&e, 0, 0, 1, &text, sizeof(out), (BYTE *)out) &&
              !lstrcmpW(out, L"hello"),
          "UTF16 property content");
    v = 0x99887766;
    check(get(&e, 0, 0, 1, &text, 4, (BYTE *)&v) == ERROR_INSUFFICIENT_BUFFER &&
              v == 0x99887766,
          "short output preserved");
    PROPERTY names = {(ULONG_PTR)L"Names", 0xffffffff, 0};
    check(!size(&e, 0, 0, 1, &names, &n) && n == 14,
          "variable string array total size");
    names.Index = 1;
    check(!size(&e, 0, 0, 1, &names, &n) && n == 10,
          "array index selects variable-sized element");
    check(!get(&e, 0, 0, 1, &names, sizeof(out), (BYTE *)out) &&
              !lstrcmpW(out, L"long"),
          "array element content");
    names.Index = 2;
    check(size(&e, 0, 0, 1, &names, &n) == ERROR_INVALID_PARAMETER,
          "array index beyond count rejected");
    e.UserDataLength = 6;
    check(size(&e, 0, 0, 1, &text, &n) == ERROR_NOT_FOUND,
          "truncated event rejected");
    e.UserDataLength = sizeof(data);
    e.UserData = 0;
    check(size(&e, 0, 0, 1, &text, &n) == ERROR_NOT_FOUND,
          "null payload rejected");
    e.UserData = data;
    e.Version = 2;
    check(size(&e, 0, 0, 1, &text, &n) == ERROR_NOT_FOUND,
          "unknown version rejected");
    check(size(0, 0, 0, 1, &text, &n) == ERROR_INVALID_PARAMETER,
          "null event rejected");

    /* Full 4af7f8eb Event Id=8 matrix: TDH input types 1..21, pointer 32/64, dynamic binary, dynamic count, zero-length array */
    for (int is32 = 0; is32 < 2; is32++) {
      BYTE payload[256];
      ULONG pos = 0;
      /* 1: UStr "hi\0" (6B) */
      payload[pos++]='h'; payload[pos++]=0; payload[pos++]='i'; payload[pos++]=0; payload[pos++]=0; payload[pos++]=0;
      /* 2: AStr "ab\0" (3B) */
      payload[pos++]='a'; payload[pos++]='b'; payload[pos++]=0;
      /* 3: I8 (-5), 4: U8 (0xAA) */
      payload[pos++]=(BYTE)-5; payload[pos++]=0xAA;
      /* 5: I16 (-1234), 6: U16 (0xBEEF) */
      SHORT i16 = -1234; USHORT u16 = 0xBEEF;
      memcpy(payload+pos, &i16, 2); pos += 2;
      memcpy(payload+pos, &u16, 2); pos += 2;
      /* 7: I32 (-99999), 8: U32 (0xCAFEBABE) */
      LONG i32 = -99999; ULONG u32 = 0xCAFEBABEu;
      memcpy(payload+pos, &i32, 4); pos += 4;
      memcpy(payload+pos, &u32, 4); pos += 4;
      /* 9: I64, 10: U64 */
      LONGLONG i64 = -0x112233445566LL; ULONGLONG u64 = 0x0102030405060708ULL;
      memcpy(payload+pos, &i64, 8); pos += 8;
      memcpy(payload+pos, &u64, 8); pos += 8;
      /* 11: F32 (4B), 12: F64 (8B), 13: Bool (4B) */
      ULONG f32 = 0x3FC00000u; ULONGLONG f64 = 0x4008000000000000ULL; ULONG bval = 1;
      memcpy(payload+pos, &f32, 4); pos += 4;
      memcpy(payload+pos, &f64, 8); pos += 8;
      memcpy(payload+pos, &bval, 4); pos += 4;
      /* 13->14: BinLen=3 (U16) + Bin {0xDE,0xAD,0x77} */
      USHORT blen = 3;
      memcpy(payload+pos, &blen, 2); pos += 2;
      payload[pos++]=0xDE; payload[pos++]=0xAD; payload[pos++]=0x77;
      /* 15: GuidVal (16B) */
      GUID gval = {0xAABBCCDDu, 0x1122, 0x3344, {1,2,3,4,5,6,7,8}};
      memcpy(payload+pos, &gval, 16); pos += 16;
      /* 16: PtrVal (4B when 32-bit header, 8B when 64-bit header) */
      if (is32) {
        ULONG p32 = 0x12345678u;
        memcpy(payload+pos, &p32, 4); pos += 4;
      } else {
        ULONGLONG p64 = 0x1122334455667788ULL;
        memcpy(payload+pos, &p64, 8); pos += 8;
      }
      /* 17: FtVal (8B), 18: StVal (16B) */
      ULONGLONG ft = 134000000000000000ULL;
      USHORT st[8] = {2026, 12, 0, 6, 9, 0, 0, 0};
      memcpy(payload+pos, &ft, 8); pos += 8;
      memcpy(payload+pos, st, 16); pos += 16;
      /* 19: SidVal (S-1-5-18 = 12 bytes: rev=1, subauth=1) */
      BYTE sid[12] = {1, 1, 0, 0, 0, 0, 0, 5, 18, 0, 0, 0};
      memcpy(payload+pos, sid, 12); pos += 12;
      /* 20: Hex32 (4B), 21: Hex64 (8B) */
      ULONG h32 = 0xFACEB00Cu; ULONGLONG h64 = 0xFEEDFACECAFEBEEFULL;
      memcpy(payload+pos, &h32, 4); pos += 4;
      memcpy(payload+pos, &h64, 8); pos += 8;
      /* 22->23: DynCnt=2 + DynArr[2] = {0x1111, 0x2222} */
      payload[pos++] = 2;
      USHORT da[2] = {0x1111, 0x2222};
      memcpy(payload+pos, da, 4); pos += 4;
      /* 24->25: ZeroCnt=0 + ZeroArr (0 bytes!) */
      payload[pos++] = 0;
      /* 26: Tail = 0x99887766 */
      ULONG tail = 0x99887766u;
      memcpy(payload+pos, &tail, 4); pos += 4;

      EVENT e8 = {.Size = 80, .Flags = (USHORT)(is32 ? 0x0020 /* EVENT_HEADER_FLAG_32_BIT_HEADER */ : 0x0040),
                  .ProviderId = e.ProviderId, .Id = 8, .Version = 1,
                  .UserDataLength = (USHORT)pos, .UserData = payload};

      BYTE buf[32];
      PROPERTY p_astr = {(ULONG_PTR)L"AStr", 0xffffffff, 0};
      check(!size(&e8, 0, 0, 1, &p_astr, &n) && n == 3 && !get(&e8, 0, 0, 1, &p_astr, 3, buf) && !memcmp(buf, "ab", 3),
            "TDH type 2 AnsiString");
      PROPERTY p_bin = {(ULONG_PTR)L"Bin", 0xffffffff, 0};
      check(!size(&e8, 0, 0, 1, &p_bin, &n) && n == 3 && !get(&e8, 0, 0, 1, &p_bin, 3, buf) && buf[0]==0xDE && buf[2]==0x77,
            "TDH type 14 dynamic-length Binary");
      PROPERTY p_guid = {(ULONG_PTR)L"GuidVal", 0xffffffff, 0};
      check(!size(&e8, 0, 0, 1, &p_guid, &n) && n == 16 && !get(&e8, 0, 0, 1, &p_guid, 16, buf) && !memcmp(buf, &gval, 16),
            "TDH type 15 GUID");
      PROPERTY p_ptr = {(ULONG_PTR)L"PtrVal", 0xffffffff, 0};
      check(!size(&e8, 0, 0, 1, &p_ptr, &n) && n == (ULONG)(is32 ? 4 : 8) && !get(&e8, 0, 0, 1, &p_ptr, n, buf),
            is32 ? "TDH type 16 Pointer 32-bit" : "TDH type 16 Pointer 64-bit");
      PROPERTY p_ft = {(ULONG_PTR)L"FtVal", 0xffffffff, 0};
      ULONGLONG got_ft = 0;
      check(!size(&e8, 0, 0, 1, &p_ft, &n) && n == 8 && !get(&e8, 0, 0, 1, &p_ft, 8, (BYTE *)&got_ft) && got_ft == ft,
            "TDH type 17 FILETIME");
      PROPERTY p_st = {(ULONG_PTR)L"StVal", 0xffffffff, 0};
      check(!size(&e8, 0, 0, 1, &p_st, &n) && n == 16 && !get(&e8, 0, 0, 1, &p_st, 16, buf) && !memcmp(buf, st, 16),
            "TDH type 18 SYSTEMTIME");
      PROPERTY p_sid = {(ULONG_PTR)L"SidVal", 0xffffffff, 0};
      check(!size(&e8, 0, 0, 1, &p_sid, &n) && n == 12 && !get(&e8, 0, 0, 1, &p_sid, 12, buf) && !memcmp(buf, sid, 12),
            "TDH type 19 SID");
      PROPERTY p_h64 = {(ULONG_PTR)L"Hex64", 0xffffffff, 0};
      ULONGLONG got_h64 = 0;
      check(!size(&e8, 0, 0, 1, &p_h64, &n) && n == 8 && !get(&e8, 0, 0, 1, &p_h64, 8, (BYTE *)&got_h64) && got_h64 == h64,
            "TDH type 21 HexInt64");
      PROPERTY p_dyn = {(ULONG_PTR)L"DynArr", 1, 0};
      USHORT got_d1 = 0;
      check(!size(&e8, 0, 0, 1, &p_dyn, &n) && n == 2 && !get(&e8, 0, 0, 1, &p_dyn, 2, (BYTE *)&got_d1) && got_d1 == 0x2222,
            "TDH dynamic-count array element [1]");
      PROPERTY p_z0 = {(ULONG_PTR)L"ZeroArr", 0xffffffff, 0};
      check(!size(&e8, 0, 0, 1, &p_z0, &n) && n == 0, "TDH zero-length array total size is 0");
      p_z0.Index = 0;
      check(size(&e8, 0, 0, 1, &p_z0, &n) == ERROR_INVALID_PARAMETER, "TDH zero-length array [0] rejected");
      PROPERTY p_tail = {(ULONG_PTR)L"Tail", 0xffffffff, 0};
      ULONG got_tail = 0;
      check(!size(&e8, 0, 0, 1, &p_tail, &n) && n == 4 && !get(&e8, 0, 0, 1, &p_tail, 4, (BYTE *)&got_tail) && got_tail == tail,
            "TDH property after zero-length array parsed at exact offset");
    }
  }
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, key);
  if (m)
    FreeLibrary(m);
  check(!failures, "BATCH9F TDH REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
