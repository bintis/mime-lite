/*
 * the host input method, for programs that use the input method manager. the host reports a composition as
 * MIME_INPUT_IME events with the text queued behind them, and this turns them into the messages an IME sends:
 * WM_IME_STARTCOMPOSITION, WM_IME_COMPOSITION with GCS_COMPSTR and its attributes while composing or with
 * GCS_RESULTSTR on commit, and WM_IME_ENDCOMPOSITION. they go to the focus window of the foreground thread. like
 * windows, DefWindowProc turns an unhandled result into WM_IME_CHAR and WM_CHAR.
 *
 * the strings stay here for ImmGetCompositionString, one composition at a time since there is one keyboard.
 *
 * a thread that uses the text services framework has a MIME_IME_TSF sink window. the events go to it as one
 * message, and it either takes them, composing in the program's own document, or declines and the messages above
 * follow.
 */
#include "win32k.h"

#define IME_MAX 256
#define IME_CHUNK 4096

#define GCS_COMPREADSTR 0x0001
#define GCS_COMPREADATTR 0x0002
#define GCS_COMPREADCLAUSE 0x0004
#define GCS_COMPSTR 0x0008
#define GCS_COMPATTR 0x0010
#define GCS_COMPCLAUSE 0x0020
#define GCS_CURSORPOS 0x0080
#define GCS_DELTASTART 0x0100
#define GCS_RESULTREADSTR 0x0200
#define GCS_RESULTREADCLAUSE 0x0400
#define GCS_RESULTSTR 0x0800
#define GCS_RESULTCLAUSE 0x1000
#define ATTR_INPUT 0
#define ATTR_TARGET_CONVERTED 1
#define ATTR_CONVERTED 2
#define CPS_COMPLETE 1
#define CPS_CANCEL 4

static struct {
    BOOLEAN Composing;
    HWND Window;               /* the window that got the start. */
    ULONG CompLength;
    WCHAR Comp[IME_MAX];
    UCHAR Attr[IME_MAX];
    ULONG Clause[3];           /* boundaries: 0, the target's, the end. */
    ULONG ClauseCount;
    ULONG Cursor;
    ULONG DeltaStart;
    ULONG ResultLength;
    WCHAR Result[IME_MAX];
    WCHAR Pending[IME_MAX];    /* the text of the event being sent to the sink window. */
    ULONG PendingLength;
    PWCHAR Page;               /* the hypercall buffer. */
    BOOLEAN Queried, Available;
    HWND AreaWindow;
    LONG Area[5];
    BOOLEAN StateSent, StateOn; /* the last input method state given to the host. */
} g_ime;

static BOOLEAN available(void)
{
    if (!g_ime.Queried) {
        ULONG64 value = 0;
        g_ime.Queried = TRUE;
        if (HalMimeHypercall(MIME_HC_IME_CONTROL, MIME_IME_QUERY, 0, 0, 0, 0, 0, &value) == MIME_HC_STATUS_OK)
            g_ime.Available = value != 0;
    }
    return g_ime.Available;
}

/* the focus window of the foreground window's tree, matching foreign_focus_thread in input.c. */
static WND *target_window(void)
{
    if (!InputForeground || !InputForeground->Thread)
        return nullptr;
    W32THREAD *t = InputForeground->Thread;
    W32THREAD *owner = InputFocusOwner;
    if (owner && owner != t && !owner->Destroying) {
        WND *focus = WndLookup(owner->Focus);
        if (focus && focus->Thread == owner && WndTopLevel(focus) == InputForeground)
            return focus;
    }
    WND *w = WndLookup(t->Focus);
    return w ? w : WndLookup(t->Active);
}

