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
  }
  RegDeleteTreeW(HKEY_LOCAL_MACHINE, key);
  if (m)
    FreeLibrary(m);
  check(!failures, "BATCH9F TDH REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
