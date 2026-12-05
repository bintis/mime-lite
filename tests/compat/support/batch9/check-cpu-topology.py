#!/usr/bin/env python3
"""Exercise the production CPUID decoder with independent synthetic CPU leaves.
Usage: python3 check-cpu-topology.py SOURCE_ROOT OUTPUT_DIR (host clang + sanitizers).
"""
from pathlib import Path
import subprocess as s,sys
root=Path(sys.argv[1]).resolve();out=Path(sys.argv[2]).resolve();out.mkdir(parents=True,exist_ok=True)
source=(root/'guest/ntos/arch/x64/cpu.c').read_text();a=source.index('/* the associativity the l2');b=source.index('/* Report exposed hardware',a)
header='''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t ULONG;typedef uint64_t ULONG64;typedef uint16_t USHORT;typedef uint8_t UCHAR;typedef int BOOLEAN;
#define TRUE 1
#define FALSE 0
#define RTL_NUMBER_OF(a) (sizeof(a)/sizeof((a)[0]))
typedef struct {UCHAR Level,Associativity;USHORT LineSize;ULONG Size,Type;BOOLEAN Shared;UCHAR ShareBits;} KI_CACHE;
static ULONG g_ext1[4],g_max_ext;
static unsigned mode;
static void KiCpuid(ULONG leaf,ULONG sub,ULONG r[4]);
'''
fixture='''
static void KiCpuid(ULONG leaf,ULONG sub,ULONG r[4]) {
    memset(r,0,16);
    if(leaf==0){r[0]=mode==1?0x80000000u:0x1f; if(mode==1)r[0]=7;return;}
    if((leaf==0x1f&&mode==0)||(leaf==0xb&&mode==2)) {r[0]=1;r[1]=2;r[2]=1<<8;return;}
    if(leaf==0x8000001e&&mode==1){r[1]=3<<8;return;}
    if((leaf==4&&mode==0)||(leaf==0x8000001d&&mode==1)) {
        if(sub>=3)return;
        static const ULONG eax[3]={(1<<5)|1|(1<<14),(2<<5)|3|(1<<14),(3<<5)|3|(7<<14)};
        r[0]=eax[sub];r[1]=(7u<<22)|63;r[2]=sub==0?63:sub==1?511:8191;return;
    }
    if(leaf==4&&mode==3){if(sub==0){r[0]=(3<<5)|3;r[1]=0xffffffff;r[2]=0xffffffff;}return;}
    if(mode==2&&leaf==0x80000005){r[2]=(32u<<24)|(8<<16)|64;r[3]=(64u<<24)|(4<<16)|64;return;}
    if(mode==2&&leaf==0x80000006){r[2]=(512u<<16)|(6<<12)|64;r[3]=(16u<<18)|(8<<12)|64;return;}
}
#define CHECK(x) do{if(!(x)){fprintf(stderr,"FAIL line %u: %s\\n",__LINE__,#x);exit(1);}}while(0)
int main(void){
    struct{KI_CACHE c[8];ULONG guard;} box;memset(&box,0xa5,sizeof(box));
    mode=0;CHECK(KiProcessorSmtBits()==1);CHECK(KiQueryCaches(box.c,8)==3);
    CHECK(box.c[0].Level==1&&box.c[0].Size==32768&&box.c[0].Type==2&&box.c[0].Associativity==8&&box.c[0].LineSize==64&&box.c[0].ShareBits==1);
    CHECK(box.c[1].Level==2&&box.c[1].Size==262144&&box.c[1].ShareBits==1);
    CHECK(box.c[2].Level==3&&box.c[2].Size==4194304&&box.c[2].ShareBits==3);
    CHECK(box.guard==0xa5a5a5a5);CHECK(KiQueryCaches(box.c,0)==0);CHECK(KiQueryCaches(box.c,1)==1);
    mode=1;g_max_ext=0x8000001e;g_ext1[2]=1<<22;CHECK(KiProcessorSmtBits()==2);CHECK(KiQueryCaches(box.c,8)==3);
    CHECK(box.c[0].Size==32768&&box.c[2].ShareBits==3);
    mode=2;g_ext1[2]=0;g_max_ext=0x80000006;CHECK(KiProcessorSmtBits()==1);CHECK(KiQueryCaches(box.c,8)==4);
    CHECK(box.c[0].Size==32768&&box.c[1].Size==65536&&box.c[2].Size==524288&&box.c[3].Size==8388608);
    CHECK(box.c[2].Associativity==8&&box.c[3].Associativity==16&&!box.c[3].Shared);
    mode=3;g_max_ext=0;CHECK(KiQueryCaches(box.c,8)==0);CHECK(box.guard==0xa5a5a5a5);
    puts("CPU TOPOLOGY DECODER ASAN UBSAN PASS");return 0;
}
'''
c=out/'cpu-topology.c';c.write_text(header+source[a:b]+fixture)
exe=out/'cpu-topology';s.run(['clang','-std=c23','-O1','-g','-fsanitize=address,undefined','-fno-omit-frame-pointer',str(c),'-o',str(exe)],check=True);s.run([str(exe)],check=True)
