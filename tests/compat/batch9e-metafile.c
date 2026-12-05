#include <mime/win32/commctrl.h>
#include <mime/win32/gdiplus.h>
#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
static unsigned failures;
static void check(BOOL ok, const char *s) {
  HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
  WriteFile(o, ok ? "PASS " : "FAIL ", 5, 0, 0);
  WriteFile(o, s, lstrlenA(s), 0, 0);
  WriteFile(o, "\r\n", 2, 0, 0);
  failures += !ok;
}
static void save(const WCHAR *path, const void *buf, DWORD n) {
  HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
  DWORD done = 0;
  check(f != INVALID_HANDLE_VALUE && WriteFile(f, buf, n, &done, 0) &&
            done == n,
        "write controlled metafile");
  if (f != INVALID_HANDLE_VALUE)
    CloseHandle(f);
}
void mainCRTStartup(void) {
  HMODULE cc = LoadLibraryW(L"comctl32.dll");
  typedef HRESULT(WINAPI * VER)(DLLVERSIONINFO *);
  VER version = cc ? (VER)GetProcAddress(cc, "DllGetVersion") : 0;
  DLLVERSIONINFO2 v = {.info1 = {.cbSize = sizeof(v)}};
  check(version && version(&v.info1) == S_OK && v.info1.dwMajorVersion == 6 &&
            v.info1.dwMinorVersion == 16 && v.info1.dwBuildNumber == 10586 &&
            v.ullVersion == (((ULONGLONG)6 << 48) | ((ULONGLONG)16 << 32) |
                             ((ULONGLONG)10586 << 16) | 9457),
        "comctl version full ABI");
  v.info1.cbSize = sizeof(v) - 1;
  check(version && version(&v.info1) == E_INVALIDARG,
        "comctl version invalid length");
  if (cc)
    FreeLibrary(cc);
  GdiplusStartupInput input = {1};
  ULONG_PTR token = 0;
  check(GdiplusStartup(&token, &input, 0) == Ok, "GDI+ startup");
  HDC dc = CreateCompatibleDC(0);
  RECT frame = {0, 0, 1600, 1600};
  HDC rec = CreateEnhMetaFileW(dc, 0, &frame, L"Batch9\0Metafile\0\0");
  check(rec != 0, "create EMF recording");
  if (rec) {
    HBRUSH brush = CreateSolidBrush(RGB(20, 90, 180));
    HGDIOBJ old = SelectObject(rec, brush);
    Rectangle(rec, 0, 0, 32, 32);
    SelectObject(rec, old);
    DeleteObject(brush);
    HENHMETAFILE emf = CloseEnhMetaFile(rec);
    DWORD bytes = GetEnhMetaFileBits(emf, 0, 0);
    BYTE *bits = HeapAlloc(GetProcessHeap(), 0, bytes);
    check(bytes > 108 && bits && GetEnhMetaFileBits(emf, bytes, bits) == bytes,
          "EMF fixture bits");
    MetafileHeader head = {0};
    check(GdipGetMetafileHeaderFromEmf(emf, &head) == Ok &&
              head.EmfHeader.nSize == 88,
          "handle header uses fixed 88-byte shape");
    GpMetafile *meta = 0;
    check(GdipCreateMetafileFromEmf(emf, FALSE, &meta) == Ok && meta,
          "load EMF handle");
    if (meta) {
      check(GdipPlayMetafileRecord(meta, EmfPlusRecordTypeClear, 0, 0, 0) ==
                InvalidParameter,
            "record outside enumeration rejected");
      GpGraphics *g = 0;
      GpMetafile *converted = 0;
      BOOL failed = TRUE;
      if (GdipCreateFromHDC(dc, &g) == Ok) {
        GpStatus status = GdipConvertToEmfPlus(
            g, meta, &failed, EmfTypeEmfPlusOnly, L"converted", &converted);
        check(status == Ok && converted && !failed,
              "conversion failure flag clear on success");
        if (converted)
          GdipDisposeImage((GpImage *)converted);
        GdipDeleteGraphics(g);
      }
      GdipDisposeImage((GpImage *)meta);
    }
    if (bits && bytes > 20) {
      WCHAR temp[1024], file[1024];
      GetTempPathW(1024, temp);
      GetTempFileNameW(temp, L"b9m", 0, file);
      save(file, bits, bytes - 20);
      meta = 0;
      check(GdipCreateMetafileFromFile(file, &meta) == Ok && meta,
            "truncated EOF repaired");
      if (meta) {
        check(GdipGetMetafileHeaderFromMetafile(meta, &head) == Ok &&
                  head.EmfHeader.nSize == *(DWORD *)(bits + 4),
              "file header preserves recorded size");
        GdipDisposeImage((GpImage *)meta);
      }
      save(file, bits, 20);
      meta = 0;
      check(GdipCreateMetafileFromFile(file, &meta) != Ok && !meta,
            "truncated base header rejected");
      DeleteFileW(file);
    }
    HeapFree(GetProcessHeap(), 0, bits);
    DeleteEnhMetaFile(emf);
  }
  DeleteDC(dc);
  GdiplusShutdown(token);
  check(!failures, "BATCH9E METAFILE REGRESSION PASS");
  ExitProcess(failures ? 1 : 0);
}
