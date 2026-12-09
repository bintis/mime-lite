#include <mime/win32/roapi.h>
#include <mime/win32/objbase.h>
#include <mime/win32/winbase.h>
#include <mime/win32/winuser.h>
typedef struct REF {const struct {HRESULT(STDMETHODCALLTYPE*Query)(void*,REFIID,void**);ULONG(STDMETHODCALLTYPE*Add)(void*);ULONG(STDMETHODCALLTYPE*Release)(void*);HRESULT(STDMETHODCALLTYPE*Resolve)(void*,REFIID,void**);}*vt;} REF;
typedef HRESULT(WINAPI*GETREF)(DWORD,REFIID,IUnknown*,REF**);
WINOLEAPI HRESULT WINAPI CoCreateFreeThreadedMarshaler(IUnknown*,IUnknown**);
static const GUID complete_id={0x98ab9acb,0x38db,0x588f,{0xa5,0xf9,0x9f,0x48,0x4b,0x22,0,0xcd}};
static const GUID uint64_id={0x14da7de7,0x40df,0x5d4c,{0x82,0x3f,0xcf,0x31,6,0x25,0xad,0x39}};
static const GUID progress_id={0xcf0a03f6,0xa80a,0x5b46,{0x9c,0x80,0xf4,0xad,0x9e,0xd6,0xe2,0xd6}};
static const GUID marshal_id={3,0,0,{0xc0,0,0,0,0,0,0,0x46}};
static const GUID unknown_id={0xaabbccdd,1,2,{3,4,5,6,7,8,9,10}};
typedef struct PROGRESS{INT32 stage;UINT64 sent;IUnknown*total_sent;UINT64 received;IUnknown*total_received;UINT32 retries;}PROGRESS;
typedef struct OBJ OBJ;typedef struct IFACE{const void*const*vt;OBJ*o;}IFACE;
typedef struct VT VT;
typedef struct MARSHAL MARSHAL;
struct MARSHAL{const VT*lpVtbl;void*inner;LONG refs,calls;BOOL fail;};
typedef struct VT{HRESULT(STDMETHODCALLTYPE*Query)(MARSHAL*,REFIID,void**);ULONG(STDMETHODCALLTYPE*Add)(MARSHAL*);ULONG(STDMETHODCALLTYPE*Release)(MARSHAL*);HRESULT(STDMETHODCALLTYPE*GetClass)(MARSHAL*,REFIID,DWORD,void*,DWORD,GUID*);HRESULT(STDMETHODCALLTYPE*GetSize)(MARSHAL*,REFIID,DWORD,void*,DWORD,DWORD*);HRESULT(STDMETHODCALLTYPE*Marshal)(MARSHAL*,REFIID,DWORD,void*,DWORD,void*);HRESULT(STDMETHODCALLTYPE*Unmarshal)(MARSHAL*,void*,REFIID,void**);HRESULT(STDMETHODCALLTYPE*ReleaseData)(MARSHAL*,void*);HRESULT(STDMETHODCALLTYPE*Disconnect)(MARSHAL*,DWORD);}VT;
struct OBJ{IFACE c,u,h;LONG refs;DWORD owner,last,calls;UINT64 number;PROGRESS progress;IUnknown*ftm;MARSHAL*custom;REF*reenter;HRESULT reentered;};
static unsigned failures;static REF*ref;static HANDLE done,started;static OBJ object;static BOOL ftm_mode,release_mode;
static void check(BOOL ok,const char*s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,ok?"PASS ":"FAIL ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);failures+=!ok;}
static ULONG STDMETHODCALLTYPE add(IFACE*i){return InterlockedIncrement(&i->o->refs);}
static ULONG STDMETHODCALLTYPE rel(IFACE*i){LONG n=InterlockedDecrement(&i->o->refs);if(!n&&i->o->reenter){void*out=(void*)1;i->o->reentered=i->o->reenter->vt->Resolve(i->o->reenter,&complete_id,&out);if(SUCCEEDED(i->o->reentered)&&out)((IUnknown*)out)->lpVtbl->Release(out);}return n;}
static HRESULT STDMETHODCALLTYPE qi(IFACE*i,REFIID id,void**out){if(!out)return E_POINTER;*out=0;OBJ*o=i->o;
 if(IsEqualIID(id,&IID_IUnknown)||IsEqualIID(id,&complete_id))*out=&o->c;
 else if(IsEqualIID(id,&uint64_id))*out=&o->u;
 else if(IsEqualIID(id,&progress_id))*out=&o->h;
 else if(IsEqualIID(id,&marshal_id)&&o->custom){o->custom->lpVtbl->Add(o->custom);*out=o->custom;return S_OK;}
 else if(IsEqualIID(id,&marshal_id)&&o->ftm)return o->ftm->lpVtbl->QueryInterface(o->ftm,id,out);
 else return E_NOINTERFACE;
 add(*out);return S_OK;}
static HRESULT STDMETHODCALLTYPE ccall(IFACE*i,IUnknown*sender,UINT32 n){i->o->last=GetCurrentThreadId();i->o->number=n;i->o->calls++;return (HRESULT)0x123456;}
static HRESULT STDMETHODCALLTYPE ucall(IFACE*i,IUnknown*sender,UINT64 n){i->o->last=GetCurrentThreadId();i->o->number=n;i->o->calls++;return (HRESULT)0x123456;}
static HRESULT STDMETHODCALLTYPE hcall(IFACE*i,IUnknown*sender,PROGRESS p){i->o->last=GetCurrentThreadId();i->o->progress=p;i->o->calls++;return (HRESULT)0x123456;}
static const void*const cv[]={qi,add,rel,ccall},*const uv[]={qi,add,rel,ucall},*const hv[]={qi,add,rel,hcall};
static VT*inner_vt(void*inner){return (VT*)*(void***)inner;}
static ULONG STDMETHODCALLTYPE ma(MARSHAL*m);
static void mark(const char*s){HANDLE o=GetStdHandle(STD_OUTPUT_HANDLE);WriteFile(o,"MARK ",5,0,0);WriteFile(o,s,lstrlenA(s),0,0);WriteFile(o,"\r\n",2,0,0);}
static HRESULT STDMETHODCALLTYPE mq(MARSHAL*m,REFIID id,void**out){if(!out)return E_POINTER;*out=0;if(!IsEqualIID(id,&IID_IUnknown)&&!IsEqualIID(id,&marshal_id))return E_NOINTERFACE;*out=m;ma(m);return S_OK;}
static ULONG STDMETHODCALLTYPE ma(MARSHAL*m){return (ULONG)InterlockedIncrement(&m->refs);}
static ULONG STDMETHODCALLTYPE mr(MARSHAL*m){LONG n=InterlockedDecrement(&m->refs);if(!n){if(m->inner)inner_vt(m->inner)->Release((MARSHAL*)m->inner);HeapFree(GetProcessHeap(),0,m);}return n;}
static const GUID standard_marshal={0x00000309,0,0,{0xc0,0,0,0,0,0,0,0x46}};
static HRESULT STDMETHODCALLTYPE mgc(MARSHAL*m,REFIID id,DWORD f,void*p,DWORD gr,GUID*out){mark("class");m->calls++;if(!m->inner){*out=standard_marshal;return S_OK;}return inner_vt(m->inner)->GetClass((MARSHAL*)m->inner,id,f,p,gr,out);}
static HRESULT STDMETHODCALLTYPE mgs(MARSHAL*m,REFIID id,DWORD f,void*p,DWORD gr,DWORD*out){mark("size");m->calls++;if(!m->inner){*out=0;return S_OK;}return inner_vt(m->inner)->GetSize((MARSHAL*)m->inner,id,f,p,gr,out);}
static HRESULT STDMETHODCALLTYPE mm(MARSHAL*m,REFIID id,DWORD f,void*p,DWORD gr,void*s){mark("stream");m->calls++;if(m->fail)return E_NOTIMPL;return inner_vt(m->inner)->Marshal((MARSHAL*)m->inner,id,f,p,gr,s);}
static HRESULT STDMETHODCALLTYPE mu(MARSHAL*m,void*s,REFIID id,void**out){m->calls++;if(m->fail)return E_NOTIMPL;return inner_vt(m->inner)->Unmarshal((MARSHAL*)m->inner,s,id,out);}
static HRESULT STDMETHODCALLTYPE mrd(MARSHAL*m,void*s){m->calls++;if(m->fail)return E_NOTIMPL;return inner_vt(m->inner)->ReleaseData((MARSHAL*)m->inner,s);}
static HRESULT STDMETHODCALLTYPE md(MARSHAL*m,DWORD f){m->calls++;if(m->fail)return E_NOTIMPL;return inner_vt(m->inner)->Disconnect((MARSHAL*)m->inner,f);}
static const VT mv={mq,ma,mr,mgc,mgs,mm,mu,mrd,md};
static MARSHAL*wrap(IUnknown*ftm){MARSHAL*m=HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(*m));if(!m)return 0;m->lpVtbl=&mv;m->refs=100;return m;}
static void release(void*p){if(p)((IUnknown*)p)->lpVtbl->Release(p);}
static DWORD WINAPI consumer(void*arg){RoInitialize(1);SetEvent(started);if(release_mode){ref->vt->Release(ref);SetEvent(done);RoUninitialize();return 0;}
 void*c=0,*u=0,*h=0;check(ref->vt->Resolve(ref,&complete_id,&c)==S_OK&&c,"resolve captured completed interface");check(ref->vt->Resolve(ref,&uint64_id,&u)==S_OK&&u,"resolve second interface subobject");check(ref->vt->Resolve(ref,&progress_id,&h)==S_OK&&h,"resolve third interface subobject");
 if(c&&u){IUnknown*x=0,*y=0;((IUnknown*)c)->lpVtbl->QueryInterface(c,&IID_IUnknown,(void**)&x);((IUnknown*)u)->lpVtbl->QueryInterface(u,&IID_IUnknown,(void**)&y);check(x==y,"resolved interfaces share canonical IUnknown identity");release(x);release(y);}
 typedef HRESULT(STDMETHODCALLTYPE*U32)(void*,IUnknown*,UINT32);typedef HRESULT(STDMETHODCALLTYPE*U64)(void*,IUnknown*,UINT64);typedef HRESULT(STDMETHODCALLTYPE*HP)(void*,IUnknown*,PROGRESS);
 if(c)check(((U32)(*(void***)c)[3])(c,(IUnknown*)&object.c,0xf1234567)==(HRESULT)0x123456&&object.number==0xf1234567,"uint32 delegate value, real object argument and HRESULT");
 if(u)check(((U64)(*(void***)u)[3])(u,(IUnknown*)&object.u,0x1234567887654321ull)==(HRESULT)0x123456&&object.number==0x1234567887654321ull,"uint64 delegate preserves high half and object argument");
 if(h){PROGRESS p={11,0x1234567887654321ull,0,0x8765432112345678ull,0,3};check(((HP)(*(void***)h)[3])(h,(IUnknown*)&object.h,p)==(HRESULT)0x123456&&object.progress.stage==11&&object.progress.sent==p.sent&&object.progress.received==p.received&&object.progress.retries==3,"HttpProgress struct ABI all scalar fields and object argument");}
 check(ftm_mode?object.last==GetCurrentThreadId():object.last==object.owner,"FTM direct or standard owning STA dispatch");void*bad=(void*)1;check(ref->vt->Resolve(ref,&unknown_id,&bad)==E_NOINTERFACE&&!bad,"unsupported secondary IID is rejected");release(c);release(u);release(h);ref->vt->Release(ref);SetEvent(done);RoUninitialize();return 0;}