/* takes the oldest text the host queued. the length is in characters, 0 for none. */
static ULONG take_text(PWCHAR out, ULONG max)
{
    if (!g_ime.Page)
        g_ime.Page = MmAllocateContiguousPages(IME_CHUNK);
    if (!g_ime.Page)
        return 0;
    ULONG64 length = 0;
    if (HalMimeHypercall(MIME_HC_IME_TEXT, (ULONG64)MmGetPhysicalAddress(g_ime.Page).QuadPart, IME_CHUNK, 0, 0, 0, 0,
                         &length) != MIME_HC_STATUS_OK)
        return 0;
    ULONG n = length < IME_CHUNK / sizeof(WCHAR) ? (ULONG)length : IME_CHUNK / sizeof(WCHAR);
    if (n > max)
        n = max;
    memcpy(out, g_ime.Page, n * sizeof(WCHAR));
    return n;
}

static void send(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    WND *w = WndLookup(hwnd);
    if (w)
        MsgSend(w, msg, wparam, lparam);
}

static void end_composition(void)
{
    HWND window = g_ime.Window;
    g_ime.Composing = FALSE;
    g_ime.CompLength = 0;
    g_ime.ClauseCount = 0;
    g_ime.Cursor = 0;
    send(window, WM_IME_ENDCOMPOSITION, 0, 0);
    g_ime.Window = nullptr;
}

static void begin_composition(HWND window)
{
    g_ime.Composing = TRUE;
    g_ime.Window = window;
    g_ime.ResultLength = 0;
    send(window, WM_IME_STARTCOMPOSITION, 0, 0);
}

/* the selected part of the preedit text is the clause being converted. */
static void set_preedit(ULONG length, LONG begin, LONG end)
{
    ULONG old = g_ime.CompLength;
    g_ime.CompLength = length;
    g_ime.ClauseCount = 0;
    g_ime.Clause[g_ime.ClauseCount++] = 0;
    if (begin >= 0 && end > begin && (ULONG)end <= length) {
        for (ULONG i = 0; i < length; i++)
            g_ime.Attr[i] = (LONG)i >= begin && (LONG)i < end ? ATTR_TARGET_CONVERTED : ATTR_CONVERTED;
        if (begin > 0)
            g_ime.Clause[g_ime.ClauseCount++] = (ULONG)begin;
        if ((ULONG)end < length)
            g_ime.Clause[g_ime.ClauseCount++] = (ULONG)end;
        g_ime.Cursor = (ULONG)begin;
    } else {
        memset(g_ime.Attr, ATTR_INPUT, length);
        g_ime.Cursor = end >= 0 && (ULONG)end <= length ? (ULONG)end : length;
    }
    g_ime.Clause[g_ime.ClauseCount++] = length;
    /* the first character that differs from the string before. */
    g_ime.DeltaStart = old < length ? old : length;
}

/* whether the window takes no input method text, via TSF state, ImmDisableIME, or a NULL ImmContext. */
static BOOLEAN ime_disabled(WND *w)
{
    W32THREAD *t = w->Thread;
    if (t && t->TsfKeyboardDisabled)
        return TRUE;
    for (WND *p = w; p && p != WndDesktop(); p = p->Parent) {
        if (p->TsfState == MIME_TSF_DISABLED)
            return TRUE;
        if (p->TsfState == MIME_TSF_ACTIVE)
            return FALSE;
    }
    if (t) {
        if (t->TsfState == MIME_TSF_DISABLED)
            return TRUE;
        if (t->TsfState == MIME_TSF_ACTIVE)
            return FALSE;
        if (t->ImeDisabled || (t->Process && t->Process->ImeDisabled))
            return TRUE;
    }
    ATOM atom = AtomFind(L"ImmContext");
    return atom && PropGetData(w, atom) == (HANDLE)1;
}

