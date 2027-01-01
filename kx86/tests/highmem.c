/* Addresses above 4 GiB: reservations, lazy memory, protection, chunk-crossing operands, code, syscalls, sharing, threads, fork. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <emmintrin.h>
static int n, bad; static const char *only; typedef unsigned char B;
#define C(x) do { n++; if (!(x)) { bad++; printf("BAD line %d: %s (errno %d)\n", __LINE__, #x, errno); fflush(stdout); } } while (0)
#define G (1ull << 30)
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static sigjmp_buf jb; static void *volatile fa; static volatile int fc, armed; static void onsegv(int s, siginfo_t *i, void *u) { if (!armed) { printf("BAD unexpected fault at %p code %d\n", i->si_addr, i->si_code); fflush(stdout); _exit(3); } armed = 0; fa = i->si_addr; fc = i->si_code; siglongjmp(jb, 1); }
#define FAULT(e, code) do { int r_ = sigsetjmp(jb, 1); if (!r_) { armed = 1; __asm__ volatile("" ::: "memory"); e; __asm__ volatile("" ::: "memory"); armed = 0; C(!"no fault"); } else C(fc == (code)); } while (0)
static void *res(void *at, size_t z, int fl) { return mmap(at, z, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | fl, -1, 0); }
static B *pool;
static void t_reserve(void) {
  void *at = (void *)0x3bf000000000; B *p = pool = res(at, 32 * G, 0); C(p == at); C(res(at, 4096, MAP_FIXED_NOREPLACE) == MAP_FAILED && errno == EEXIST); B *q = res(0, 1024 * G, 0); C(q != MAP_FAILED); C(!munmap(q, 1024 * G));
  FAULT(*(volatile B *)p, 2); C(fa == p); FAULT(p[5 * G] = 1, 2); C(!mprotect(p + G, 1 << 20, 3)); C(p[G] == 0); memset(p + G, 7, 1 << 20); C(p[G + 1048575] == 7); FAULT(p[G + (1 << 20)] = 1, 2); C(fa == p + G + (1 << 20)); FAULT(*(volatile B *)(p + G - 1), 2);
  FAULT(*(volatile long *)(p + G + (1 << 20) - 4), 2); C(fa == p + G + (1 << 20)); C(!mprotect(p + G, 4096, 1)); C(p[G] == 7); FAULT(p[G] = 1, 2); p[G + 4096] = 9;
  C(!madvise(p + G, 1 << 20, MADV_DONTNEED)); C(p[G + 4096] == 0); C(!munmap(p + G + 65536, 65536)); FAULT(*(volatile B *)(p + G + 65536), 1); C(p[G + 65535] == 0 && p[G + 131072] == 0);
  C(mprotect(p + G, 1 << 20, 3) < 0 && errno == ENOMEM); C(mmap(p + G + 65536, 65536, 3, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == p + G + 65536); C(!mprotect(p + G, 1 << 20, 3)); FAULT(*(volatile B *)0x800000000000, 128); FAULT(*(volatile B *)0x2000, 1);
}
static void t_lazy(void) { B *p = mmap(0, 64 * G, 3, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); C(p != MAP_FAILED); for (int i = 0; i < 64; i++) *(long *)(p + i * G + i * 4096) = i + 1; long s = 0; for (int i = 0; i < 64; i++) s += *(long *)(p + i * G + i * 4096); C(s == 64 * 65 / 2); C(!munmap(p, 64 * G));
  for (int r = 0; r < 40; r++) { p = mmap(0, 2 * G, 3, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); C(p != MAP_FAILED); long z = 0; for (int i = 0; i < (64 << 20); i += 65536) { z |= p[i]; p[i] = 1; } C(z == 0); munmap(p, 2 * G); } }
static uint64_t mix(B *p, int len, uint64_t h) { for (int r = 0; r < 60; r++) for (int i = 0; i + 16 <= len; i += 3) { *(uint64_t *)(p + i) += h; *(uint32_t *)(p + i + 5) ^= h >> 7; *(uint16_t *)(p + i + 9) -= r; p[i + 15]++; __m128i x = _mm_loadu_si128((void *)(p + i)); _mm_storeu_si128((void *)(p + i), _mm_add_epi32(x, _mm_set1_epi32(r))); *(double *)(p + i) = *(int *)(p + i + 4) * 0.5; h = h * 31 + *(uint64_t *)(p + i); } return h; }
static void t_cross(void) {   /* force neighbouring chunks apart, then run every width across the seam, and compare with low memory */
  B *p = pool + 2 * G; C(!mprotect(p, 1 << 20, 3)); p[65536] = 1; p[200000] = 1; p[0] = 1; p[131072] = 1; memset(p, 0, 1 << 20); static B low[4096]; for (int s = 1; s < 4; s++) { B *q = p + s * 65536 - 2048; memset(q, 0, 4096); memset(low, 0, 4096); C(mix(q, 4096, 99 + s) == mix(low, 4096, 99 + s)); C(!memcmp(q, low, 4096)); }
  B *q = p + 65536 - 100; for (int i = 0; i < 300; i++) q[i] = i; memmove(q + 7, q, 200); int ok = 1; for (int i = 0; i < 200; i++) ok &= q[7 + i] == (B)i; C(ok);
}
static void t_rep(void) { C(!mprotect(pool + 2 * G, 1 << 20, 3)); B *q = pool + 2 * G + 131072 - 5000, *d = q, *s; long c = 10000; __asm__ volatile("rep stosb" : "+D"(d), "+c"(c) : "a"(5) : "memory"); C(d == q + 10000 && q[0] == 5 && q[9999] == 5); q[6000] = 9; d = q + 20000; s = q; c = 1250; __asm__ volatile("rep movsq" : "+D"(d), "+S"(s), "+c"(c) : : "memory"); C(!memcmp(q, q + 20000, 10000)); d = q; c = 10000; __asm__ volatile("repne scasb" : "+D"(d), "+c"(c) : "a"(9) : "memory", "cc"); C(d == q + 6001); }
static void t_stack(void) {   /* run on a stack up there, its end on a chunk seam */
  pthread_attr_t a; pthread_t t; pthread_attr_init(&a); B *s = pool + 3 * G; C(!mprotect(s, 1 << 20, 3)); C(!pthread_attr_setstack(&a, s, 1 << 20)); extern void *deep(void *); void *r; C(!pthread_create(&t, &a, deep, (void *)2000)); pthread_join(t, &r); C(r == (void *)(2000l * 2001 / 2)); }
