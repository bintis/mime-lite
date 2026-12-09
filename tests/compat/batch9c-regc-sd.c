/* Host sanitizer probe for emitted registry descriptor control bits. */
#define main regc_program_main
#include "../../host/regc/regc.c"
#undef main
#include <assert.h>
static void test(const char*text,unsigned flags){Sd*sd=sd_parse(text);Buf b={0};sd_serialize(sd,&b);assert(b.size>=20);unsigned control=b.data[2]|b.data[3]<<8;assert(control==flags);assert(b.data[12]==0&&b.data[13]==0&&b.data[14]==0&&b.data[15]==0);free(b.data);free(sd->aces);free(sd);}
int main(void){test("O:SYG:SYD:P(A;;KA;;;SY)",0x9004);test("O:SYG:SYD:PAI(A;;KA;;;SY)S:AINO_ACCESS_CONTROL",0x9c14);test("O:SYG:SYD:AR(A;;KA;;;SY)S:PARNO_ACCESS_CONTROL",0xa314);puts("BATCH9C REGC SD REGRESSION PASS");return 0;}
