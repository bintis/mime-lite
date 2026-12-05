
/* Async delegate proxy/stub uses the existing COM identity and apartment dispatcher.
 * Interface arguments are marshaled as IUnknown object references, never copied pointers. */
#include "orpc.h"
MIME_DEFINE_GUID(Agile_IID_Completed_U64_U64, 0xD2024E41, 0x5500, 0x5B5A, 0xBA, 0x46, 0xCB, 0x70, 0x09, 0x59, 0x6A, 0x2F);
MIME_DEFINE_GUID(Agile_IID_Progress_U64_U64, 0xFFB2B65D, 0x4120, 0x5D13, 0x82, 0x6D, 0x10, 0x78, 0x51, 0xE6, 0xBB, 0x1C);
MIME_DEFINE_GUID(Agile_IID_Completed_Buffer_U64, 0xABC81235, 0x39C7, 0x59BF, 0x99, 0x48, 0x2D, 0x14, 0xA9, 0x3D, 0x40, 0xFD);
MIME_DEFINE_GUID(Agile_IID_Progress_Buffer_U64, 0xD17F5EB6, 0xB422, 0x5E26, 0xA8, 0x17, 0x7E, 0x0F, 0xD0, 0x8F, 0x75, 0xD5);
MIME_DEFINE_GUID(Agile_IID_Completed_Stream_U64, 0x8DB69706, 0x3DD1, 0x5A28, 0x98, 0x6A, 0x93, 0xBE, 0x07, 0x76, 0xD9, 0xC3);
MIME_DEFINE_GUID(Agile_IID_Progress_Stream_U64, 0xF9B2E7F6, 0x762F, 0x50DB, 0x95, 0xDD, 0x7F, 0x6C, 0x6E, 0xC4, 0x70, 0x90);
MIME_DEFINE_GUID(Agile_IID_Completed_String_U64, 0xBD75EEBE, 0xE7B5, 0x5AF6, 0x84, 0x15, 0xA4, 0xB9, 0xC9, 0x04, 0x52, 0x02);
MIME_DEFINE_GUID(Agile_IID_Progress_String_U64, 0x14DA7DE7, 0x40DF, 0x5D4C, 0x82, 0x3F, 0xCF, 0x31, 0x06, 0x25, 0xAD, 0x39);
MIME_DEFINE_GUID(Agile_IID_Completed_Buffer_U32, 0x06386A7A, 0xE009, 0x5B0B, 0xAB, 0x68, 0xA8, 0xE4, 0x8B, 0x51, 0x66, 0x47);
MIME_DEFINE_GUID(Agile_IID_Progress_Buffer_U32, 0xBF666554, 0x7605, 0x5D9A, 0xB1, 0x4E, 0x18, 0xD8, 0xC8, 0x47, 0x2A, 0xFE);
MIME_DEFINE_GUID(Agile_IID_Completed_Response, 0xBEADB572, 0xF9A3, 0x5E93, 0xB6, 0xCA, 0xE3, 0x11, 0xB6, 0x59, 0x33, 0xFC);
MIME_DEFINE_GUID(Agile_IID_Progress_Response, 0x68E4606A, 0x76EC, 0x5816, 0xB2, 0xFE, 0xA0, 0x4E, 0xCD, 0xE4, 0x12, 0x6A);
MIME_DEFINE_GUID(Agile_IID_Completed_Buffer_HP, 0xB0CF2F85, 0x6992, 0x52BE, 0x8F, 0x0B, 0x93, 0x96, 0x4B, 0x14, 0xD9, 0x63);
MIME_DEFINE_GUID(Agile_IID_Progress_Buffer_HP, 0x9EB2B852, 0xE019, 0x5440, 0x8F, 0x88, 0x0D, 0xD7, 0xD5, 0x6F, 0xEA, 0x47);
MIME_DEFINE_GUID(Agile_IID_Completed_Stream_HP, 0x504A34EC, 0x5499, 0x5A16, 0xBF, 0xFC, 0x3C, 0xCB, 0x64, 0xA3, 0x54, 0x7A);
MIME_DEFINE_GUID(Agile_IID_Progress_Stream_HP, 0x04682E89, 0x6E8B, 0x54B1, 0xA4, 0x66, 0x43, 0x2E, 0x13, 0x0C, 0xF9, 0xA6);
MIME_DEFINE_GUID(Agile_IID_Completed_String_HP, 0x98AB9ACB, 0x38DB, 0x588F, 0xA5, 0xF9, 0x9F, 0x48, 0x4B, 0x22, 0x00, 0xCD);
MIME_DEFINE_GUID(Agile_IID_Progress_String_HP, 0xCF0A03F6, 0xA80A, 0x5B46, 0x9C, 0x80, 0xF4, 0xAD, 0x9E, 0xD6, 0xE2, 0xD6);
MIME_DEFINE_GUID(Agile_IID_Completed_RequestResult, 0xFDFC3D8F, 0x08BB, 0x5D82, 0xBF, 0xDE, 0xAE, 0x09, 0x2E, 0x7E, 0x3F, 0xE1);
MIME_DEFINE_GUID(Agile_IID_Progress_RequestResult, 0x167F8EDA, 0x2A7A, 0x56A2, 0xBB, 0xA3, 0x76, 0xD7, 0x8E, 0x24, 0xF1, 0x3D);
MIME_DEFINE_GUID(Agile_IID_Completed_GetBufferResult, 0x6BEC534A, 0x1901, 0x5FA2, 0x96, 0x86, 0x9A, 0x51, 0x0F, 0x6B, 0x12, 0x17);
MIME_DEFINE_GUID(Agile_IID_Progress_GetBufferResult, 0x43624279, 0x9A68, 0x5052, 0xA9, 0xDE, 0x19, 0x56, 0x9B, 0x54, 0x81, 0x8A);
MIME_DEFINE_GUID(Agile_IID_Completed_GetInputStreamResult, 0x789B1519, 0x4AE1, 0x5475, 0xBB, 0x01, 0x67, 0x34, 0xCA, 0xD4, 0x78, 0xFF);
MIME_DEFINE_GUID(Agile_IID_Progress_GetInputStreamResult, 0x5D399E45, 0x63AA, 0x52F7, 0xBB, 0xB6, 0xC7, 0x18, 0xCA, 0x64, 0xBD, 0x2A);
MIME_DEFINE_GUID(Agile_IID_Completed_GetStringResult, 0x625DF3B5, 0xBFF7, 0x517A, 0x93, 0x59, 0x1D, 0xC2, 0x8F, 0xB0, 0xF5, 0x86);
MIME_DEFINE_GUID(Agile_IID_Progress_GetStringResult, 0x43516920, 0xBBFC, 0x5BA6, 0x9D, 0x59, 0x8A, 0xF3, 0x4F, 0xC9, 0x7B, 0x4E);
static ULONG delegate_kind(REFIID iid)
{
    if (IsEqualIID(iid, &Agile_IID_Completed_U64_U64)) return 1;
    if (IsEqualIID(iid, &Agile_IID_Progress_U64_U64)) return 2;
    if (IsEqualIID(iid, &Agile_IID_Completed_Buffer_U64)) return 1;
    if (IsEqualIID(iid, &Agile_IID_Progress_Buffer_U64)) return 2;
    if (IsEqualIID(iid, &Agile_IID_Completed_Stream_U64)) return 1;
    if (IsEqualIID(iid, &Agile_IID_Progress_Stream_U64)) return 2;
    if (IsEqualIID(iid, &Agile_IID_Completed_String_U64)) return 1;
    if (IsEqualIID(iid, &Agile_IID_Progress_String_U64)) return 2;
    if (IsEqualIID(iid, &Agile_IID_Completed_Buffer_U32)) return 1;
    if (IsEqualIID(iid, &Agile_IID_Progress_Buffer_U32)) return 1;
    if (IsEqualIID(iid, &Agile_IID_Completed_Response)) return 1;
    if (IsEqualIID(iid, &Agile_IID_Progress_Response)) return 3;
    if (IsEqualIID(iid, &Agile_IID_Completed_Buffer_HP)) return 1;
    if (IsEqualIID(iid, &Agile_IID_Progress_Buffer_HP)) return 3;
    if (IsEqualIID(iid, &Agile_IID_Completed_Stream_HP)) return 1;
    if (IsEqualIID(iid, &Agile_IID_Progress_Stream_HP)) return 3;
    if (IsEqualIID(iid, &Agile_IID_Completed_String_HP)) return 1;
    if (IsEqualIID(iid, &Agile_IID_Progress_String_HP)) return 3;
    if (IsEqualIID(iid, &Agile_IID_Completed_RequestResult)) return 1;
    if (IsEqualIID(iid, &Agile_IID_Progress_RequestResult)) return 3;
    if (IsEqualIID(iid, &Agile_IID_Completed_GetBufferResult)) return 1;
    if (IsEqualIID(iid, &Agile_IID_Progress_GetBufferResult)) return 3;
    if (IsEqualIID(iid, &Agile_IID_Completed_GetInputStreamResult)) return 1;
    if (IsEqualIID(iid, &Agile_IID_Progress_GetInputStreamResult)) return 3;
    if (IsEqualIID(iid, &Agile_IID_Completed_GetStringResult)) return 1;
    if (IsEqualIID(iid, &Agile_IID_Progress_GetStringResult)) return 3;
    return 0;
}


