#include "ttf_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
static void *a(void*c,size_t n){return malloc(n);}static void f(void*c,void*p){free(p);}static MimeAllocator alloc={a,f,0};
static unsigned debug_cp,cur_cp;
static uint64_t hash=1469598103934665603ull;static unsigned points;
static void mix(int64_t n){hash^=(uint64_t)n;hash*=1099511628211ull;}
static void point(void*c,float x,float y,bool on){if(cur_cp==debug_cp)fprintf(stderr,"point %.9g %.9g %d\n",x,y,on);mix((int64_t)(x*64));mix((int64_t)(y*64));mix(on);points++;}static void end(void*c){mix(-999);}
int main(int argc,char**argv){if(argc<2)return 2;if(argc>3)debug_cp=atoi(argv[3]);FILE*in=fopen(argv[1],"rb");if(!in)return 2;fseek(in,0,SEEK_END);long n=ftell(in);rewind(in);unsigned char*b=malloc(n);if(fread(b,1,n,in)!=(size_t)n)return 2;fclose(in);MimeTtfFont font;if(!mime_ttf_open(&font,b,n,0)){free(b);return 3;}
#ifdef MIME_TTF_MAX_AXES
 if(argc>2&&atoi(argv[2])>=0&&!mime_ttf_set_instance(&font,&alloc,atoi(argv[2]))){free(b);return 4;}
#endif
 MimeTtfSink sink={point,end,0};
 for(unsigned ch=32;ch<128;ch++){cur_cp=ch;uint16_t g=mime_ttf_glyph_index(&font,ch);int advance=0,lsb=0;mime_ttf_glyph_hmetrics(&font,g,&advance,&lsb);hash=1469598103934665603ull;points=0;bool ok=mime_ttf_walk_outline(&font,g,&sink);printf("%u %u %d %d %d %u %016llx\n",ch,g,advance,lsb,ok,points,(unsigned long long)hash);}
 free(b);return 0;}
