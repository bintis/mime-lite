#include <mime/win32/d3d11.h>
static unsigned failures;
static void check(BOOL ok,const char *s){DWORD w;WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0);WriteFile(GetStdHandle((DWORD)-11),s,lstrlenA(s),&w,0);WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0);failures+=!ok;}
static void fill(D3D11_MAPPED_SUBRESOURCE m,UINT size,UINT value){for(UINT y=0;y<size;y++)for(UINT x=0;x<size;x++)((UINT*)((BYTE*)m.pData+y*m.RowPitch))[x]=value;}
void mainCRTStartup(void){
 ID3D11Device *d=0;ID3D11DeviceContext *c=0,*deferred=0;D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0;
 HRESULT hr=D3D11CreateDevice(0,D3D_DRIVER_TYPE_HARDWARE,0,0,&level,1,D3D11_SDK_VERSION,&d,0,&c);check(SUCCEEDED(hr)&&d&&c,"device");if(!d||!c)ExitProcess(1);
 check(SUCCEEDED(d->lpVtbl->CreateDeferredContext(d,0,&deferred)),"deferred context");
 for(unsigned mode=0;mode<2;mode++)for(unsigned reverse=0;reverse<2;reverse++){
  ID3D11Texture2D *t=0,*read=0;D3D11_TEXTURE2D_DESC desc={.Width=8,.Height=8,.MipLevels=3,.ArraySize=2,.Format=DXGI_FORMAT_R8G8B8A8_UNORM,.SampleDesc.Count=1,.Usage=D3D11_USAGE_DYNAMIC,.BindFlags=D3D11_BIND_SHADER_RESOURCE,.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE};
  hr=d->lpVtbl->CreateTexture2D(d,&desc,0,&t);check(SUCCEEDED(hr)&&t,"dynamic mip-array texture");if(!t)continue;
  desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;hr=d->lpVtbl->CreateTexture2D(d,&desc,0,&read);check(SUCCEEDED(hr)&&read,"readback texture");
  ID3D11DeviceContext *ctx=mode?deferred:c;
  for(unsigned sub=0;sub<6;sub++){D3D11_MAPPED_SUBRESOURCE m;hr=ctx->lpVtbl->Map(ctx,(ID3D11Resource*)t,sub,D3D11_MAP_WRITE_DISCARD,0,&m);check(SUCCEEDED(hr)&&m.pData,"concurrent subresource map");if(SUCCEEDED(hr))fill(m,8>>(sub%3),0xff000010+sub);}
  for(unsigned i=0;i<6;i++)ctx->lpVtbl->Unmap(ctx,(ID3D11Resource*)t,reverse?5-i:i);
  if(mode){ID3D11CommandList *list=0;hr=deferred->lpVtbl->FinishCommandList(deferred,FALSE,&list);check(SUCCEEDED(hr)&&list,"finish deferred writes");if(list){c->lpVtbl->ExecuteCommandList(c,list,FALSE);list->lpVtbl->Release(list);}}
  c->lpVtbl->CopyResource(c,(ID3D11Resource*)read,(ID3D11Resource*)t);
  for(unsigned sub=0;sub<6;sub++){D3D11_MAPPED_SUBRESOURCE m;hr=c->lpVtbl->Map(c,(ID3D11Resource*)read,sub,D3D11_MAP_READ,0,&m);check(SUCCEEDED(hr)&&m.pData,"readback map");if(SUCCEEDED(hr)){unsigned size=8>>(sub%3);check(*(UINT*)m.pData==0xff000010+sub&&*(UINT*)((BYTE*)m.pData+(size-1)*m.RowPitch+(size-1)*4)==0xff000010+sub,"all mip/layer pixels survive unmap ordering");c->lpVtbl->Unmap(c,(ID3D11Resource*)read,sub);}}
  read->lpVtbl->Release(read);t->lpVtbl->Release(t);
 }
 if(deferred)deferred->lpVtbl->Release(deferred);c->lpVtbl->ClearState(c);c->lpVtbl->Flush(c);c->lpVtbl->Release(c);d->lpVtbl->Release(d);check(!failures,"REGRESSION PASS");ExitProcess(!!failures);
}