/* returns whether the text services framework of the window's thread took the event. */
static BOOLEAN offer_to_text_services(WND *target, const MimeInputEvent *ev, const WCHAR *text, ULONG n)
{
    W32THREAD *t = target->Thread;
    WND *sink = t && t->TsfSink ? WndLookup(t->TsfSink) : nullptr;
    if (!sink)
        return FALSE;
    memcpy(g_ime.Pending, text, n * sizeof(WCHAR));
    g_ime.PendingLength = n;
    /* the selected part as two words, each the position plus one, or 0 for none. */
    LPARAM selection = 0;
    if (ev->flags == MIME_IME_PREEDIT)
        selection = (LPARAM)(((ev->x >= 0 ? ev->x + 1 : 0) & 0xFFFF) | ((ev->y >= 0 ? ev->y + 1 : 0) & 0xFFFF) << 16);
    LRESULT taken = MsgSend(sink, MIME_TSF_MESSAGE, ev->flags, selection);
    g_ime.PendingLength = 0;
    return taken != 0;
}

void ImeHostEvent(const MimeInputEvent *ev)
{
    WCHAR text[IME_MAX];
    ULONG n = ev->flags == MIME_IME_CANCELLED ? 0 : take_text(text, IME_MAX);
    WND *target = target_window();
    if (!target) {
        g_ime.Composing = FALSE;
        return;
    }
    HWND window = WndHandle(target);
    /* a composition the input method manager started stays with it, whatever the framework would do. */
    if (!g_ime.Composing && offer_to_text_services(target, ev, text, n))
        return;
    if (ime_disabled(target)) {
        /* committed text is typed, and the composition belongs to nobody. */
        if (ev->flags == MIME_IME_COMMIT)
            for (ULONG i = 0; i < n; i++)
                QueuePost(target->Thread, window, WM_CHAR, text[i], 1);
        return;
    }
    switch (ev->flags) {
    case MIME_IME_PREEDIT:
        if (!g_ime.Composing || g_ime.Window != window) {
            if (g_ime.Composing)
                end_composition();
            begin_composition(window);
        }
        memcpy(g_ime.Comp, text, n * sizeof(WCHAR));
        set_preedit(n, ev->x, ev->y);
        send(g_ime.Window, WM_IME_COMPOSITION, n ? g_ime.Comp[n - 1] : 0,
             GCS_COMPSTR | GCS_COMPATTR | GCS_COMPCLAUSE | GCS_CURSORPOS | GCS_DELTASTART | GCS_COMPREADSTR);
        break;
    case MIME_IME_COMMIT:
        if (!g_ime.Composing)
            begin_composition(window);
        g_ime.CompLength = 0;
        g_ime.ClauseCount = 0;
        memcpy(g_ime.Result, text, n * sizeof(WCHAR));
        g_ime.ResultLength = n;
        send(g_ime.Window, WM_IME_COMPOSITION, n ? text[0] : 0, GCS_RESULTSTR | GCS_RESULTREADSTR | GCS_RESULTCLAUSE);
        end_composition();
        break;
    case MIME_IME_CANCELLED:
        if (g_ime.Composing) {
            g_ime.CompLength = 0;
            send(g_ime.Window, WM_IME_COMPOSITION, 0, 0);
            end_composition();
        }
        break;
    }
}

static void report_state(void);

void ImeWindowDestroyed(WND *w)
{
    if (w->Thread && w->Thread->TsfSink == WndHandle(w)) {
        w->Thread->TsfSink = nullptr;
        w->Thread->TsfState = MIME_TSF_NONE;
        w->Thread->TsfKeyboardDisabled = FALSE;
    }
    if (g_ime.Window == WndHandle(w)) {
        if (g_ime.Composing)
            HalMimeHypercall(MIME_HC_IME_CONTROL, MIME_IME_CANCEL, (ULONG64)(ULONG_PTR)g_ime.Window, 0, 0, 0, 0,
                             nullptr);
        g_ime.Composing = FALSE;
        g_ime.CompLength = 0;
        g_ime.Window = nullptr;
    }
    if (g_ime.AreaWindow == WndHandle(w))
        g_ime.AreaWindow = nullptr;
    report_state();
}

