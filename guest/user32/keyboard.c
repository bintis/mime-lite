/*
 * key and character translation. the tables hold the KBDUS mappings windows loads in win32k; the typing keys follow the
 * host's layout once it gave one, which win32k reads from the boot information.
 */
#include "user32_private.h"

/* Control characters share the same tables and thread state as ToUnicode. */
WCHAR UserCtrlLetterChar(UINT vk)
{
    BYTE state[256];WCHAR out[8];
    if (vk < 'A' || vk > 'Z' || !GetKeyboardState(state) ||
        !(state[VK_CONTROL] & 0x80) || (state[VK_MENU] & 0x80)) return 0;
    return NtUserToUnicodeEx(vk, 0, state, out, 8, 4, nullptr) > 0 ? out[0] : 0;
}

WINUSERAPI UINT WINAPI MapVirtualKeyExW(UINT code, UINT type, HKL layout)
{
    return NtUserMapVirtualKeyEx(code, type, layout, layout != nullptr);
}

WINUSERAPI UINT WINAPI MapVirtualKeyW(UINT code, UINT type)
{
    return MapVirtualKeyExW(code, type, nullptr);
}

WINUSERAPI UINT WINAPI MapVirtualKeyExA(UINT code, UINT type, HKL layout)
{
    return MapVirtualKeyExW(code, type, layout);
}

WINUSERAPI UINT WINAPI MapVirtualKeyA(UINT code, UINT type)
{
    return MapVirtualKeyExW(code, type, nullptr);
}

WINUSERAPI int WINAPI ToUnicodeEx(UINT vk, UINT scan, const BYTE *state, LPWSTR buffer, int count, UINT flags,
                                  HKL layout)
{
    return NtUserToUnicodeEx(vk, scan, state, buffer, count, flags, layout);
}

/* Key names come from the active thread layout. */
WINUSERAPI int WINAPI GetKeyNameTextW(LONG lparam, LPWSTR buffer, int size)
{
    return NtUserGetKeyNameText(lparam, buffer, size);
}

WINUSERAPI int WINAPI ToUnicode(UINT vk, UINT scan, const BYTE *state, LPWSTR buffer, int count, UINT flags)
{
    return ToUnicodeEx(vk, scan, state, buffer, count, flags, nullptr);
}

WINUSERAPI int WINAPI ToAsciiEx(UINT vk, UINT scan, const BYTE *state, LPWORD chars, UINT flags, HKL layout)
{
    WCHAR w[2];
    int n = ToUnicodeEx(vk, scan, state, w, 2, flags, layout);
    if (n <= 0 || !chars)
        return n;
    char a = 0;
    if (!WideCharToMultiByte(CP_ACP, 0, w, 1, &a, 1, nullptr, nullptr))
        return 0;
    chars[0] = (WORD)(BYTE)a;
    return 1;
}

WINUSERAPI int WINAPI ToAscii(UINT vk, UINT scan, const BYTE *state, LPWORD chars, UINT flags)
{
    return ToAsciiEx(vk, scan, state, chars, flags, nullptr);
}

WINUSERAPI SHORT WINAPI VkKeyScanExW(WCHAR ch, HKL layout)
{
    return (SHORT)NtUserVkKeyScanEx(ch, layout, layout != nullptr);
}

WINUSERAPI SHORT WINAPI VkKeyScanW(WCHAR ch)
{
    return VkKeyScanExW(ch, nullptr);
}

WINUSERAPI BOOL WINAPI OemToCharBuffW(LPCSTR source, LPWSTR destination, DWORD count);

/* the scan code and the shift state of a character of the OEM code page, the other way round of VkKeyScan. */
WINUSERAPI DWORD WINAPI OemKeyScan(WORD oem)
{
    CHAR oem_char = (CHAR)(oem & 0xFF);
    WCHAR wide;
    if (!OemToCharBuffW(&oem_char, &wide, 1))
        return 0xFFFFFFFF;
    SHORT scan = VkKeyScanW(wide);
    if (scan == -1)
        return 0xFFFFFFFF;
    UINT code = MapVirtualKeyW(scan & 0xFF, MAPVK_VK_TO_VSC);
    return ((DWORD)((scan >> 8) & 0xFF) << 16) | code;
}

WINUSERAPI int WINAPI GetKeyboardLayoutList(int count, HKL *list)
{
    return (int)NtUserGetKeyboardLayoutList(count, list);
}

/* the keyboard win32k reports to raw input: an enhanced 101/102 key keyboard. */
WINUSERAPI int WINAPI GetKeyboardType(int which)
{
    return NtUserGetKeyboardType(which);
}

WINUSERAPI HKL WINAPI GetKeyboardLayout(DWORD thread)
{
    return NtUserGetKeyboardLayout(thread);
}

WINUSERAPI BOOL WINAPI GetKeyboardLayoutNameW(LPWSTR name)
{
    if (!name) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    wsprintfW(name, L"%08X", (UINT)NtUserCallOneParam(0, MIME_ONEPARAM_GETLAYOUTID));
    return TRUE;
}

WINUSERAPI BOOL WINAPI GetKeyboardLayoutNameA(LPSTR name)
{
    WCHAR wide[KL_NAMELENGTH];
    if (!name || !GetKeyboardLayoutNameW(wide)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    for (int i = 0; i < KL_NAMELENGTH; i++)
        name[i] = (char)wide[i];
    return TRUE;
}

WINUSERAPI HKL WINAPI ActivateKeyboardLayout(HKL layout, UINT flags)
{
    return NtUserActivateKeyboardLayout(layout, flags);
}

WINUSERAPI HKL WINAPI LoadKeyboardLayoutW(LPCWSTR name, UINT flags)
{
    return UserLoadKeyboardLayout(name, flags);
}

WINUSERAPI HKL WINAPI LoadKeyboardLayoutA(LPCSTR name, UINT flags)
{
    WCHAR wide[9];
    if (!name || MultiByteToWideChar(CP_ACP, 0, name, -1, wide, 9) != 9) { SetLastError(ERROR_INVALID_PARAMETER); return nullptr; }
    return UserLoadKeyboardLayout(wide, flags);
}

/* the host layout is the only one and every load returns it, so unloading it leaves it in place. */
WINUSERAPI BOOL WINAPI UnloadKeyboardLayout(HKL layout)
{
    return NtUserUnloadKeyboardLayout(layout);
}

/*
 * like host keys on the keyboard driver path, an injected key press that produces a character also delivers that
 * character, since the kernel sends characters as their own input. see NtUserTranslateMessage.
 */
WINUSERAPI UINT WINAPI SendInput(UINT count, LPINPUT inputs, int size)
{
    if (size != sizeof(INPUT) || (count && !inputs)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return NtUserSendInput(count, inputs, size);
}

WINUSERAPI void WINAPI keybd_event(BYTE vk, BYTE scan, DWORD flags, ULONG_PTR extra)
{
    INPUT in = {INPUT_KEYBOARD};
    in.ki.wVk = vk;
    in.ki.wScan = scan;
    in.ki.dwFlags = flags;
    in.ki.dwExtraInfo = extra;
    SendInput(1, &in, sizeof(in));
}

WINUSERAPI void WINAPI mouse_event(DWORD flags, DWORD dx, DWORD dy, DWORD data, ULONG_PTR extra)
{
    INPUT in = {INPUT_MOUSE};
    in.mi.dx = (LONG)dx;
    in.mi.dy = (LONG)dy;
    in.mi.mouseData = data;
    in.mi.dwFlags = flags;
    in.mi.dwExtraInfo = extra;
    SendInput(1, &in, sizeof(in));
}
