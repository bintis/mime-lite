#include <mime/win32/winbase.h>

#define SET_SPARSE 0x000900C4u
#define SET_ZERO_DATA 0x000980C8u
#define QUERY_ALLOCATED_RANGES 0x000940CFu
#define UNIT 65536

typedef struct {
    LARGE_INTEGER offset, length;
} Range;

static unsigned failures;

static void check(BOOL passed, PCSTR message)
{
    DWORD written;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(out, passed ? "PASS " : "FAIL ", 5, &written, nullptr);
    WriteFile(out, message, lstrlenA(message), &written, nullptr);
    WriteFile(out, "\r\n", 2, &written, nullptr);
    failures += !passed;
}

static BOOL seek(HANDLE file, LONGLONG at)
{
    LARGE_INTEGER pos = {.QuadPart = at};
    return SetFilePointerEx(file, pos, nullptr, FILE_BEGIN);
}

void mainCRTStartup(void)
{
    WCHAR dir[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, dir) || !GetTempFileNameW(dir, L"spr", 0, path))
        ExitProcess(1);
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(file != INVALID_HANDLE_VALUE, "open isolated test file");
    if (file != INVALID_HANDLE_VALUE) {
        DWORD used = 0;
        check(DeviceIoControl(file, SET_SPARSE, nullptr, 0, nullptr, 0, &used, nullptr), "set sparse on writable file");
        check(!!(GetFileAttributesW(path) & FILE_ATTRIBUTE_SPARSE_FILE), "sparse attribute is readable by name");
        check(SetFileAttributesW(path, FILE_ATTRIBUTE_HIDDEN) &&
                  (GetFileAttributesW(path) & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SPARSE_FILE)) ==
                      (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SPARSE_FILE),
              "ordinary attribute update preserves sparse state");
        check(seek(file, 3 * UNIT) && SetEndOfFile(file), "set sparse file size");
        BYTE value = 0x5a;
        for (LONG i = 0; i < 3; i++)
            check(seek(file, i * UNIT) && WriteFile(file, &value, 1, &used, nullptr) && used == 1,
                  "write a byte in an allocation unit");
        LARGE_INTEGER zero[2] = {{.QuadPart = UNIT}, {.QuadPart = 2 * UNIT}};
        check(DeviceIoControl(file, SET_ZERO_DATA, zero, sizeof(zero), nullptr, 0, &used, nullptr),
              "zero one complete allocation unit");
        Range input = {{.QuadPart = 0}, {.QuadPart = 3 * UNIT}}, ranges[3];
        check(DeviceIoControl(file, QUERY_ALLOCATED_RANGES, &input, sizeof(input), ranges, sizeof(ranges), &used, nullptr) &&
                  used == 2 * sizeof(Range) && ranges[0].offset.QuadPart == 0 &&
                  ranges[0].length.QuadPart == UNIT && ranges[1].offset.QuadPart == 2 * UNIT &&
                  ranges[1].length.QuadPart == UNIT,
              "report data on each side of the deallocated unit");
        check(!DeviceIoControl(file, QUERY_ALLOCATED_RANGES, &input, sizeof(input), ranges, sizeof(Range), &used, nullptr) &&
                  GetLastError() == ERROR_MORE_DATA && used == sizeof(Range) && ranges[0].length.QuadPart == UNIT,
              "small query returns a partial range and ERROR_MORE_DATA");
        check(seek(file, UNIT) && ReadFile(file, &value, 1, &used, nullptr) && used == 1 && value == 0,
              "reading the hole returns zero");
        BOOLEAN clear = FALSE;
        check(DeviceIoControl(file, SET_SPARSE, &clear, sizeof(clear), nullptr, 0, &used, nullptr) &&
                  !(GetFileAttributesW(path) & FILE_ATTRIBUTE_SPARSE_FILE),
              "clear sparse and retain the file contents");
        check(DeviceIoControl(file, QUERY_ALLOCATED_RANGES, &input, sizeof(input), ranges, sizeof(ranges), &used, nullptr) &&
                  used == sizeof(Range) && ranges[0].length.QuadPart == 3 * UNIT,
              "nonsparse file reports one continuous range");
        CloseHandle(file);
    }
    DeleteFileW(path);
    if (!failures)
        check(TRUE, "REGRESSION PASS sparse-file-controls");
    ExitProcess(failures != 0);
}
