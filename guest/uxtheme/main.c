/* uxtheme entry point. */
#include "uxtheme_private.h"

WCHAR UxProcessName[MAX_PATH];

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        /* Caching the process basename must not affect the caller or prevent the DLL from loading. */
        DWORD error = GetLastError();
        WCHAR path[MAX_PATH];
        DWORD length = GetModuleFileNameW(nullptr, path, RTL_NUMBER_OF(path));
        SetLastError(error);
        if (length && length < RTL_NUMBER_OF(path)) {
            PCWSTR name = path, extension = nullptr;
            for (PCWSTR p = path; p < path + length; p++) {
                if (*p == L'\\' || *p == L'/') {
                    name = p + 1;
                    extension = nullptr;
                } else if (*p == L'.') {
                    extension = p;
                }
            }
            SIZE_T count = (SIZE_T)((extension ? extension : path + length) - name);
            for (SIZE_T i = 0; i < count; i++)
                UxProcessName[i] = name[i];
            UxProcessName[count] = 0;
        }
    } else if (reason == DLL_PROCESS_DETACH && !reserved) {
        UxFreeSourceDC();
    }
    return TRUE;
}