/* what DefWindowProc does with a committed result: one WM_IME_CHAR per character. */
LRESULT ImeDefaultCompositionChars(WND *w)
{
    WCHAR result[IME_MAX];
    ULONG n = g_ime.ResultLength;
    memcpy(result, g_ime.Result, n * sizeof(WCHAR));
    HWND hwnd = WndHandle(w);
    for (ULONG i = 0; i < n; i++) {
        if (!WndLookup(hwnd))
            break;
        MsgSend(w, WM_IME_CHAR, result[i], 1);
    }
    return 0;
}

/* a completed composition becomes the result, otherwise it is dropped. the host forgets it either way. */
static void finish_composition(BOOLEAN complete)
{
    HalMimeHypercall(MIME_HC_IME_CONTROL, MIME_IME_CANCEL, (ULONG64)(ULONG_PTR)g_ime.Window, 0, 0, 0, 0, nullptr);
    if (complete && g_ime.CompLength) {
        memcpy(g_ime.Result, g_ime.Comp, g_ime.CompLength * sizeof(WCHAR));
        g_ime.ResultLength = g_ime.CompLength;
        g_ime.CompLength = 0;
        send(g_ime.Window, WM_IME_COMPOSITION, g_ime.Result[0], GCS_RESULTSTR | GCS_RESULTREADSTR | GCS_RESULTCLAUSE);
    } else {
        g_ime.CompLength = 0;
        send(g_ime.Window, WM_IME_COMPOSITION, 0, 0);
    }
    end_composition();
}

/*
 * a composition belongs to the focus window: when the focus moves elsewhere, or nowhere, it is completed where it
 * was. this is a guess at windows, where an input method completes it when its context is deactivated.
 */
/*
 * tells the host whether the focus window takes input method text. a window that ImmAssociateContext gave no
 * context does not, as games do while no text box has the focus.
 */
static void report_state(void)
{
    if (!available())
        return;
    WND *w = target_window();
    if (!w)
        return;
    BOOLEAN on = !ime_disabled(w);
    if (g_ime.StateSent && g_ime.StateOn == on)
        return;
    g_ime.StateSent = TRUE;
    g_ime.StateOn = on;
    HalMimeHypercall(MIME_HC_IME_CONTROL, MIME_IME_ENABLE, on, 0, 0, 0, 0, nullptr);
}

void ImeFocusChanged(void)
{
    report_state();
    if (!g_ime.Composing)
        return;
    WND *w = WndLookup(g_ime.Window);
    if (w && target_window() == w)
        return;
    if (!w) {
        g_ime.Composing = FALSE;
        g_ime.CompLength = 0;
        g_ime.Window = nullptr;
        return;
    }
    UserReference(&w->Header);
    finish_composition(TRUE);
    UserDereference(&w->Header);
}

/* tells the host where text is entered, in client coordinates of a window of this thread. */
static void set_area(HWND hwnd, const LONG *area)
{
    WND *w = WndLookup(hwnd);
    W32THREAD *t = W32GetThread();
    if (!w || !t || w->Thread != t || !available())
        return;
    /* only the window the input method composes for matters. */
    WND *target = target_window();
    if (!target || (target != w && !WndIsChildOf(target, w) && !WndIsChildOf(w, target)))
        return;
    WND *top = WndTopLevel(w);
    if (!top)
        return;
    LONG rect[5] = {area[0] + w->ClientRect.left - top->WindowRect.left, area[1] + w->ClientRect.top - top->WindowRect.top,
                    area[2] + w->ClientRect.left - top->WindowRect.left, area[3] + w->ClientRect.top - top->WindowRect.top,
                    area[4] + w->ClientRect.left - top->WindowRect.left};
    /* the host takes physical pixels, at the scale of the monitor the window is on. */
    for (ULONG i = 0; i < RTL_NUMBER_OF(rect); i++)
        rect[i] = WndToPhysical(top, rect[i]);
    if (g_ime.AreaWindow == WndHandle(top) && !memcmp(rect, g_ime.Area, sizeof(rect)))
        return;
    g_ime.AreaWindow = WndHandle(top);
    memcpy(g_ime.Area, rect, sizeof(rect));
    HalMimeHypercall(MIME_HC_IME_AREA, (ULONG64)(ULONG_PTR)WndHandle(top), (ULONG64)(LONG64)rect[0],
                     (ULONG64)(LONG64)rect[1], (ULONG64)(LONG64)rect[2], (ULONG64)(LONG64)rect[3],
                     (ULONG64)(LONG64)rect[4], nullptr);
}

