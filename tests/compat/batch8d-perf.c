#define mainCRTStartup batch8d_full_main
#include "batch8d-lazy-blend.c"
#undef mainCRTStartup
void mainCRTStartup(void){setup();lazy_textures();cb_ring();ctx->lpVtbl->ClearState(ctx);ctx->lpVtbl->Flush(ctx);rtv->lpVtbl->Release(rtv);staging->lpVtbl->Release(staging);target->lpVtbl->Release(target);ctx->lpVtbl->Release(ctx);dev->lpVtbl->Release(dev);out("REGRESSION PASS batch8d-perf\r\n");ExitProcess(0);}
