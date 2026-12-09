#include <mime/win32/winbase.h>
#include <mime/win32/wingdi.h>
#include <mime/win32/winspool.h>

static unsigned failures;

static void check(BOOL ok, const char *message)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, ok ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, message, lstrlenA((LPCSTR)message), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !ok;
}

static BOOL has_pdf_header(LPCWSTR path)
{
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return FALSE;

    char header[5];
    DWORD read = 0;
    BOOL ok = ReadFile(file, header, sizeof(header), &read, nullptr) && read == sizeof(header);
    CloseHandle(file);
    return ok && header[0] == '%' && header[1] == 'P' && header[2] == 'D' &&
           header[3] == 'F' && header[4] == '-';
}

static void print_to_temp_file(HDC dc)
{
    WCHAR directory[MAX_PATH], path[MAX_PATH];
    DWORD length = GetTempPathW(ARRAYSIZE(directory), directory);
    BOOL temporary = length > 0 && length < ARRAYSIZE(directory) && GetTempFileNameW(directory, L"rdc", 0, path);
    check(temporary, "allocate a temporary PDF output path");
    if (!temporary)
        return;

    const DOCINFOW info = {.cbSize = sizeof(info), .lpszDocName = L"ResetDC regression", .lpszOutput = path};
    int job = StartDocW(dc, &info);
    check(job > 0, "StartDoc accepts the converted printer DC");
    if (job > 0) {
        BOOL page = StartPage(dc) > 0 && PatBlt(dc, 0, 0, 20, 20, BLACKNESS) && EndPage(dc) > 0;
        check(page, "draw and finish a page on the converted DC");
        if (page) {
            check(EndDoc(dc) > 0 && has_pdf_header(path), "the converted DC writes a PDF");
        } else {
            AbortDoc(dc);
        }
    }
    DeleteFileW(path);
}

static void test_reset(BOOL ansi)
{
    DEVMODEA a = {.dmSize = sizeof(a), .dmFields = DM_PAPERSIZE | DM_ORIENTATION | DM_PRINTQUALITY,
                  .dmPaperSize = DMPAPER_A3, .dmOrientation = DMORIENT_PORTRAIT, .dmPrintQuality = 150};
    DEVMODEW w = {.dmSize = sizeof(w), .dmFields = a.dmFields, .dmPaperSize = a.dmPaperSize,
                  .dmOrientation = a.dmOrientation, .dmPrintQuality = a.dmPrintQuality};

    HDC dc = ansi ? CreateICA("WINSPOOL", "Microsoft Print to PDF", nullptr, &a)
                  : CreateICW(L"WINSPOOL", L"Microsoft Print to PDF", nullptr, &w);
    check(dc != nullptr, ansi ? "create ANSI printer information DC" : "create Unicode printer information DC");
    if (!dc)
        return;

    check(GetDeviceCaps(dc, TECHNOLOGY) == DT_RASPRINTER && GetDeviceCaps(dc, HORZSIZE) == 297 &&
              GetDeviceCaps(dc, VERTSIZE) == 420,
          "initial information DC reports A3 portrait");

    a.dmPaperSize = w.dmPaperSize = DMPAPER_A4;
    a.dmOrientation = w.dmOrientation = DMORIENT_LANDSCAPE;
    HDC printer = ansi ? ResetDCA(dc, &a) : ResetDCW(dc, &w);
    check(printer == dc, "ResetDC returns the original DC handle");
    if (printer) {
        check(GetDeviceCaps(printer, HORZSIZE) == 297 && GetDeviceCaps(printer, VERTSIZE) == 210,
              "reset DC reports A4 landscape");
        print_to_temp_file(printer);
    }
    DeleteDC(dc);
}

void mainCRTStartup(void)
{
    test_reset(FALSE);
    test_reset(TRUE);
    if (!failures) {
        static const char pass[] = "REGRESSION PASS printer-reset-dc\r\n";
        DWORD written;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), pass, sizeof(pass) - 1, &written, nullptr);
    }
    ExitProcess(failures ? 1 : 0);
}
