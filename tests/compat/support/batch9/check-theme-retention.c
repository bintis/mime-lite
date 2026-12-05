/* Run with old/new self-developed themes; verifies decoded property inheritance
 * and image selection, not only byte retention in the PE resource container. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../../guest/lib/msstyles/msstyles.h"
static void *allocate(void*c,size_t n){return malloc(n);}static void drop(void*c,void*p){free(p);}
static void *readfile(const char*p,size_t*n){FILE*f=fopen(p,"rb");if(!f)exit(2);fseek(f,0,SEEK_END);*n=ftell(f);rewind(f);void*b=malloc(*n);if(!b||fread(b,1,*n,f)!=*n)exit(2);fclose(f);return b;}
#define CHECK(x) do{if(!(x)){fprintf(stderr,"FAIL line %u: %s\n",__LINE__,#x);exit(1);}}while(0)
int main(int argc,char**argv){CHECK(argc==3);size_t an,bn;void*a=readfile(argv[1],&an),*b=readfile(argv[2],&bn);MimeAllocator allocator={allocate,drop,0};MimeMsstyles x,y;CHECK(mime_msstyles_open(&x,a,an,0,0,&allocator));CHECK(mime_msstyles_open(&y,b,bn,0,0,&allocator));
 unsigned classes=mime_msstyles_class_count(&x),records=mime_msstyles_record_count(&x),images=0;
 for(unsigned i=0;i<classes;i++){char xn[260],yn[260];mime_msstyles_class_name(&x,i,xn,sizeof(xn));mime_msstyles_class_name(&y,i,yn,sizeof(yn));CHECK(!strcmp(xn,yn));CHECK(mime_msstyles_base_class(&x,i)==mime_msstyles_base_class(&y,i));}
 for(unsigned i=0;i<records;i++){MimeMsstylesProp p,q;CHECK(mime_msstyles_record(&x,i,&p));CHECK(mime_msstyles_find_prop_exact(&y,p.cls,p.part,p.state,p.prop,&q));CHECK(p.prop==q.prop&&p.type==q.type&&p.size==q.size&&p.res_id==q.res_id);if(!p.res_id)CHECK(!memcmp(p.data,q.data,p.size));
  unsigned dpis[]={96,144,192,288};for(unsigned d=0;d<4;d++){MimeMsstylesImage first={0},second={0};bool ok=mime_msstyles_get_image(&x,p.cls,p.part,p.state,dpis[d],80,40,0,&first);CHECK(ok==mime_msstyles_get_image(&y,p.cls,p.part,p.state,dpis[d],80,40,0,&second));if(ok){CHECK(first.size==second.size&&!memcmp(first.data,second.data,first.size));first.data=second.data=0;CHECK(!memcmp(&first,&second,sizeof(first)));images++;}}
 }
 CHECK(mime_msstyles_find_class(&y,0,"MimeFileDialogNavigation")>=0);CHECK(mime_msstyles_find_class(&y,0,"BreadcrumbBar")>=0);CHECK(mime_msstyles_find_class(&y,0,"SearchBox")>=0);CHECK(mime_msstyles_find_class(&y,0,"CommandModule")>=0);
 mime_msstyles_close(&x);mime_msstyles_close(&y);free(a);free(b);printf("THEME RETENTION ASAN UBSAN PASS classes=%u records=%u image-selections=%u\n",classes,records,images);return 0;}
