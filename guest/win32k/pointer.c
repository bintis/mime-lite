#include "win32k.h"
/*
 * EnableMouseInPointer of win32kbase: the mouse comes as a pointer for the whole process. it is set once, setting it
 * again to the other value is refused.
 */
#define MIP_ON 4
#define MIP_SET 8

BOOL NTAPI NtUserEnableMouseInPointer(BOOL enable)
{
    if ((ULONG)enable > 1) {
        W32SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    UserEnter();
    W32PROCESS *p = W32GetProcess();
    BOOL ok = FALSE;
    if (!p) {
        W32SetLastError(ERROR_INVALID_PARAMETER);
    } else if ((p->MouseInPointer & MIP_SET) && enable != ((p->MouseInPointer & MIP_ON) != 0)) {
        W32SetLastError(ERROR_ACCESS_DENIED);
    } else {
        p->MouseInPointer = (UCHAR)((enable ? MIP_ON : 0) | MIP_SET);
        ok = TRUE;
    }
    UserLeave();
    return ok;
}

BOOL NTAPI NtUserIsMouseInPointerEnabled(void)
{
    W32PROCESS *p = W32GetProcess();
    return p && (p->MouseInPointer & MIP_ON);
}

/* the device and the origin of the message the thread handles, as _GetCurrentInputMessageSource keeps them. */
BOOL NTAPI NtUserGetCurrentInputMessageSource(INPUT_MESSAGE_SOURCE *user_source)
{
    if (!user_source) {
        W32SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    W32THREAD *t = W32GetThread();
    INPUT_MESSAGE_SOURCE source = {t ? t->InputDevice : IMDT_UNAVAILABLE, t ? t->InputOrigin : IMO_UNAVAILABLE};
    return NT_SUCCESS(MimeCopyToUser(user_source, &source, sizeof(source)));
}

/* the pointer the mouse is to the thread: in range and primary, in contact while a button is down. */
void InputMousePointer(W32THREAD *t, const MSG *m)
{
    POINTER_INFO *p = &t->MousePointer;
    UINT frame = p->frameId + 1;
    memset(p, 0, sizeof(*p));
    p->pointerType = PT_MOUSE;
    p->pointerId = 1;
    p->frameId = frame;
    WPARAM keys = m->message == WM_MOUSEWHEEL || m->message == WM_MOUSEHWHEEL ? LOWORD(m->wParam) : m->wParam;
    p->pointerFlags = POINTER_FLAG_INRANGE | POINTER_FLAG_PRIMARY |
                      (keys & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON) ? POINTER_FLAG_INCONTACT : 0) |
                      (keys & MK_LBUTTON ? POINTER_FLAG_FIRSTBUTTON : 0) | (keys & MK_RBUTTON ? POINTER_FLAG_SECONDBUTTON : 0) |
                      (keys & MK_MBUTTON ? POINTER_FLAG_THIRDBUTTON : 0);
    p->hwndTarget = m->hwnd;
    p->ptPixelLocation = p->ptPixelLocationRaw = m->pt;
    UINT dpi = W32SystemDpi();
    p->ptHimetricLocation.x = W32MulDiv(m->pt.x, 2540, (LONG)dpi);
    p->ptHimetricLocation.y = W32MulDiv(m->pt.y, 2540, (LONG)dpi);
    p->ptHimetricLocationRaw = p->ptHimetricLocation;
    p->dwTime = m->time;
    p->historyCount = 1;
    p->dwKeyStates = (DWORD)(keys & (MK_SHIFT | MK_CONTROL));
    t->MousePointerValid = TRUE;
}

/*
 * NtUserGetPointerInfoList for the mouse, pointer 1, of a thread that had mouse input: one frame of one pointer, its
 * history the last state. other pointers are touch and pen ones, which there are none of.
 */
BOOL NTAPI NtUserGetPointerInfoList(ULONG id, UINT type, UINT history, UINT frame, UINT size, ULONG *user_count,
                                    ULONG *user_points, POINTER_INFO *user_info)
{
    ULONG count = 0, points = 0;
    if (!id || (id >> 16) || type != PT_POINTER || size != sizeof(POINTER_INFO) || !user_count || !user_points ||
        (!history && !frame && !user_info) || !NT_SUCCESS(MimeCopyFromUser(&count, user_count, sizeof(count))) ||
        !NT_SUCCESS(MimeCopyFromUser(&points, user_points, sizeof(points))) || (user_info && (!count || !points))) {
        W32SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    UserEnter();
    W32THREAD *t = W32GetThread();
    POINTER_INFO info;
    BOOLEAN valid = id == 1 && t && t->MousePointerValid;
    if (valid)
        info = t->MousePointer;
    UserLeave();
    if (!valid) {
        W32SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    DpiPixelConvert(&info.ptPixelLocation, DPI_PHYSICAL, DpiCurrentAwareness());
    DpiPixelConvert(&info.ptPixelLocationRaw, DPI_PHYSICAL, DpiCurrentAwareness());
    ULONG one = 1;
    if ((user_info && !NT_SUCCESS(MimeCopyToUser(user_info, &info, sizeof(info)))) ||
        !NT_SUCCESS(MimeCopyToUser(user_count, &one, sizeof(one))) ||
        !NT_SUCCESS(MimeCopyToUser(user_points, &one, sizeof(one))))
        return FALSE;
    return TRUE;
}

/* the transform of the input of a pointer to the screen. measured on windows 11: the mouse has none, ERROR_NO_DATA. */
BOOL NTAPI NtUserGetPointerInputTransform(ULONG id, ULONG count, INPUT_TRANSFORM *user_transform)
{
    if (!id || (id >> 16) || count - 1 > 99 || !user_transform || (id == 1 && count != 1)) {
        W32SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    W32SetLastError(id == 1 ? ERROR_NO_DATA : ERROR_INVALID_PARAMETER);
    return FALSE;
}