ULONG NTAPI NtUserMimeIme(ULONG op, ULONG_PTR a, ULONG_PTR b, PUCHAR buffer, ULONG size)
{
    ULONG result = 0;
    UserEnter();
    W32THREAD *t = W32GetThread();
    switch (op) {
    case MIME_IME_AVAILABLE:
        result = available();
        break;
    case MIME_IME_DISABLE: {
        if (!t)
            break;
        DWORD tid = (DWORD)a;
        if (tid == (DWORD)-1) {
            if (t->Process)
                t->Process->ImeDisabled = TRUE;
            report_state();
            result = 1;
        } else if (tid == 0) {
            t->ImeDisabled = TRUE;
            report_state();
            result = 1;
        } else {
            W32THREAD *target = W32LookupThread((HANDLE)(ULONG_PTR)tid);
            if (target && target->Process == t->Process) {
                target->ImeDisabled = TRUE;
                report_state();
                result = 1;
            }
        }
        break;
    }
    case MIME_IME_AREA: {
        LONG area[5];
        if (buffer && size >= sizeof(area) && NT_SUCCESS(MimeCopyFromUser(area, buffer, sizeof(area)))) {
            set_area((HWND)a, area);
            result = 1;
        }
        break;
    }
    case MIME_IME_TSF: {
        if (!t)
            break;
        if (b == MIME_TSF_SET_THREAD) {
            UCHAR state = (UCHAR)(a & 0x0F);
            if (state > MIME_TSF_DISABLED)
                break;
            t->TsfState = state;
            t->TsfKeyboardDisabled = (a & MIME_TSF_KB_DISABLED) != 0;
            report_state();
            result = 1;
            break;
        }
        if ((b & ~(ULONG_PTR)0xFF) == MIME_TSF_SET_WINDOW) {
            UCHAR state = (UCHAR)(b & 0xFF);
            WND *w = WndLookup((HWND)a);
            if (state > MIME_TSF_DISABLED || !w || w->Thread != t)
                break;
            if (w->TsfState != state) {
                w->TsfState = state;
                report_state();
            }
            result = 1;
            break;
        }
        if (b != 0)
            break;
        WND *sink = a ? WndLookup((HWND)a) : nullptr;
        if (a && (!sink || sink->Thread != t))
            break;
        t->TsfSink = sink ? (HWND)a : nullptr;
        if (!sink) {
            t->TsfState = MIME_TSF_NONE;
            t->TsfKeyboardDisabled = FALSE;
        }
        report_state();
        result = 1;
        break;
    }
    case MIME_IME_PENDING: {
        ULONG bytes = g_ime.PendingLength * sizeof(WCHAR);
        if (buffer && size) {
            ULONG n = bytes < size ? bytes : size;
            if (n && !NT_SUCCESS(MimeCopyToUser(buffer, g_ime.Pending, n)))
                break;
            result = n;
        } else {
            result = bytes;
        }
        break;
    }
    case MIME_IME_RESET: {
        WND *target = target_window();
        if (target && target->Thread == t && available())
            HalMimeHypercall(MIME_HC_IME_CONTROL, MIME_IME_CANCEL, (ULONG64)(ULONG_PTR)WndHandle(target), 0, 0, 0, 0,
                             nullptr);
        result = 1;
        break;
    }
    case MIME_IME_NOTIFY:
        if (g_ime.Composing) {
            WND *w = WndLookup(g_ime.Window);
            if (w && w->Thread == t) {
                finish_composition(a == CPS_COMPLETE);
                result = 1;
            }
        }
        break;
    case MIME_IME_GET: {
        WND *w = g_ime.Composing || g_ime.ResultLength ? WndLookup(g_ime.Window) : nullptr;
        /* the composition belongs to the thread of the window it composes for. */
        if (!w || w->Thread != t)
            break;
        const VOID *data = nullptr;
        ULONG bytes = 0;
        switch (a) {
        case GCS_COMPSTR:
        case GCS_COMPREADSTR:
            data = g_ime.Comp;
            bytes = g_ime.CompLength * sizeof(WCHAR);
            break;
        case GCS_COMPATTR:
        case GCS_COMPREADATTR:
            data = g_ime.Attr;
            bytes = g_ime.CompLength;
            break;
        case GCS_COMPCLAUSE:
        case GCS_COMPREADCLAUSE:
            data = g_ime.Clause;
            bytes = g_ime.CompLength ? g_ime.ClauseCount * sizeof(ULONG) : 0;
            break;
        case GCS_RESULTSTR:
        case GCS_RESULTREADSTR:
            data = g_ime.Result;
            bytes = g_ime.ResultLength * sizeof(WCHAR);
            break;
        case GCS_RESULTCLAUSE:
        case GCS_RESULTREADCLAUSE: {
            static ULONG clause[2];
            clause[0] = 0;
            clause[1] = g_ime.ResultLength;
            data = clause;
            bytes = g_ime.ResultLength ? sizeof(clause) : 0;
            break;
        }
        case GCS_CURSORPOS:
            result = g_ime.Cursor;
            goto done;
        case GCS_DELTASTART:
            result = g_ime.DeltaStart;
            goto done;
        default:
            goto done;
        }
        if (buffer && size) {
            ULONG n = bytes < size ? bytes : size;
            if (a == GCS_COMPSTR || a == GCS_COMPREADSTR || a == GCS_RESULTSTR || a == GCS_RESULTREADSTR)
                n &= ~1u;
            if (n && !NT_SUCCESS(MimeCopyToUser(buffer, data, n)))
                break;
            result = n;
        } else {
            result = bytes;
        }
        break;
    }
    }
done:
    UserLeave();
    return result;
}

