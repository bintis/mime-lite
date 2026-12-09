#include <assert.h>
#include <stdio.h>
#include "../../../../guest/win32k/layout_select.h"
int main(void){
 const unsigned devices[][2]={{4,0},{7,2},{7,3330},{8,6}};
 const unsigned input[][2]={{4,0},{7,3330},{8,6},{7,2},{7,0},{4,0},{99,9}};
 const int expected[]={0,2,3,-1,-1,0,-1};
 for(unsigned i=0;i<7;i++)assert(LayoutSelectFile(input[i][0],input[i][1],7,2,0,4,devices)==expected[i]);
 assert(LayoutSelectFile(4,0,7,2,7,4,devices)==-1);
 assert(LayoutSelectFile(4,0,8,0,0,4,devices)==0); /* Korean101 language table has type8, device descriptor type4. */
 assert(LayoutSelectFile(7,1,7,2,0,4,devices)==-1);
 assert(LayoutSelectFile(4,0,7,2,0,0,devices)==-1);
 puts("LAYOUT DEVICE SELECTION CONTRACT PASS");return 0;
}