__attribute__((noinline)) static long rec(long k) { volatile char b[200]; b[k & 127] = 1; return k ? k + rec(k - 1) + b[k & 127] - 1 : 0; }
void *deep(void *p) { long r = 0; for (int i = 0; i < 30; i++) r = rec((long)p); return (void *)r; }
static void t_code(void) {
  B *p = pool + 4 * G + 65536 - 3; C(!mprotect((void *)((uintptr_t)p & -4096l), 12288, 7)); for (int v = 0; v < 20; v++) { B c[] = {0xB8, v, 0, 0, 0, 0x01, 0xF8, 0x8B, 0x0D, 1, 0, 0, 0, 0xC3, 9, 0, 0, 0}; memcpy(p, c, sizeof c); int r = 0; for (int i = 0; i < 100; i++) r += ((int (*)(int))p)(i); C(r == 4950 + 100 * v); }
  C(!mprotect((void *)((uintptr_t)p & -4096l), 12288, 3)); FAULT(((int (*)(int))p)(1), 2); C(!mprotect((void *)((uintptr_t)p & -4096l), 12288, 7)); C(((int (*)(int))p)(1) == 20); C(!madvise((void *)((uintptr_t)p & -65536l), 131072, MADV_DONTNEED)); memset(p, 0xC3, 1); B c[] = {0xB8, 77, 0, 0, 0, 0xC3}; C(!mprotect((void *)((uintptr_t)p & -65536l), 131072, 7)); memcpy(p, c, 6); C(((int (*)(int))p)(1) == 77);
}
static void t_sys(void) {
  B *p = pool + 5 * G; C(!mprotect(p, 1 << 20, 3)); p[300000] = p[70000] = 1; for (int i = 0; i < 400000; i++) p[i] = i * 7; int f = open("/tmp/hm", O_RDWR | O_CREAT | O_TRUNC, 0600); C(write(f, p, 400000) == 400000); B *q = pool + 6 * G; C(!mprotect(q, 1 << 20, 3)); q[65536 * 3] = q[65536] = 1; C(pread(f, q + 100, 400000, 0) == 400000); C(!memcmp(p, q + 100, 400000));
  struct iovec *v = (void *)(p + 65536 - 24); v[0] = (struct iovec){q, 65530}; v[1] = (struct iovec){q + 65530, 20}; C(writev(f, v, 2) == 65550); strcpy((char *)p + 65536 - 4, "/tmp/hm"); C(open((char *)p + 65536 - 4, O_RDONLY) >= 0); C(read(f, pool + 7 * G, 10) <= 0);
  lseek(f, 0, 0); C(read(f, p + (1 << 20) - 5, 10) < 0 && errno == EFAULT); B *m = mmap(pool + 8 * G + 4096, 200000, 3, MAP_PRIVATE | MAP_FIXED, f, 4096); C(m == pool + 8 * G + 4096); C(!memcmp(m, q + 4196, 200000)); m[0]++; B b; pread(f, &b, 1, 4096); C(b != m[0]); B *z = mremap(m, 200704, 400000, MREMAP_MAYMOVE); C(z != MAP_FAILED && z[1] == q[4197] && z[399999] == 0);
  _Atomic int *w = (void *)(p + 65536 * 2 - 4); *w = 0; struct timespec ts = {0, 10000000}; C(syscall(SYS_futex, w, 128, 0, &ts, 0, 0) < 0 && errno == ETIMEDOUT); close(f);
}
static void t_files(void) {   /* calls that return data, into low and high buffers, plus their error paths */
  mkdir("/tmp/hd", 0755); char nm[32]; for (int i = 0; i < 90; i++) { sprintf(nm, "/tmp/hd/f%d", i); close(open(nm, O_CREAT | O_RDWR, 0600)); } int k = 0; DIR *d = opendir("/tmp/hd"); struct dirent *e; while ((e = readdir(d))) k += e->d_name[0] == 'f'; C(k == 90); closedir(d);
  B *p = pool + 23 * G; C(!mprotect(p, 1 << 20, 3)); int f = open("/tmp/hd", O_RDONLY | O_DIRECTORY); long r, t = 0; B *q = p + 65536 - 700; while ((r = syscall(SYS_getdents64, f, q, 2048)) > 0) for (long o = 0; o < r; o += *(unsigned short *)(q + o + 16)) t += q[o + 19] == 'f'; C(t == 90); lseek(f, 0, 0); C(syscall(SYS_getdents64, f, 16, 2048) < 0 && errno == EFAULT); close(f);
  struct rlimit *l = (void *)(p + 8); C(!getrlimit(RLIMIT_NOFILE, l) && l->rlim_cur > 0); C(!mprotect(p, 4096, 1)); C(getrlimit(RLIMIT_NOFILE, l) < 0 && errno == EFAULT); struct statfs s; C(!statfs("/tmp", &s) && s.f_bsize == 4096 && s.f_blocks > 0); C(statfs("/nope", &s) < 0);
  char *z = (char *)p + 8192 - 9; C(!mprotect(p + 4096, 4096, 3) && !mprotect(p + 8192, 4096, 0)); strcpy(z, "/tmp/hd/"); C(!access(z, F_OK)); z[8] = 'x'; C(access(z, F_OK) < 0 && errno == EFAULT); C(!mprotect(p + 8192, 4096, 3)); strcpy(z + 8, "f1"); C(!access(z, F_OK));
  f = open("/tmp/hd/f1", O_RDWR); C(!fallocate(f, 0, 0, 70000) && lseek(f, 0, 2) == 70000); close(f); pthread_mutexattr_t a; pthread_mutex_t m; pthread_mutexattr_init(&a); C(!pthread_mutexattr_setprotocol(&a, PTHREAD_PRIO_INHERIT)); C(!pthread_mutex_init(&m, &a)); C(!pthread_mutex_lock(&m)); C(pthread_mutex_trylock(&m) == EBUSY); C(!pthread_mutex_unlock(&m)); }
