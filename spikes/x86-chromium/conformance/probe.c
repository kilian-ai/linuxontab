// Architectural/ABI probe; expectations from the Intel SDM / Linux x86-64 behaviour.
#define _GNU_SOURCE
#include <errno.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>
#include <cpuid.h>
static sigjmp_buf jb; static volatile int sg, cd; static void *volatile ad; static volatile long er;
static void h(int s, siginfo_t *i, void *u){ sg=s; cd=i->si_code; ad=i->si_addr; er=((ucontext_t*)u)->uc_mcontext.gregs[REG_ERR]; siglongjmp(jb,1); }
static int P,F;
static void ok(const char*n,int c){ printf("%s %s\n",c?"PASS":"FAIL",n); c?P++:F++; }
#define FAULT(n,want,code,stmt) do{ sg=0;cd=0; if(!sigsetjmp(jb,1)){ stmt; } \
  int c_=sg==(want)&&((code)==-99||cd==(code)); printf("%s %s: sig=%d code=%d addr=%p err=%lx (want sig=%d code=%d)\n",c_?"PASS":"FAIL",n,sg,cd,ad,er,want,code); c_?P++:F++; }while(0)
int main(int argc,char**argv){
  struct sigaction sa; memset(&sa,0,sizeof sa); sa.sa_sigaction=h; sa.sa_flags=SA_SIGINFO;
  sigaction(SIGSEGV,&sa,0);sigaction(SIGBUS,&sa,0);sigaction(SIGILL,&sa,0);sigaction(SIGFPE,&sa,0);
  setvbuf(stdout,0,_IONBF,0);
  uint64_t r; 
  __asm__("mov $-1,%%rax; mov $5,%%eax; mov %%rax,%0":"=r"(r)::"rax"); ok("r32 write zero-extends",r==5);
  __asm__("mov $-1,%%rax; mov $5,%%ax; mov %%rax,%0":"=r"(r)::"rax"); ok("r16 write preserves",r==0xffffffffffff0005ull);
  __asm__("mov $-1,%%rax; mov $5,%%ah; mov %%rax,%0":"=r"(r)::"rax"); ok("ah write",r==0xffffffffffff05ffull);
  uint64_t cx,r11,ip; __asm__ volatile("mov $39,%%eax; syscall; 1: lea 1b(%%rip),%2; mov %%rcx,%0; mov %%r11,%1":"=&r"(cx),"=&r"(r11),"=&r"(ip)::"rax","rcx","r11","memory");
  ok("syscall: rcx = next rip",cx==ip); ok("syscall: r11 = rflags",(r11&2)&&(r11&0x200));
  long e; __asm__ volatile("syscall":"=a"(e):"a"(999),"D"(0),"S"(0),"d"(0):"rcx","r11","memory"); ok("unknown syscall -> -ENOSYS",e==-ENOSYS);
  __asm__ volatile("syscall":"=a"(e):"a"(3),"D"(-1):"rcx","r11","memory"); ok("close(-1) -> -EBADF",e==-EBADF);
  __asm__ volatile("syscall":"=a"(e):"a"(1),"D"(1),"S"(0x10),"d"(4):"rcx","r11","memory"); ok("write bad ptr -> -EFAULT",e==-EFAULT);
  static char sp[1]; (void)sp; uint64_t *st=(uint64_t*)argv-1; ok("entry stack 16-aligned",((uintptr_t)st&15)==0); ok("argc on stack",*st==(uint64_t)argc);
  ok("AT_PAGESZ 4096",getauxval(AT_PAGESZ)==4096); ok("AT_RANDOM",getauxval(AT_RANDOM)!=0); ok("AT_PHDR",getauxval(AT_PHDR)!=0); ok("AT_ENTRY",getauxval(AT_ENTRY)!=0);
  printf("INFO AT_HWCAP=%lx AT_SYSINFO_EHDR=%lx AT_PLATFORM=%lx\n",getauxval(AT_HWCAP),getauxval(AT_SYSINFO_EHDR),getauxval(AT_PLATFORM));
  FAULT("null read",SIGSEGV,SEGV_MAPERR,(void)*(volatile char*)0);
  FAULT("noncanonical read",SIGSEGV,SI_KERNEL,(void)*(volatile char*)0x8000000000000000ull);
  FAULT("noncanonical alias read",SIGSEGV,SI_KERNEL,(void)*(volatile char*)((uintptr_t)&P|0x0100000000000000ull));
  FAULT("kernel-half read",SIGSEGV,SEGV_MAPERR,(void)*(volatile char*)0xffff800000000000ull);
  char*ro=mmap(0,4096,PROT_READ,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); FAULT("write ro",SIGSEGV,SEGV_ACCERR,*(volatile char*)ro=1);
  unsigned char*rw=mmap(0,4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); rw[0]=0xc3; FAULT("fetch from NX",SIGSEGV,SEGV_ACCERR,((void(*)(void))rw)());
  FAULT("fetch unmapped",SIGSEGV,SEGV_MAPERR,((void(*)(void))0x1234560000)());
  char*no=mmap(0,8192,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0); mprotect(no+4096,4096,PROT_NONE);
  FAULT("page-crossing write",SIGSEGV,SEGV_ACCERR,*(volatile uint64_t*)(no+4092)=~0ull); ok("no partial write on fault",*(uint32_t*)(no+4092)==0);
  FAULT("ud2",SIGILL,-99,__asm__ volatile("ud2"));
  FAULT("unknown opcode 0f 0a",SIGILL,-99,__asm__ volatile(".byte 0x0f,0x0a"));
  FAULT("vex avx vaddps ymm",SIGILL,-99,__asm__ volatile(".byte 0xc5,0xfc,0x58,0xc0"));
  FAULT("sse4.1 pmulld",SIGILL,-99,__asm__ volatile("pmulld %xmm0,%xmm0"));
  FAULT("invalid-in-64 (06 push es)",SIGILL,-99,__asm__ volatile("mov %%rsp,%%r15; .byte 0x06; mov %%r15,%%rsp":::"r15","memory"));
  FAULT("hlt",SIGSEGV,SI_KERNEL,__asm__ volatile("hlt"));
  FAULT("cli",SIGSEGV,SI_KERNEL,__asm__ volatile("cli"));
  FAULT("in al,dx",SIGSEGV,SI_KERNEL,__asm__ volatile("in %%dx,%%al":::"rax"));
  FAULT("movaps misaligned",SIGSEGV,SI_KERNEL,__asm__ volatile("movaps %%xmm0,(%0)"::"r"(rw+1)));
  FAULT("lock on register",SIGILL,-99,__asm__ volatile(".byte 0xf0,0x01,0xc0":::"rax"));
  volatile int z=0,s=7; FAULT("div 0",SIGFPE,FPE_INTDIV,s=s/z);
  volatile int mn=(int)0x80000000,m1=-1; FAULT("INT_MIN/-1",SIGFPE,FPE_INTDIV,s=mn/m1);
  volatile long double a=1.0L,b=0x1p-60L; ok("x87 has 64-bit mantissa",(a+b)-a==b);
  unsigned A,B,C,D; __cpuid(1,A,B,C,D); printf("INFO cpuid1 eax=%x ecx=%08x edx=%08x\n",A,C,D);
  ok("cpuid baseline v1 (fpu cx8 cmov mmx fxsr sse sse2)",(D&1)&&(D>>8&1)&&(D>>15&1)&&(D>>23&1)&&(D>>24&1)&&(D>>25&1)&&(D>>26&1));
  ok("cpuid no avx/fma/sse4/aes/osxsave",!(C&((1u<<28)|(1<<12)|(1<<19)|(1<<20)|(1<<25)|(1<<27))));
  __cpuid_count(7,0,A,B,C,D); printf("INFO cpuid7 ebx=%08x ecx=%08x\n",B,C); ok("cpuid no avx2/bmi1",!(B&((1<<5)|(1<<3))));
  {
  FAULT("int3",SIGTRAP,-99,({struct sigaction t=sa;sigaction(SIGTRAP,&t,0);__asm__ volatile("int3");}));
  }
  printf("probe: %d pass, %d fail\n",P,F); return F!=0; }
