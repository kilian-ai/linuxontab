/* NaN rules, SDM vol 1 table 4-7: invalid -> negative default QNaN; one NaN -> that NaN quieted; two -> the first operand quieted */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
static int bad, n;
#define D(ins,a,b,want) do{uint64_t x=a,y=b;__asm__ volatile("movq %0,%%xmm1\n\tmovq %1,%%xmm2\n\t" ins " %%xmm2,%%xmm1\n\tmovq %%xmm1,%0":"+r"(x):"r"(y):"xmm1","xmm2");n++;if(x!=(uint64_t)(want)){bad++;printf("BAD %s %llx,%llx = %llx want %llx\n",ins,(long long)a,(long long)b,(long long)x,(long long)(want));}}while(0)
#define P(v) (0x3f80000000000000ull|(v))
int main(void){
  uint64_t I=0x7ff0000000000000,Q=0x7ff8000000000005,S=0x7ff0000000000003,NQ=0xfff8000000000009;
  for(int k=0;k<100;k++){
  D("mulsd",0ull,I,0xfff8000000000000); D("addsd",I,I|1ull<<63,0xfff8000000000000); D("sqrtsd",0ull,0xbff0000000000000,0xfff8000000000000); D("divsd",0ull,0ull,0xfff8000000000000);
  D("addsd",Q,NQ,Q); D("mulsd",NQ,Q,NQ); D("addsd",S,Q,S|1ull<<51); D("addsd",Q,S,Q); D("mulsd",0x3ff0000000000000,S,S|1ull<<51); D("subsd",0x3ff0000000000000,NQ,NQ);
  D("mulss",0ull,0x7f800000,0xffc00000); D("addss",0x7f800001,0x7fc00005,0x7fc00001); D("addss",0x3f800000,0xff800003,0xffc00003);
  D("mulps",P(0),0x7f800000,0x3f8000003f800000ull*0+0x00000000ffc00000ull); D("addps",0x7f8000017fc00002ull,0x7fc00005ffc00006ull,0x7fc000017fc00002ull);
  D("minsd",Q,0x3ff0000000000000,0x3ff0000000000000); D("maxsd",0x3ff0000000000000,Q,Q); D("cvtss2sd",0ull,0x7f800001,0x7ff8000020000000); D("cvtsd2ss",0ull,S,0x7fc00000);}
  printf("nan: %d checks, %d bad\n",n,bad);return bad!=0;}
