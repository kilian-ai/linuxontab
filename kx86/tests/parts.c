/* where time goes: tight loop, indirect calls, formatted output, fp, memcpy, calls */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1e3+t.tv_nsec/1e6;}
static int cmp(const void*a,const void*b){unsigned x=*(const unsigned*)a,y=*(const unsigned*)b;return x<y?-1:x>y;}
__attribute__((noinline)) static int fib(int n){return n<2?n:fib(n-1)+fib(n-2);}
#define T(name,...) do{double t=now();__VA_ARGS__;t=now()-t;printf("%-9s %9.2f ms  %u\n",name,t,r);fflush(stdout);}while(0)
int main(void){
  static unsigned char buf[1<<16]; static unsigned a[20000]; unsigned s=1,r=0; char str[256];
  for(int i=0;i<65536;i++){s=s*1103515245u+12345u;buf[i]=s>>16;}
  T("fnv", for(int k=0;k<200;k++){unsigned h=2166136261u+k;for(int i=0;i<65536;i++)h=(h^buf[i])*16777619u;r^=h;});
  T("qsort", for(int k=0;k<2;k++){for(int i=0;i<20000;i++){s=s*1103515245u+12345u;a[i]=s;}qsort(a,20000,4,cmp);r^=a[777];});
  T("snprintf", for(int i=0;i<20000;i++)r+=snprintf(str,sizeof str,"item-%d-%u",i,a[i]));
  T("fib", r+=fib(27));
  T("float", {static double m[3][48][48];for(int i=0;i<48*48;i++)m[0][0][i]=i%7,m[1][0][i]=i%5;for(int k=0;k<4;k++)for(int i=0;i<48;i++)for(int j=0;j<48;j++){double v=0;for(int l=0;l<48;l++)v+=m[0][i][l]*m[1][l][j];m[2][i][j]=v;}r+=(unsigned)m[2][5][7];});
  T("memcpy", {static char x[1<<20],y[1<<20];for(int k=0;k<40;k++){memcpy(x,y,sizeof x);y[k]=k;}r+=x[3];});
  T("malloc", {void*p[64];memset(p,0,sizeof p);for(int i=0;i<60000;i++){int q=i&63;free(p[q]);p[q]=malloc(16+(i*37)%900);*(int*)p[q]=i;}r+=*(int*)p[5];});
  return 0;}