static void t_shared(void) { int f = open("/tmp/hs", O_RDWR | O_CREAT | O_TRUNC, 0600); ftruncate(f, 200000); B *p = mmap(pool + 9 * G, 200000, 3, MAP_SHARED | MAP_FIXED, f, 0); C(p == pool + 9 * G); *(long *)(p + 65536 - 4) = 0x1122334455667788; pid_t k = fork(); if (!k) { if (*(long *)(p + 65532) != 0x1122334455667788) _exit(1); for (int i = 0; i < 500; i++) atomic_fetch_add((_Atomic int *)(p + 131072), 1); _exit(0); } for (int i = 0; i < 500; i++) atomic_fetch_add((_Atomic int *)(p + 131072), 1); int s; waitpid(k, &s, 0); C(s == 0); C(*(int *)(p + 131072) == 1000); C(!munmap(p, 200000)); int v; pread(f, &v, 4, 131072); C(v == 1000); }
static _Atomic long cnt; static void *churn(void *a) { long id = (long)a, e = 0; B *p = pool + (10 + id) * G; for (int r = 0; r < 60; r++) { if (mprotect(p, 1 << 20, 3)) e++; for (int i = 0; i < 1 << 20; i += 4096) { if (p[i]) e++; *(long *)(p + i) = id + i; } for (int i = 0; i < 1 << 20; i += 4096) if (*(long *)(p + i) != id + i) e++; if (r & 1) { if (madvise(p, 1 << 20, MADV_DONTNEED) || mprotect(p, 1 << 20, 0)) e++; } else { if (mmap(p, 1 << 20, 0, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != p) e++; } atomic_fetch_add((_Atomic long *)(pool + 20 * G + 65536 - 8), 1); } return (void *)e; }
static void t_threads(void) { C(!mprotect(pool + 20 * G, 1 << 20, 3)); pthread_t t[4]; for (long i = 0; i < 4; i++) pthread_create(&t[i], 0, churn, (void *)i); for (int i = 0; i < 4; i++) { void *r; pthread_join(t[i], &r); C(r == 0); } C(*(long *)(pool + 20 * G + 65528) == 240); }
static void t_fork(void) { long *p = (void *)(pool + 21 * G); C(!mprotect(p, 1 << 20, 3)); p[0] = 5; pid_t k = fork(); if (!k) { if (p[0] != 5) _exit(1); p[0] = 6; p[20000] = 7; _exit(p[20000] != 7); } int s; waitpid(k, &s, 0); C(s == 0); C(p[0] == 5 && p[20000] == 0); }
__attribute__((noinline)) static uint64_t walk(uint64_t *p, int k) { uint64_t h = 0; for (int r = 0; r < 40; r++) for (int i = 0; i < k; i++) { h = h * 31 + p[i]; p[i] = h; } return h; }
static void t_speed(void) { int k = 1 << 17; uint64_t *l = malloc(k * 8), *h = (void *)(pool + 22 * G); memset(l, 0, k * 8); C(!mprotect(h, k * 8, 3)); walk(h, k); memset(h, 0, k * 8); double a = now(); uint64_t x = walk(l, k); double b = now(); uint64_t y = walk(h, k); double c = now(); C(x == y); printf("same loop: low %.0f ms, high %.0f ms\n", b - a, c - b); }
int main(int c, char **v) {
  only = c > 1 ? v[1] : 0; struct sigaction sa = {.sa_sigaction = onsegv, .sa_flags = SA_SIGINFO | SA_NODEFER}; sigaction(SIGSEGV, &sa, 0);
#define RUN(f) if (!only || !strcmp(only, #f) || !strcmp(#f, "t_reserve")) { int b = bad; f(); printf("%s %s\n", bad == b ? "ok  " : "FAIL", #f); fflush(stdout); }
  RUN(t_reserve) RUN(t_lazy) RUN(t_cross) RUN(t_rep) RUN(t_stack) RUN(t_code) RUN(t_sys) RUN(t_files) RUN(t_shared) RUN(t_threads) RUN(t_fork) RUN(t_speed)
  printf("highmem: %d checks, %d bad\n", n, bad); return bad != 0;
}
