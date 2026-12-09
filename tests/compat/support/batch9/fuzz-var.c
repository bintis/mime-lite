#include "ttf_internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
static MimeTtfFont original;static void*a(void*c,size_t n){return malloc(n);}static void f(void*c,void*p){free(p);}static const MimeAllocator alloc={a,f,0};
static void point(void*c,float x,float y,bool on){}static void end(void*c){}
int LLVMFuzzerInitialize(int*argc,char***argv){FILE*f=fopen(getenv("MIME_TTF_FUZZ_FONT"),"rb");if(!f)abort();fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);void*p=malloc(n);if(fread(p,1,n,f)!=(size_t)n)abort();fclose(f);if(!mime_ttf_open(&original,p,n,0))abort();return 0;}
int LLVMFuzzerTestOneInput(const uint8_t*data,size_t size){if(size<1||size>20000)return 0;MimeTtfFont font=original;MimeTtfTable t={data+1,(uint32_t)(size-1)};switch(data[0]%4){case 0:font.fvar=t;break;case 1:font.avar=t;break;case 2:font.gvar=t;break;case 3:font.hvar=t;break;}unsigned count=mime_ttf_instance_count(&font);for(unsigned i=0;i<count&&i<3;i++){MimeTtfInstance instance;if(!mime_ttf_instance(&font,i,&instance)||!mime_ttf_set_instance(&font,&alloc,i))continue;for(uint16_t g=0;g<font.num_glyphs&&g<8;g++){int a,b;mime_ttf_glyph_hmetrics(&font,g,&a,&b);MimeTtfSink sink={point,end,0};mime_ttf_walk_outline(&font,g,&sink);}}return 0;}