/* ------------------------------------------------------------------ the hot keys of input methods */

#define ISHK_REMOVE 1
#define ISHK_ADD 2
#define ISHK_CLEAR 3
#define MOD_IGNORE_ALL_MODIFIER 0x0400
#define MOD_SIDES 0xC000
#ifndef ERROR_HOTKEY_ALREADY_REGISTERED
#define ERROR_HOTKEY_ALREADY_REGISTERED 1409L
#endif
#ifndef ERROR_HOTKEY_NOT_REGISTERED
#define ERROR_HOTKEY_NOT_REGISTERED 1419L
#endif

typedef struct IME_HOT_KEY {
    struct IME_HOT_KEY *Next;
    ULONG Id;
    UINT Vk;
    UINT Modifiers;
    HKL Layout;
} IME_HOT_KEY;

static IME_HOT_KEY *g_hot_keys;

/* the language the hot keys of an identifier belong to: 0x10 to 0x8F are four ranges of 0x20, one per language. */
static USHORT hot_key_language(ULONG id)
{
    static const USHORT languages[9] = {0, 0x0804, 0x0804, 0x0411, 0x0411, 0x0412, 0x0412, 0x0404, 0x0404};
    return id - 0x10 <= 0x7F ? languages[id >> 4] : 0;
}

static IME_HOT_KEY *hot_key_by_id(ULONG id)
{
    for (IME_HOT_KEY *key = g_hot_keys; key; key = key->Next)
        if (key->Id == id)
            return key;
    return nullptr;
}

