/*
 * DllHost.exe: the default surrogate of a class whose AppID names DllSurrogate. rpcss starts it with /Processid:{appid}
 * of the view the class asked for; ole32 loads the InprocServer32 of the classes of that AppID and keeps their factories
 * registered for the machine. it stays alive for the classes it serves.
 */
#include <mime/win32/winbase.h>
#include <mime/win32/objbase.h>
#include <rtl.h>

HRESULT WINAPI CoSurrogateRegisterAppId(LPCWSTR appid);

void mainCRTStartup(void)
{
    const WCHAR *command = GetCommandLineW();
    const WCHAR *marker = wcsstr(command, L"/Processid:");
    if (!marker)
        marker = wcsstr(command, L"/processid:");
    if (!marker) {
        ExitProcess(2);
        return;
    }
    marker += 11;
    WCHAR appid[64];
    ULONG length = 0;
    while (marker[length] && marker[length] != L' ' && marker[length] != L'\t' && length + 1 < RTL_NUMBER_OF(appid)) {
        appid[length] = marker[length];
        length++;
    }
    appid[length] = 0;
    HRESULT hr = CoSurrogateRegisterAppId(appid);
    if (FAILED(hr))
        ExitProcess(3);
    for (;;)
        Sleep(1000);
}