static void init(void){object=(OBJ){.c={cv,&object},.u={uv,&object},.h={hv,&object},.refs=1,.owner=GetCurrentThreadId()};done=CreateEventW(0,1,0,0);started=CreateEventW(0,1,0,0);}
static void pump(HANDLE thread){DWORD end=GetTickCount()+10000;while(WaitForSingleObject(done,0)!=0&&GetTickCount()<end){MSG m;while(PeekMessageW(&m,0,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}Sleep(1);}check(WaitForSingleObject(thread,1000)==0,"consumer finishes within deadline");CloseHandle(thread);CloseHandle(done);CloseHandle(started);}
void mainCRTStartup(void){GETREF get=(GETREF)GetProcAddress(LoadLibraryW(L"combase.dll"),"RoGetAgileReference");
 for(int mode=0;mode<2;mode++){RoInitialize(0);init();ftm_mode=mode!=0;release_mode=FALSE;if(mode)check(CoCreateFreeThreadedMarshaler((IUnknown*)&object.c,&object.ftm)==S_OK,"aggregate FTM without agile marker");check(get&&get(0,&complete_id,(IUnknown*)&object.c,&ref)==S_OK&&ref,"create agile reference");HANDLE thread=CreateThread(0,0,consumer,0,0,0);pump(thread);check(object.refs==1,"all proxy and marshal references released");release(object.ftm);RoUninitialize();}
 RoInitialize(0);init();ftm_mode=FALSE;release_mode=TRUE;check(get(0,&complete_id,(IUnknown*)&object.c,&ref)==S_OK,"create reference for apartment teardown");object.reenter=ref;rel(&object.c);HANDLE thread=CreateThread(0,0,consumer,0,0,0);WaitForSingleObject(started,1000);Sleep(50);RoUninitialize();check(WaitForSingleObject(thread,3000)==0,"queued final Release drains during STA uninitialize without pump");check(object.refs==0&&FAILED(object.reentered),"teardown releases handler and reentrant Resolve fails safely");CloseHandle(thread);CloseHandle(done);CloseHandle(started);
 unsigned n=failures;check(!n,"BATCH9C AGILE REFERENCE REGRESSION PASS");ExitProcess(n!=0);}
