#define mainCRTStartup batch8d_full_main
#include "batch8d-lazy-blend.c"
#undef mainCRTStartup
void mainCRTStartup(void){
 setup();enum{side=1024,count=40};UINT *pixels=HeapAlloc(GetProcessHeap(),0,side*side*4);require(pixels!=0,"texture data",E_OUTOFMEMORY);for(UINT i=0;i<side*side;i++)pixels[i]=0xff40b020;
 D3D11_TEXTURE2D_DESC td={.Width=side,.Height=side,.MipLevels=1,.ArraySize=1,.Format=format,.SampleDesc.Count=1,.Usage=D3D11_USAGE_IMMUTABLE,.BindFlags=D3D11_BIND_SHADER_RESOURCE};D3D11_SUBRESOURCE_DATA data={pixels,side*4,side*side*4};ID3D11Texture2D *textures[count];ID3D11ShaderResourceView *views[count];
 out("MEMORY STAGE device\r\n");Sleep(1200);
 for(UINT i=0;i<count;i++){textures[i]=texture(td,&data);CREATE(dev->lpVtbl->CreateShaderResourceView(dev,(ID3D11Resource*)textures[i],0,&views[i]),views[i]);}HeapFree(GetProcessHeap(),0,pixels);ctx->lpVtbl->Flush(ctx);out("MEMORY STAGE unused-160MiB\r\n");Sleep(1200);
 draw_read(views[0],ps_2d,0xff40b020,0xff40b020);out("MEMORY STAGE first-use\r\n");Sleep(1200);
 for(UINT i=0;i<count;i++){views[i]->lpVtbl->Release(views[i]);textures[i]->lpVtbl->Release(textures[i]);}ctx->lpVtbl->ClearState(ctx);ctx->lpVtbl->Flush(ctx);out("MEMORY STAGE released\r\n");Sleep(1200);
 rtv->lpVtbl->Release(rtv);staging->lpVtbl->Release(staging);target->lpVtbl->Release(target);ctx->lpVtbl->Release(ctx);dev->lpVtbl->Release(dev);out("MEMORY STAGE device-released\r\n");Sleep(1200);out("REGRESSION PASS batch8d-memory\r\n");ExitProcess(0);
}
