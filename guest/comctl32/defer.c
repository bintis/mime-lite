/* Deferred positions use process-local opaque handles. Detach the list before
 * sending any window messages so a reentrant End cannot consume it twice. */
#include "user32_private.h"

typedef struct DEFER_POS {
  struct DEFER_POS *Next;
  HDWP Handle;
  DWORD Thread;
  UINT Count, Capacity;
  WINDOWPOS *Items;
} DEFER_POS;
static SRWLOCK g_lock = SRWLOCK_INIT;
static DEFER_POS *g_lists;
static ULONG_PTR g_next;

static DEFER_POS **find_defer(HDWP handle) {
  DEFER_POS **link = &g_lists;
  while (*link && (*link)->Handle != handle)
    link = &(*link)->Next;
  return link;
}

static void free_defer(DEFER_POS *list) {
  UserFree(list->Items);
  UserFree(list);
}

WINUSERAPI HDWP WINAPI BeginDeferWindowPos(int count) {
  if (count < 0) {
    SetLastError(ERROR_INVALID_PARAMETER);
    return nullptr;
  }
  UINT capacity = count ? (UINT)count : 8;
  if ((SIZE_T)capacity > (SIZE_T)-1 / sizeof(WINDOWPOS)) {
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
  }
  DEFER_POS *list = UserAlloc(sizeof(*list));
  if (!list)
    return nullptr;
  list->Items = UserAlloc((SIZE_T)capacity * sizeof(WINDOWPOS));
  if (!list->Items) {
    UserFree(list);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
  }
  list->Capacity = capacity;
  list->Thread = GetCurrentThreadId();
  AcquireSRWLockExclusive(&g_lock);
  /* Exhaustion fails rather than recycling a handle that a caller still has. */
  if (g_next >= (((ULONG_PTR)-1) >> 2) - 1) {
    ReleaseSRWLockExclusive(&g_lock);
    free_defer(list);
    SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    return nullptr;
  }
  list->Handle = (HDWP)((++g_next << 2) | 1);
  list->Next = g_lists;
  g_lists = list;
  ReleaseSRWLockExclusive(&g_lock);
  return list->Handle;
}

WINUSERAPI HDWP WINAPI DeferWindowPos(HDWP handle, HWND hwnd, HWND after, int x,
                                      int y, int cx, int cy, UINT flags) {
  /* Do not hold the local lock while entering win32k. */
  BOOL window = IsWindow(hwnd);
  AcquireSRWLockExclusive(&g_lock);
  DEFER_POS **link = find_defer(handle), *list = *link;
  if (!list || list->Thread != GetCurrentThreadId()) {
    ReleaseSRWLockExclusive(&g_lock);
    SetLastError(ERROR_INVALID_DWP_HANDLE);
    return nullptr;
  }
  if (!window) {
    *link = list->Next;
    ReleaseSRWLockExclusive(&g_lock);
    free_defer(list);
    SetLastError(ERROR_INVALID_WINDOW_HANDLE);
    return nullptr;
  }
  for (UINT i = 0; i < list->Count; i++) {
    WINDOWPOS *p = &list->Items[i];
    if (p->hwnd != hwnd)
      continue;
    if (!(flags & SWP_NOZORDER)) {
      p->hwndInsertAfter = after;
      p->flags &= ~SWP_NOZORDER;
    }
    if (!(flags & SWP_NOMOVE)) {
      p->x = x;
      p->y = y;
      p->flags &= ~SWP_NOMOVE;
    }
    if (!(flags & SWP_NOSIZE)) {
      p->cx = cx;
      p->cy = cy;
      p->flags &= ~SWP_NOSIZE;
    }
    p->flags = (p->flags & (SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE)) |
               (flags & ~(SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE));
    ReleaseSRWLockExclusive(&g_lock);
    return handle;
  }
  if (list->Count == list->Capacity) {
    UINT capacity = list->Capacity;
    WINDOWPOS *items =
        capacity <= 0x7fffffffu &&
                (SIZE_T)capacity <= (SIZE_T)-1 / (2 * sizeof(WINDOWPOS))
            ? UserAlloc((SIZE_T)capacity * 2 * sizeof(WINDOWPOS))
            : nullptr;
    if (!items) {
      *link = list->Next;
      ReleaseSRWLockExclusive(&g_lock);
      free_defer(list);
      SetLastError(ERROR_NOT_ENOUGH_MEMORY);
      return nullptr;
    }
    memcpy(items, list->Items, list->Count * sizeof(WINDOWPOS));
    UserFree(list->Items);
    list->Items = items;
    list->Capacity *= 2;
  }
  list->Items[list->Count++] = (WINDOWPOS){hwnd, after, x, y, cx, cy, flags};
  ReleaseSRWLockExclusive(&g_lock);
  return handle;
}

WINUSERAPI BOOL WINAPI EndDeferWindowPos(HDWP handle) {
  AcquireSRWLockExclusive(&g_lock);
  DEFER_POS **link = find_defer(handle), *list = *link;
  if (!list || list->Thread != GetCurrentThreadId()) {
    ReleaseSRWLockExclusive(&g_lock);
    SetLastError(ERROR_INVALID_DWP_HANDLE);
    return FALSE;
  }
  *link = list->Next;
  ReleaseSRWLockExclusive(&g_lock);
  BOOL ok = TRUE;
  for (UINT i = 0; i < list->Count; i++) {
    WINDOWPOS *p = &list->Items[i];
    if (!SetWindowPos(p->hwnd, p->hwndInsertAfter, p->x, p->y, p->cx, p->cy,
                      p->flags))
      ok = FALSE;
  }
  free_defer(list);
  return ok;
}

void UserFreeDeferThread(DWORD thread) {
  AcquireSRWLockExclusive(&g_lock);
  DEFER_POS **link = &g_lists;
  while (*link) {
    DEFER_POS *list = *link;
    if (list->Thread != thread) {
      link = &list->Next;
      continue;
    }
    *link = list->Next;
    free_defer(list);
  }
  ReleaseSRWLockExclusive(&g_lock);
}