/* a hot key of the same key and modifiers that the language would clash with, as FindImeHotKeyByKeyWithLang. */
static IME_HOT_KEY *hot_key_by_key(UINT modifiers, UINT sides, UINT vk, USHORT language)
{
    for (IME_HOT_KEY *key = g_hot_keys; key; key = key->Next) {
        if (key->Vk != vk)
            continue;
        BOOLEAN any = (key->Modifiers & MOD_IGNORE_ALL_MODIFIER) != 0;
        if (!any && (key->Modifiers & 0xF) != modifiers)
            continue;
        if ((key->Modifiers & MOD_SIDES) != sides && !(sides & key->Modifiers & MOD_SIDES) && !any)
            continue;
        USHORT other = hot_key_language(key->Id);
        if (other == language || !other)
            return key;
    }
    return nullptr;
}

/*
 * ImmSetHotKey and the hot keys user32 sets when a layout loads, as SetImeHotKey of win32kfull 26300 keeps them: a
 * list in the order they were added, one hot key per identifier, and a key no two of one language share.
 */
BOOL NTAPI NtUserSetImeHotKey(ULONG id, UINT modifiers, UINT vk, HKL layout, ULONG action)
{
    BOOL result = FALSE;
    ULONG error = 0;
    UserEnter();
    switch (action) {
    case ISHK_REMOVE: {
        IME_HOT_KEY **link = &g_hot_keys;
        while (*link && (*link)->Id != id)
            link = &(*link)->Next;
        if (!*link) {
            error = ERROR_INVALID_PARAMETER;
            break;
        }
        IME_HOT_KEY *key = *link;
        *link = key->Next;
        W32Free(key);
        result = TRUE;
        break;
    }
    case ISHK_ADD: {
        if ((USHORT)vk == VK_PACKET)
            break;
        IME_HOT_KEY *key = hot_key_by_key(modifiers & 0xF, modifiers & MOD_SIDES, vk, hot_key_language(id));
        if (key && key->Id != id) {
            error = ERROR_HOTKEY_ALREADY_REGISTERED;
            break;
        }
        if (!key)
            key = hot_key_by_id(id);
        if (!key) {
            key = W32Alloc(sizeof(*key));
            if (!key) {
                error = ERROR_OUTOFMEMORY;
                break;
            }
            key->Id = id;
            IME_HOT_KEY **link = &g_hot_keys;
            while (*link)
                link = &(*link)->Next;
            *link = key;
        }
        key->Modifiers = modifiers;
        key->Vk = vk;
        key->Layout = layout;
        result = TRUE;
        break;
    }
    case ISHK_CLEAR:
        while (g_hot_keys) {
            IME_HOT_KEY *key = g_hot_keys;
            g_hot_keys = key->Next;
            W32Free(key);
        }
        result = TRUE;
        break;
    }
    UserLeave();
    if (error)
        W32SetLastError(error);
    return result;
}

BOOL NTAPI NtUserGetImeHotKey(ULONG id, UINT *user_modifiers, UINT *user_vk, HKL *user_layout)
{
    UINT modifiers = 0, vk = 0;
    HKL layout = nullptr;
    ULONG error = 0;
    UserEnter();
    IME_HOT_KEY *key = hot_key_by_id(id);
    if (!key) {
        error = ERROR_HOTKEY_NOT_REGISTERED;
    } else if (!user_layout && key->Layout) {
        error = ERROR_INVALID_PARAMETER;
    } else {
        modifiers = key->Modifiers;
        vk = key->Vk;
        layout = key->Layout;
    }
    UserLeave();
    if (error) {
        W32SetLastError(error);
        return FALSE;
    }
    if (!NT_SUCCESS(MimeCopyToUser(user_modifiers, &modifiers, sizeof(modifiers))) ||
        !NT_SUCCESS(MimeCopyToUser(user_vk, &vk, sizeof(vk))) ||
        (user_layout && !NT_SUCCESS(MimeCopyToUser(user_layout, &layout, sizeof(layout))))) {
        W32SetLastError(ERROR_NOACCESS);
        return FALSE;
    }
    return TRUE;
}
