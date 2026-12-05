#define mainCRTStartup batch8d_full_main
#include "batch8d-lazy-blend.c"
#undef mainCRTStartup
void mainCRTStartup(void){setup();for(unsigned i=0;i<16;i++){char text[40];_snprintf(text,sizeof(text),"REPEAT %u\r\n",i);out(text);lazy_textures();ID3D11ShaderResourceView *nil=0;ctx->lpVtbl->PSSetShaderResources(ctx,0,1,&nil);}ctx->lpVtbl->ClearState(ctx);ctx->lpVtbl->Flush(ctx);rtv->lpVtbl->Release(rtv);staging->lpVtbl->Release(staging);target->lpVtbl->Release(target);ctx->lpVtbl->Release(ctx);dev->lpVtbl->Release(dev);out("REGRESSION PASS batch8d-create-bench\r\n");ExitProcess(0);}
