/*
 * desktop-level helpers: mouse input as pointer input, message input source, drag detection
 * and a few window helpers.
 */
#include "user32_private.h"
#include <mime/win32/winuser.h>
#include <mime/win32/wingdi.h>

/* ------------------------------------------------------------------ pointer input */

#define MOUSE_POINTER_ID 1

WINUSERAPI BOOL WINAPI EnableMouseInPointer(BOOL enable){return NtUserEnableMouseInPointer(enable);}
WINUSERAPI BOOL WINAPI IsMouseInPointerEnabled(void){return NtUserIsMouseInPointerEnabled();}
WINUSERAPI BOOL WINAPI GetPointerInfo(UINT id,POINTER_INFO *info){ULONG count=1,points=1;return NtUserGetPointerInfoList(id,PT_POINTER,0,0,sizeof(*info),&count,&points,info);}
WINUSERAPI BOOL WINAPI GetPointerFrameInfo(UINT id,UINT *count,POINTER_INFO *info){ULONG entries=1;return NtUserGetPointerInfoList(id,PT_POINTER,0,1,sizeof(*info),&entries,(ULONG*)count,info);}
WINUSERAPI BOOL WINAPI GetPointerInputTransform(UINT id,UINT count,INPUT_TRANSFORM *transform){return NtUserGetPointerInputTransform(id,count,transform);}

WINUSERAPI BOOL WINAPI SkipPointerFrameMessages(UINT id)
{
    if (id != MOUSE_POINTER_ID) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return TRUE;
}

/* the device and origin of the input message the thread retrieved last, unavailable for other messages. */
WINUSERAPI BOOL WINAPI GetCurrentInputMessageSource(INPUT_MESSAGE_SOURCE *source){return NtUserGetCurrentInputMessageSource(source);}

WINUSERAPI DWORD WINAPI GetUnpredictedMessagePos(void)
{
    return GetMessagePos();
}

/* ------------------------------------------------------------------ drag detection */

/*
 * a drag starts when the mouse leaves the drag rectangle around the point with the left button down. releasing the
 * button or pressing Escape cancels it, and so does a button that was never down.
 */
WINUSERAPI BOOL WINAPI DragDetect(HWND hwnd,POINT point){ClientToScreen(hwnd,&point);return NtUserDragDetect(hwnd,(ULONG64)(ULONG)point.x|((ULONG64)(ULONG)point.y<<32));}

/* ------------------------------------------------------------------ sent messages */

WINUSERAPI DWORD WINAPI InSendMessageEx(LPVOID reserved)
{
    return (DWORD)NtUserCallNoParam(MIME_NOPARAM_INSENDMESSAGE);
}

/* TRUE while handling a message sent by another thread that was not replied to yet. */
WINUSERAPI BOOL WINAPI InSendMessage(void)
{
    DWORD flags = InSendMessageEx(nullptr);
    return (flags & ISMEX_SEND) && !(flags & ISMEX_REPLIED);
}

WINUSERAPI BOOL WINAPI ReplyMessage(LRESULT result)
{
    BOOL ok = (BOOL)(ULONG_PTR)NtUserCallOneParam((ULONG_PTR)result, MIME_ONEPARAM_REPLYMESSAGE);
    if (!ok)
        SetLastError(ERROR_INVALID_PARAMETER);
    return ok;
}

/* ------------------------------------------------------------------ window helpers */

/* brings the window forward like a click on its taskbar button. */
WINUSERAPI void WINAPI SwitchToThisWindow(HWND hwnd, BOOL alt_tab)
{
    if (!IsWindow(hwnd))
        return;
    if (IsIconic(hwnd))
        ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
}

/* no animation: the window shows or hides at once. */
WINUSERAPI BOOL WINAPI AnimateWindow(HWND hwnd, DWORD time, DWORD flags)
{
    if (!IsWindow(hwnd)) {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    if (flags & AW_HIDE) {
        ShowWindow(hwnd, SW_HIDE);
        return TRUE;
    }
    if (flags & AW_ACTIVATE) {
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
    } else {
        ShowWindow(hwnd, SW_SHOWNA);
    }
    RedrawWindow(hwnd, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN | RDW_INVALIDATE | RDW_ERASE);
    return TRUE;
}

WINUSERAPI BOOL WINAPI BlockInput(BOOL block)
{
    return NtUserBlockInput(block);
}

/* ------------------------------------------------------------------ clipboard formats */

WINUSERAPI BOOL WINAPI GetUpdatedClipboardFormats(PUINT formats, UINT count, PUINT out)
{
    return NtUserGetUpdatedClipboardFormats(formats, count, out);
}