typedef struct PROGRESS {INT32 Stage;UINT64 Sent;IUnknown *TotalSent;UINT64 Received;IUnknown *TotalReceived;UINT32 Retries;} PROGRESS;
typedef struct WIRE {ULONG Magic,Kind,Stage,Retries;UINT64 Number,Sent,Received;ULONG Length[3];} WIRE;
typedef struct PROXY {IRpcProxyBuffer Buffer;const void *const *Vtbl;LONG Refs;IUnknown *Outer;IRpcChannelBuffer *Channel;IID Iid;} PROXY;
typedef struct STUB {IRpcStubBuffer Buffer;LONG Refs;IUnknown *Server;IID Iid;} STUB;
static void release(IUnknown*p){if(p)p->lpVtbl->Release(p);}
static PROXY *proxy(void*p){return CONTAINING_RECORD(p,PROXY,Vtbl);}
static HRESULT STDMETHODCALLTYPE iq(void*p,REFIID iid,void**out){return proxy(p)->Outer->lpVtbl->QueryInterface(proxy(p)->Outer,iid,out);}
static ULONG STDMETHODCALLTYPE ia(void*p){return proxy(p)->Outer->lpVtbl->AddRef(proxy(p)->Outer);}
static ULONG STDMETHODCALLTYPE ir(void*p){return proxy(p)->Outer->lpVtbl->Release(proxy(p)->Outer);}
static HRESULT pack(IUnknown*object,IStream**stream,BYTE**bytes,ULONG*size)
{
    *stream=nullptr;*bytes=nullptr;*size=0;if(!object)return S_OK;
    HRESULT hr=CreateStreamOnHGlobal(nullptr,TRUE,stream);
    if(SUCCEEDED(hr))hr=OrpcMarshal(*stream,&IID_IUnknown,object,MSHCTX_LOCAL,MSHLFLAGS_TABLESTRONG);
    if(FAILED(hr))return hr;
    LARGE_INTEGER zero={};ULARGE_INTEGER end={};hr=(*stream)->lpVtbl->Seek(*stream,zero,STREAM_SEEK_END,&end);
    if(SUCCEEDED(hr)&&(end.QuadPart>65536||!end.QuadPart))hr=E_INVALIDARG;
    if(SUCCEEDED(hr)){*size=(ULONG)end.QuadPart;*bytes=OleAlloc(*size);if(!*bytes)hr=E_OUTOFMEMORY;}
    if(SUCCEEDED(hr)){ULONG got=0;(*stream)->lpVtbl->Seek(*stream,zero,STREAM_SEEK_SET,nullptr);hr=(*stream)->lpVtbl->Read(*stream,*bytes,*size,&got);if(SUCCEEDED(hr)&&got!=*size)hr=E_FAIL;}
    return hr;
}
static HRESULT unpack(const BYTE*bytes,ULONG size,IUnknown**out)
{
    *out = nullptr;
    if (!size)
        return S_OK;
    OBJREF_HEAD head;
    const ULONG bindings_offset = sizeof(head) + sizeof(STDOBJREF);
    USHORT bindings[2];
    if (size < bindings_offset + sizeof(bindings) || size > 65536)
        return RPC_E_INVALID_OBJREF_HR;
    memcpy(&head, bytes, sizeof(head));
    memcpy(bindings, bytes + bindings_offset, sizeof(bindings));
    if (head.Signature != OBJREF_SIGNATURE || head.Flags != OBJREF_STANDARD ||
        !IsEqualIID(&head.Iid, &IID_IUnknown) ||
        size - bindings_offset - sizeof(bindings) != bindings[0] * sizeof(WCHAR) ||
        bindings[1] >= bindings[0])
        return RPC_E_INVALID_OBJREF_HR;

    IStream *stream = nullptr;
    HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
    if (FAILED(hr))
        return hr;
    ULONG written = 0;
    ULONG body_size = size - sizeof(head);
    hr = stream->lpVtbl->Write(stream, bytes + sizeof(head), body_size, &written);
    if (SUCCEEDED(hr) && written != body_size)
        hr = E_FAIL;
    if (SUCCEEDED(hr)) {
        LARGE_INTEGER zero = {};
        hr = stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, nullptr);
    }
    if (SUCCEEDED(hr))
        hr = OrpcUnmarshalAfterHead(stream, &head, &IID_IUnknown, (void **)out);
    stream->lpVtbl->Release(stream);
    return hr;
}
static HRESULT call(void*self,IUnknown*sender,UINT64 number,const PROGRESS*progress)
{
    PROXY*p=proxy(self);IRpcChannelBuffer*ch=p->Channel;if(!ch)return (HRESULT)0x800401fd;ch->lpVtbl->AddRef(ch);
    WIRE w={.Magic=0x3947444d,.Kind=delegate_kind(&p->Iid),.Number=number};
    if(progress){w.Stage=progress->Stage;w.Retries=progress->Retries;w.Sent=progress->Sent;w.Received=progress->Received;}
    IUnknown *objects[3]={sender,progress?progress->TotalSent:nullptr,progress?progress->TotalReceived:nullptr};
    IStream*streams[3]={};BYTE*blobs[3]={};HRESULT hr=S_OK;ULONG total=sizeof(w);
    for(unsigned i=0;i<3&&SUCCEEDED(hr);i++){hr=pack(objects[i],&streams[i],&blobs[i],&w.Length[i]);total+=w.Length[i];}
    RPCOLEMESSAGE msg={.dataRepresentation=0x10,.iMethod=3,.cbBuffer=total};BOOL allocated=FALSE;
    if(SUCCEEDED(hr)){hr=ch->lpVtbl->GetBuffer(ch,&msg,&p->Iid);allocated=SUCCEEDED(hr);}
    if(SUCCEEDED(hr)){memcpy(msg.pvBuffer,&w,sizeof(w));BYTE*at=(BYTE*)msg.pvBuffer+sizeof(w);for(unsigned i=0;i<3;i++){if(w.Length[i])memcpy(at,blobs[i],w.Length[i]);at+=w.Length[i];}ULONG status=0;hr=ch->lpVtbl->SendReceive(ch,&msg,&status);if(SUCCEEDED(hr)){if(msg.cbBuffer!=4)hr=E_FAIL;else memcpy(&hr,msg.pvBuffer,4);}}
    if(allocated)ch->lpVtbl->FreeBuffer(ch,&msg);ch->lpVtbl->Release(ch);
    for(unsigned i=0;i<3;i++){if(streams[i]){LARGE_INTEGER zero={};streams[i]->lpVtbl->Seek(streams[i],zero,STREAM_SEEK_SET,nullptr);CoReleaseMarshalData(streams[i]);streams[i]->lpVtbl->Release(streams[i]);}OleFree(blobs[i]);}
    return hr;
}
static HRESULT STDMETHODCALLTYPE u32(void*p,IUnknown*s,UINT32 n){return call(p,s,n,nullptr);}
static HRESULT STDMETHODCALLTYPE u64(void*p,IUnknown*s,UINT64 n){return call(p,s,n,nullptr);}
static HRESULT STDMETHODCALLTYPE hp(void*p,IUnknown*s,PROGRESS n){return call(p,s,0,&n);}
static const void*const vtables[3][4]={{iq,ia,ir,u32},{iq,ia,ir,u64},{iq,ia,ir,hp}};
static ULONG STDMETHODCALLTYPE pa(IRpcProxyBuffer*b){return InterlockedIncrement(&((PROXY*)b)->Refs);}
static void STDMETHODCALLTYPE pd(IRpcProxyBuffer*b){PROXY*p=(PROXY*)b;IRpcChannelBuffer*c=InterlockedExchangePointer((void*volatile*)&p->Channel,nullptr);if(c)c->lpVtbl->Release(c);}
static ULONG STDMETHODCALLTYPE pr(IRpcProxyBuffer*b){PROXY*p=(PROXY*)b;ULONG n=InterlockedDecrement(&p->Refs);if(!n){pd(b);OleFree(p);}return n;}
static HRESULT STDMETHODCALLTYPE pq(IRpcProxyBuffer*b,REFIID iid,void**o){if(!o)return E_POINTER;*o=nullptr;if(IsEqualIID(iid,&IID_IUnknown)||IsEqualIID(iid,&IID_IRpcProxyBuffer)){*o=b;pa(b);return S_OK;}return E_NOINTERFACE;}
static HRESULT STDMETHODCALLTYPE pc(IRpcProxyBuffer*b,IRpcChannelBuffer*c){if(!c)return E_POINTER;c->lpVtbl->AddRef(c);pd(b);((PROXY*)b)->Channel=c;return S_OK;}
static const IRpcProxyBufferVtbl pvt={pq,pa,pr,pc,pd};
static ULONG STDMETHODCALLTYPE sa(IRpcStubBuffer*b){return InterlockedIncrement(&((STUB*)b)->Refs);}
static void STDMETHODCALLTYPE sd(IRpcStubBuffer*b){STUB*s=(STUB*)b;IUnknown*o=InterlockedExchangePointer((void*volatile*)&s->Server,nullptr);release(o);}
static ULONG STDMETHODCALLTYPE sr(IRpcStubBuffer*b){STUB*s=(STUB*)b;ULONG n=InterlockedDecrement(&s->Refs);if(!n){sd(b);OleFree(s);}return n;}
static HRESULT STDMETHODCALLTYPE sq(IRpcStubBuffer*b,REFIID iid,void**o){if(!o)return E_POINTER;*o=nullptr;if(IsEqualIID(iid,&IID_IUnknown)||IsEqualIID(iid,&IID_IRpcStubBuffer)){*o=b;sa(b);return S_OK;}return E_NOINTERFACE;}
static HRESULT STDMETHODCALLTYPE sc(IRpcStubBuffer*b,IUnknown*o){STUB*s=(STUB*)b;if(!o)return E_POINTER;IUnknown*x=nullptr;HRESULT hr=o->lpVtbl->QueryInterface(o,&s->Iid,(void**)&x);if(SUCCEEDED(hr)){sd(b);s->Server=x;}return hr;}
static HRESULT STDMETHODCALLTYPE si(IRpcStubBuffer*b,RPCOLEMESSAGE*m,IRpcChannelBuffer*c)
{
    STUB*s=(STUB*)b;if(!s->Server)return (HRESULT)0x800401fd;
    if(!m||!c||!m->pvBuffer||m->iMethod!=3||m->cbBuffer<sizeof(WIRE))return E_INVALIDARG;
    WIRE w;memcpy(&w,m->pvBuffer,sizeof(w));ULONG total=sizeof(w);
    if(w.Magic!=0x3947444d||w.Kind!=delegate_kind(&s->Iid))return E_INVALIDARG;
    for(unsigned i=0;i<3;i++){if(w.Length[i]>65536||w.Length[i]>m->cbBuffer-total)return E_INVALIDARG;total+=w.Length[i];}
    if(total!=m->cbBuffer)return E_INVALIDARG;
    IUnknown*objects[3]={};HRESULT hr=S_OK;const BYTE*at=(BYTE*)m->pvBuffer+sizeof(w);
    for(unsigned i=0;i<3&&SUCCEEDED(hr);i++){hr=unpack(at,w.Length[i],&objects[i]);at+=w.Length[i];}
    if(SUCCEEDED(hr)){
        void *invoke=(*(void***)s->Server)[3];
        if(w.Kind==1)hr=((HRESULT(STDMETHODCALLTYPE*)(void*,IUnknown*,UINT32))invoke)(s->Server,objects[0],(UINT32)w.Number);
        else if(w.Kind==2)hr=((HRESULT(STDMETHODCALLTYPE*)(void*,IUnknown*,UINT64))invoke)(s->Server,objects[0],w.Number);
        else {PROGRESS p={(INT32)w.Stage,w.Sent,objects[1],w.Received,objects[2],w.Retries};hr=((HRESULT(STDMETHODCALLTYPE*)(void*,IUnknown*,PROGRESS))invoke)(s->Server,objects[0],p);}
    }
    for(unsigned i=0;i<3;i++)release(objects[i]);m->cbBuffer=4;HRESULT allocated=c->lpVtbl->GetBuffer(c,m,&s->Iid);if(SUCCEEDED(allocated))memcpy(m->pvBuffer,&hr,4);return allocated;
}
static IRpcStubBuffer*STDMETHODCALLTYPE ss(IRpcStubBuffer*b,REFIID iid){return IsEqualIID(iid,&((STUB*)b)->Iid)&&((STUB*)b)->Server?b:nullptr;}
static ULONG STDMETHODCALLTYPE sn(IRpcStubBuffer*b){return ((STUB*)b)->Server?1:0;}
static HRESULT STDMETHODCALLTYPE sx(IRpcStubBuffer*b,void**o){if(!o)return E_POINTER;*o=((STUB*)b)->Server;return S_OK;}
static void STDMETHODCALLTYPE sy(IRpcStubBuffer*b,void*o){}
static const IRpcStubBufferVtbl svt={sq,sa,sr,sc,sd,si,ss,sn,sx,sy};
static HRESULT STDMETHODCALLTYPE fq(IPSFactoryBuffer*f,REFIID iid,void**o){if(!o)return E_POINTER;*o=nullptr;if(!IsEqualIID(iid,&IID_IUnknown)&&!IsEqualIID(iid,&IID_IPSFactoryBuffer))return E_NOINTERFACE;*o=f;return S_OK;}
static ULONG STDMETHODCALLTYPE fa(IPSFactoryBuffer*f){return 2;}static ULONG STDMETHODCALLTYPE fr(IPSFactoryBuffer*f){return 1;}
static HRESULT STDMETHODCALLTYPE fp(IPSFactoryBuffer*f,IUnknown*outer,REFIID iid,IRpcProxyBuffer**b,void**o){if(!b||!o)return E_POINTER;*b=nullptr;*o=nullptr;ULONG k=delegate_kind(iid);if(!k)return E_NOINTERFACE;PROXY*p=OleAllocZero(sizeof(*p));if(!p)return E_OUTOFMEMORY;p->Buffer.lpVtbl=&pvt;p->Vtbl=vtables[k-1];p->Refs=1;p->Outer=outer?outer:(IUnknown*)&p->Buffer;p->Iid=*iid;*b=&p->Buffer;*o=&p->Vtbl;ia(*o);return S_OK;}
static HRESULT STDMETHODCALLTYPE fs(IPSFactoryBuffer*f,REFIID iid,IUnknown*server,IRpcStubBuffer**b){if(!b)return E_POINTER;*b=nullptr;if(!delegate_kind(iid))return E_NOINTERFACE;STUB*s=OleAllocZero(sizeof(*s));if(!s)return E_OUTOFMEMORY;s->Buffer.lpVtbl=&svt;s->Refs=1;s->Iid=*iid;HRESULT hr=server?sc(&s->Buffer,server):S_OK;if(FAILED(hr)){sr(&s->Buffer);return hr;}*b=&s->Buffer;return S_OK;}
static const IPSFactoryBufferVtbl fvt={fq,fa,fr,fp,fs};static IPSFactoryBuffer factory={&fvt};
HRESULT OleDelegateFactory(REFIID iid,IPSFactoryBuffer**out){if(!delegate_kind(iid))return E_NOINTERFACE;*out=&factory;return S_OK;}
