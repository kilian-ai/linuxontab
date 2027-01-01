/* Shared memory used hard by several processes at once, in hot code: every kind
   of store and locked instruction, operand sizes, page crossings, ordering,
   mode changes in both directions, /dev/shm files seen through read and write. */
#define _GNU_SOURCE
#include <emmintrin.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
static int n, bad; static const char *only, *me; typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
#define C(x) do { n++; if (!(x)) { bad++; printf("BAD line %d: %s (errno %d)\n", __LINE__, #x, errno); fflush(stdout); } } while (0)
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static void *anon(size_t z) { void *p = mmap(0, z, 3, MAP_SHARED | MAP_ANONYMOUS, -1, 0); C(p != MAP_FAILED); return p; }
static int waitok(pid_t p) { int s; while (waitpid(p, &s, 0) < 0 && errno == EINTR) ; return s == 0; }
static pid_t idle(void) { pid_t k = fork(); if (!k) for (;;) pause(); return k; }   // keeps the memory shared
static void done(pid_t k) { kill(k, SIGKILL); waitpid(k, 0, 0); }
#define N 40000
#define P 4
struct at { u64 add8, inc8, xadd8, sub8; u32 add4, xadd4, cas4, or4; u16 add2; u8 add1, lock1; u32 lock, plain; u64 cas8, bits, xch, neg; u64 pair[2] __attribute__((aligned(16))); };
static void t_atomics(void) {
  volatile struct at *a = anon(4096); a->sub8 = (u64)P * N; pid_t k[P];
  for (int p = 0; p < P; p++) if (!(k[p] = fork())) {
    u64 got = 0; for (int i = 0; i < N; i++) {
      __asm__ volatile("lock addq $3, %0\n lock incq %1\n lock decq %2\n lock addl $5, %3\n lock addw $1, %4\n lock addb $1, %5" : "+m"(a->add8), "+m"(a->inc8), "+m"(a->sub8), "+m"(a->add4), "+m"(a->add2), "+m"(a->add1) : : "cc");
      u64 x = 1; __asm__ volatile("lock xaddq %0, %1" : "+r"(x), "+m"(a->xadd8) : : "cc"); got += x; u32 y = 2; __asm__ volatile("lock xaddl %0, %1" : "+r"(y), "+m"(a->xadd4) : : "cc");
      u32 o = a->cas4; while (!__sync_bool_compare_and_swap(&a->cas4, o, o + 1)) o = a->cas4; u64 q = a->cas8; while (!__sync_bool_compare_and_swap(&a->cas8, q, q * 3 + 1 - q * 2)) q = a->cas8;
      if (!(i & 7)) { while (__sync_lock_test_and_set(&a->lock, 1)) while (a->lock) __asm__ volatile("pause"); a->plain++; a->pair[0]++; a->pair[1] = a->pair[0]; __sync_lock_release(&a->lock); }
      if (i < 16) __asm__ volatile("lock btsq %1, %0" : "+m"(a->bits) : "r"((u64)(p * 16 + i)) : "cc"); __sync_fetch_and_or(&a->or4, 1u << (i & 31));
    } _exit(got == 0); }
  for (int p = 0; p < P; p++) C(waitok(k[p]));
  u64 T = (u64)P * N; C(a->add8 == 3 * T); C(a->inc8 == T); C(a->sub8 == 0); C(a->add4 == 5 * T); C(a->add2 == (u16)T); C(a->add1 == (u8)T); C(a->xadd8 == T); C(a->xadd4 == 2 * T); C(a->cas4 == T); C(a->cas8 == T); C(a->plain == T / 8); C(a->pair[0] == T / 8 && a->pair[1] == T / 8); C(a->bits == ~0ull); C(a->or4 == ~0u);
}
static u64 mix(u64 x) { x ^= x >> 31; x *= 0x9E3779B97F4A7C15ull; return x ^ x >> 29; }
static __attribute__((noinline)) u64 work(u8 *m, int rounds) {   // the same operations on private and shared memory must agree
  u64 h = 1; u32 ax = 1; double d = 0; for (int r = 0; r < rounds; r++) {
    u64 x = mix(r * 7919 + 1); u32 o = x % 12200, o2 = (x >> 20) % 12200;
    *(volatile u8 *)(m + o) = x; *(volatile u16 *)(m + o2) += x; *(volatile u32 *)(m + (o ^ 64)) ^= x >> 7; *(volatile u64 *)(m + o2 + 8) -= x; h += *(volatile u64 *)(m + (o2 & ~7u)) + *(volatile int16_t *)(m + o) + *(volatile int8_t *)(m + o2);
    _mm_storeu_si128((void *)(m + o + 16), _mm_add_epi32(_mm_loadu_si128((void *)(m + o2)), _mm_set1_epi32(r))); _mm_store_si128((void *)(m + (o2 & ~15u)), _mm_xor_si128(_mm_load_si128((void *)(m + (o & ~15u))), _mm_set1_epi8(x)));
    *(volatile double *)(m + 12300) = r * 0.5; d += *(volatile double *)(m + 12300); *(volatile float *)(m + 12308) = r; d += *(volatile float *)(m + 12308);
    __asm__ volatile("sete %0" : "=m"(m[o + 3]) : : ); __asm__ volatile("pushq %0; popq %1" : : "m"(*(u64 *)(m + o)), "m"(*(u64 *)(m + o2)) : "memory"); __asm__ volatile("negl %0; notw %1; shll $3, %0; adcb $1, %1" : "+m"(*(u32 *)(m + o2)), "+m"(*(u16 *)(m + o)) : : "cc");
    __asm__ volatile("btsl $5, %0; xchgl %1, %0; cmpxchgl %2, %0" : "+m"(*(u32 *)(m + o)), "+a"(ax) : "r"((u32)x) : "cc"); h += ax;
    if (!(r & 15)) { memcpy(m + o2, m + o, 90); memset(m + o, r, 70); memmove(m + o + 5, m + o, 60); h += strlen((char *)m + 12310) + memcmp(m + o, m + o2, 50); } h = mix(h);
  } for (int i = 0; i < 12288; i += 8) h = mix(h + *(u64 *)(m + i)); return h + (u64)d;
}
static void t_same(void) {
  static u8 priv[16384] __attribute__((aligned(4096))); u8 *s = anon(16384), *s2 = anon(16384); pid_t k = idle(); u64 a = work(priv, 60000), b = work(s, 60000); C(a == b); C(!memcmp(priv, s, 16384)); done(k);
  // on a stack that is shared memory, calls and returns included
  k = idle(); u64 r; __asm__ volatile("movq %%rsp, %%rbx; movq %1, %%rsp; movl $20000, %%ecx; xorl %%eax, %%eax; 1: callq 2f; decl %%ecx; jnz 1b; jmp 3f; 2: pushq %%rcx; addq (%%rsp), %%rax; popq %%rdx; retq; 3: movq %%rbx, %%rsp" : "=&a"(r) : "r"(s2 + 16000) : "rbx", "rcx", "rdx", "cc", "memory"); C(r == 200010000ull); done(k);
}
static void t_order(void) {   // what one process publishes another sees, in order; no torn words
  volatile u64 *p = anon(8192); pid_t k = fork(); if (!k) { for (u64 i = 1; i <= 300000; i++) { p[100] = i; p[600] = ~i; p[0] = i; } _exit(0); }
  int wrong = 0, torn = 0; u64 last = 0, i; do { i = p[0]; u64 y = ~p[600], x = p[100]; if (x < i || y < i) wrong++; if (i < last) wrong++; last = i; if (x > 300000 || (y > 300000 && (i || y != ~0ull))) torn++; } while (i < 300000); C(!wrong); C(!torn); C(waitok(k));
  volatile u32 *q = anon(4096); double t0 = now(); k = fork(); if (!k) { for (u32 i = 0; i < 20000; i++) { while (q[0] != 2 * i + 1) __asm__ volatile("pause"); q[0] = 2 * i + 2; } _exit(0); } for (u32 i = 0; i < 20000; i++) { q[0] = 2 * i + 1; while (q[0] != 2 * i + 2) __asm__ volatile("pause"); } C(waitok(k)); printf("20000 round trips between two processes %.0f ms\n", now() - t0);
  // store buffering with a fence: both cannot read 0
  volatile u32 *s = anon(4096); u32 both = 0; k = fork(); for (u32 i = 1; i <= 20000; i++) { int me_ = !k; s[me_ * 32] = i; __sync_synchronize(); u32 o = s[!me_ * 32]; s[64 + me_] = o >= i ? 1 : 2; __sync_fetch_and_add(&s[128], 1); while (s[128] < 2 * i) __asm__ volatile("pause"); if (k && s[64] == 2 && s[65] == 2) both++; __sync_fetch_and_add(&s[160], 1); while (s[160] < 2 * i) __asm__ volatile("pause"); } if (!k) _exit(0); C(waitok(k)); C(!both);
}
static volatile int stop; static volatile u64 *tp; static void *hammer(void *v) { long i = (long)v; u64 c = 0; while (!stop) { tp[i * 64]++; tp[i * 64 + 1] = tp[i * 64]; __sync_fetch_and_add(&tp[8], 1); c++; } return (void *)(long)c; }
static void t_modes(void) {   // back and forth between private and shared while threads store; nothing may get lost
  tp = anon(65536); pthread_t t[3]; for (long i = 0; i < 3; i++) pthread_create(&t[i], 0, hammer, (void *)(i + 1)); pthread_t *q = t;
  for (int r = 0; r < 25; r++) { pid_t k = fork(); if (!k) { for (int i = 0; i < 1000; i++) __sync_fetch_and_add(&tp[9], 1); tp[1000 + r] = r + 1; _exit(0); } C(waitok(k)); usleep(r % 5 * 4000); }
  stop = 1; u64 sum = 0; for (int i = 0; i < 3; i++) { void *c; pthread_join(q[i], &c); sum += (long)c; C(tp[(i + 1) * 64] == (u64)(long)c); } C(tp[8] == sum); C(tp[9] == 25000); for (int r = 0; r < 25; r++) C(tp[1000 + r] == (u64)r + 1);
}
static int peer(void) { int f = open("/dev/shm/segt", O_RDWR); u32 v; if (pread(f, &v, 4, 8000) != 4 || v != 4711) return 1; v = 99; if (pwrite(f, &v, 4, 8004) != 4) return 2; u32 *p = mmap(0, 200000, 3, MAP_SHARED, f, 0); if (p[2001] != 99 || p[2000] != 4711) return 3; p[40000] = 7; return 0; }
static void t_shmfile(void) {   // a /dev/shm file through mappings and through read and write
  int f = open("/dev/shm/segt", O_RDWR | O_CREAT | O_TRUNC, 0666); C(!ftruncate(f, 200000)); u32 v = 0; u32 *p = mmap(0, 200000, 3, MAP_SHARED, f, 0); C(p != MAP_FAILED); p[3000] = 3; pid_t h = idle(); usleep(1000); p[2000] = 4711; p[49999] = 5;
  C(pread(f, &v, 4, 8000) == 4 && v == 4711); pid_t k = fork(); if (!k) { munmap(p, 200000); close(f); execl(me, me, "-peer", (char *)0); _exit(9); } int s; waitpid(k, &s, 0); C(s == 0); C(p[2001] == 99); C(p[40000] == 7);
  v = 1234; lseek(f, 60, SEEK_SET); C(write(f, &v, 4) == 4); C(p[15] == 1234); C(p[3000] == 3); u32 *q = mmap(0, 200000, 1, MAP_PRIVATE, f, 0); C(q[49999] == 5 && q[2000] == 4711); munmap(q, 200000);
  C(!ftruncate(f, 100000)); C(!ftruncate(f, 200000)); C(p[49999] == 0 && p[2000] == 4711); p[2000] = 4712; munmap(p, 200000); done(h); close(f); f = open("/dev/shm/segt", O_RDWR); C(pread(f, &v, 4, 8000) == 4 && v == 4712); close(f);
  // everybody killed, then a newcomer
  k = fork(); if (!k) { f = open("/dev/shm/segt", O_RDWR); p = mmap(0, 200000, 3, MAP_SHARED, f, 0); pid_t j = fork(); if (!j) for (;;) pause(); p[77] = 771; *(volatile pid_t *)&p[78] = j; for (;;) pause(); }
  do { usleep(2000); pread(open("/dev/shm/segt", O_RDONLY | O_CLOEXEC), &v, 4, 78 * 4); } while (!v); kill(v, SIGKILL); done(k); usleep(20000); f = open("/dev/shm/segt", O_RDWR); p = mmap(0, 200000, 3, MAP_SHARED, f, 0); C(p[77] == 771 && p[2000] == 4712); munmap(p, 200000); close(f); unlink("/dev/shm/segt");
}
static void t_reuse(void) {   // memory of finished and of killed users comes back, and comes back empty
  for (int r = 0; r < 40; r++) { u8 *p = anon(48 << 20); int dirty = 0; pid_t k = fork(); if (!k) { for (u32 i = 0; i < 48 << 20; i += 65536) { dirty |= p[i]; p[i] = 1; p[i + 65535] = 2; } if (r & 1) kill(getpid(), SIGKILL); _exit(dirty); } int s; waitpid(k, &s, 0); if (!(r & 1)) C(s == 0); C(p[65536 * 9] == 1 && p[65535] == 2); munmap(p, 48 << 20); }
}
static void t_speed(void) {
  volatile u32 *p = anon(65536); pid_t k = idle(); double t0 = now(); u32 s = 0; for (int i = 0; i < 2000000; i++) s += p[i & 8191]; double a = now(); for (int i = 0; i < 2000000; i++) p[i & 8191] = i; double b = now(); for (int i = 0; i < 300000; i++) __sync_fetch_and_add(&p[i & 63], 1); double c = now(); static char z[8192]; for (int i = 0; i < 20000; i++) memcpy((void *)p, z, 8192); double d = now(); done(k);
  printf("ns each: load %.0f, store %.0f, locked add %.0f; 8 KiB copy %.1f us\n", (a - t0) / 2, (b - a) / 2, (c - b) / .3, (d - c) / 20); C(s + 1);
}
int main(int c, char **v) {
  me = "/proc/self/exe"; if (c > 1 && !strcmp(v[1], "-peer")) return peer(); only = c > 1 ? v[1] : 0;
#define RUN(f) if (!only || !strcmp(only, #f)) { int b = bad; double t = now(); f(); printf("%s %s %.0f ms\n", bad == b ? "ok  " : "FAIL", #f, now() - t); fflush(stdout); }
  RUN(t_same) RUN(t_atomics) RUN(t_order) RUN(t_modes) RUN(t_shmfile) RUN(t_reuse) RUN(t_speed)
  printf("segment: %d checks, %d bad\n", n, bad); return bad != 0;
}
