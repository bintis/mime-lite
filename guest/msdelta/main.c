#include <mime/win32/winbase.h>
#include <mime/win32/wincrypt.h>
#include <msdelta/msdelta.h>

typedef ULONGLONG DELTA_FLAG_TYPE;
typedef ULONGLONG DELTA_FILE_TYPE;

typedef struct {
    union {
        LPCVOID lpcStart;
        LPVOID lpStart;
    };
    SIZE_T uSize;
    BOOL Editable;
} DELTA_INPUT;

typedef struct {
    LPVOID lpStart;
    SIZE_T uSize;
} DELTA_OUTPUT;

#define DELTA_APPLY_FLAG_ALLOW_PA19 1

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, PVOID reserved)
{
    return TRUE;
}

BOOL WINAPI ApplyDeltaB(DELTA_FLAG_TYPE flags, DELTA_INPUT source, DELTA_INPUT delta, DELTA_OUTPUT *target)
{
    if (!target) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *target = (DELTA_OUTPUT){};
    if ((flags & ~((DELTA_FLAG_TYPE)DELTA_APPLY_FLAG_ALLOW_PA19)) ||
        (!source.lpcStart && source.uSize) || !delta.lpcStart || !delta.uSize) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (source.uSize > 0x7FFFFFFF) {
        SetLastError(ERROR_NOT_SUPPORTED);
        return FALSE;
    }
    /* The PA30 decoder reads the source even if the caller allows editing. Give an empty source a valid address. */
    static const BYTE empty = 0;
    BYTE *buffer = nullptr;
    SIZE_T size = 0;
    int result = MsDeltaApply(source.lpcStart ? source.lpcStart : &empty, source.uSize, delta.lpcStart,
                             delta.uSize, &buffer, &size);
    if (result == MSDELTA_OK) {
        *target = (DELTA_OUTPUT){buffer, size};
        return TRUE;
    }
    static const DWORD errors[] = {
        [MSDELTA_BAD] = ERROR_INVALID_DATA,
        [MSDELTA_UNSUPPORTED] = ERROR_NOT_SUPPORTED,
        [MSDELTA_MISMATCH] = ERROR_CRC,
        [MSDELTA_MEMORY] = ERROR_NOT_ENOUGH_MEMORY,
    };
    SetLastError(errors[result]);
    return FALSE;
}

BOOL WINAPI CreateDeltaB(DELTA_FILE_TYPE types, DELTA_FLAG_TYPE set, DELTA_FLAG_TYPE reset, DELTA_INPUT source,
                         DELTA_INPUT target, DELTA_INPUT source_options, DELTA_INPUT target_options,
                         DELTA_INPUT global_options, const FILETIME *time, ALG_ID hash, DELTA_OUTPUT *delta)
{
    if (delta)
        *delta = (DELTA_OUTPUT){};
    SetLastError(delta ? ERROR_NOT_SUPPORTED : ERROR_INVALID_PARAMETER);
    return FALSE;
}

BOOL WINAPI DeltaFree(LPVOID memory)
{
    if (!memory) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return HeapFree(GetProcessHeap(), 0, memory);
}
