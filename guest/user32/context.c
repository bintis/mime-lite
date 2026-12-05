/* A window retains its creator activation context in its owning process. */
#include "user32_private.h"
#define CONTEXT_BUCKETS 257
static DWORD create_tls=TLS_OUT_OF_INDEXES;
static USER_CREATE_CONTEXT *create_scope(void)
{
    if(create_tls==TLS_OUT_OF_INDEXES) {
        DWORD i=TlsAlloc();
        if(InterlockedCompareExchange((LONG*)&create_tls,(LONG)i,(LONG)TLS_OUT_OF_INDEXES)!=(LONG)TLS_OUT_OF_INDEXES) TlsFree(i);
    }
    return create_tls==TLS_OUT_OF_INDEXES ? nullptr:TlsGetValue(create_tls);
}
typedef struct WINDOW_CONTEXT {struct WINDOW_CONTEXT *Next;HWND Window;HANDLE Context;DWORD Thread;} WINDOW_CONTEXT;
static WINDOW_CONTEXT *contexts[CONTEXT_BUCKETS];
static SRWLOCK context_lock;
static volatile LONG context_count;
static unsigned bucket(HWND w){return ((ULONG_PTR)w>>2)%CONTEXT_BUCKETS;}
void UserBeginCreateContext(USER_CREATE_CONTEXT *scope)
{
    scope->Previous=create_scope();scope->Context=nullptr;scope->Window=nullptr;
    GetCurrentActCtx(&scope->Context);if(create_tls!=TLS_OUT_OF_INDEXES) TlsSetValue(create_tls,scope);
}
void UserEndCreateContext(USER_CREATE_CONTEXT *scope,HWND window)
{
    if(create_tls!=TLS_OUT_OF_INDEXES) TlsSetValue(create_tls,scope->Previous);
    if(!window && scope->Window) UserReleaseWindowContext(scope->Window);
    if(scope->Context) ReleaseActCtx(scope->Context);
}
void UserCaptureWindowContext(HWND hwnd,UINT msg)
{
    if(msg!=WM_NCCREATE) return;
    USER_CREATE_CONTEXT *creating=create_scope();if(!creating) return;
    if(!creating->Context)return;
    WINDOW_CONTEXT *entry=UserAlloc(sizeof(*entry));if(!entry) return;
    entry->Window=hwnd;entry->Context=creating->Context;entry->Thread=GetCurrentThreadId();
    if(entry->Context) AddRefActCtx(entry->Context);
    unsigned i=bucket(hwnd);AcquireSRWLockExclusive(&context_lock);
    entry->Next=contexts[i];contexts[i]=entry;InterlockedIncrement(&context_count);ReleaseSRWLockExclusive(&context_lock);
    creating->Window=hwnd;
}
HANDLE UserWindowContext(HWND hwnd,BOOL *found)
{
    HANDLE result=nullptr;
    PACTIVATION_CONTEXT_STACK stack=NtCurrentTeb()->ActivationContextStackPointer;
    *found=stack && stack->ActiveFrame && stack->ActiveFrame->ActivationContext;
    if(!__atomic_load_n(&context_count,__ATOMIC_ACQUIRE))return nullptr;
    AcquireSRWLockShared(&context_lock);
    for(WINDOW_CONTEXT *e=contexts[bucket(hwnd)];e;e=e->Next) if(e->Window==hwnd) {
        result=e->Context;*found=TRUE;if(result) AddRefActCtx(result);break;
    }
    ReleaseSRWLockShared(&context_lock);return result;
}
void UserReleaseWindowContext(HWND hwnd)
{
    if(!__atomic_load_n(&context_count,__ATOMIC_ACQUIRE))return;
    WINDOW_CONTEXT *dead=nullptr;AcquireSRWLockExclusive(&context_lock);
    for(WINDOW_CONTEXT **p=&contexts[bucket(hwnd)];*p;p=&(*p)->Next) if((*p)->Window==hwnd) {dead=*p;*p=dead->Next;InterlockedDecrement(&context_count);break;}
    ReleaseSRWLockExclusive(&context_lock);
    if(dead) {if(dead->Context) ReleaseActCtx(dead->Context);UserFree(dead);}
}
void UserFreeContextThread(DWORD tid)
{
    if(!__atomic_load_n(&context_count,__ATOMIC_ACQUIRE))return;
    WINDOW_CONTEXT *dead=nullptr;AcquireSRWLockExclusive(&context_lock);
    for(unsigned i=0;i<CONTEXT_BUCKETS;i++) for(WINDOW_CONTEXT **p=&contexts[i];*p;) {
        WINDOW_CONTEXT *e=*p;if(e->Thread==tid) {*p=e->Next;e->Next=dead;dead=e;InterlockedDecrement(&context_count);}else p=&e->Next;
    }
    ReleaseSRWLockExclusive(&context_lock);
    while(dead) {WINDOW_CONTEXT *e=dead;dead=e->Next;if(e->Context)ReleaseActCtx(e->Context);UserFree(e);}
}
