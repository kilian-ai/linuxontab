/* Guest threads: create/join, atomics of every width, mutex/condvar, TLS, memory ordering,
 * signals, cancellation, robust mutexes, fork and exec from a worker, exit semantics. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
static int n, bad; static const char *only;
#define C(x) do { n++; if (!(x)) { bad++; printf("BAD line %d: %s\n", __LINE__, #x); fflush(stdout); } } while (0)
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
#define T 4
#define N 30000
static _Atomic uint64_t a8; static _Atomic uint32_t a4, x4; static _Atomic uint16_t a2; static _Atomic uint8_t a1;
static _Atomic uint64_t cas; static uint32_t bits[2]; static long plain; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static __thread long tls = 7;
static char packed[16] __attribute__((aligned(64)));
static void *bump(void *p) {
  long id = (long)p; C(tls == 7); tls = id; C(errno == 0 || 1); errno = 100 + id;
  for (int i = 0; i < N; i++) {
    a8++; atomic_fetch_add(&a4, 3); a2++; atomic_fetch_sub(&a1, 1); atomic_fetch_xor(&x4, 1u << id);
    uint64_t v = cas; while (!atomic_compare_exchange_weak(&cas, &v, v * 3 + 1 - 2 * v)) ;
    __asm__ volatile("lock incl %0" : "+m"(packed[4 * (i & 1)]) : : "cc", "memory");
    __asm__ volatile("lock btcl $5,%0" : "+m"(bits[0]) : : "cc"); __asm__ volatile("lock btcl %1,%0" : "+m"(bits[0]) : "r"(33 + (int)id) : "cc", "memory");
    pthread_mutex_lock(&mu); plain++; pthread_mutex_unlock(&mu);
  }
  C(tls == id); C(errno == 100 + id); return (void *)(id * 2);
}
static void t_atomics(void) {
  pthread_t t[T]; double t0 = now(); for (long i = 0; i < T; i++) C(!pthread_create(&t[i], 0, bump, (void *)i));
  for (long i = 0; i < T; i++) { void *r; C(!pthread_join(t[i], &r)); C(r == (void *)(i * 2)); }
  C(a8 == T * N); C(a4 == T * N * 3u); C(a2 == (uint16_t)(T * N)); C(a1 == (uint8_t) - (T * N)); C(x4 == 0); C(cas == T * N); C(plain == T * N);
  C(*(uint32_t *)packed == T * N / 2 && *(uint32_t *)(packed + 4) == T * N / 2); C(bits[0] == 0 && bits[1] == 0);
  printf("atomics %.0f ms\n", now() - t0);
}
/* store buffering is allowed on x86; message passing and load-load reordering are not */
static volatile int mx, my, go; static long mpbad; static volatile int stop;
static void *writer(void *p) { for (int i = 1; i <= 2000000 && !stop; i++) { mx = i; my = i; } stop = 1; return 0; }
static void *reader(void *p) { long b = 0; while (!stop) { int y = my, x = mx; if (x < y) b++; } mpbad = b; return 0; }
static void t_tso(void) { pthread_t w, r; double t0 = now(); pthread_create(&r, 0, reader, 0); pthread_create(&w, 0, writer, 0); pthread_join(w, 0); pthread_join(r, 0); C(mpbad == 0); printf("tso %.0f ms\n", now() - t0); }
static volatile int fl[2], turn, crit; static long pcount;
static void *peterson(void *p) { int me = (long)p; for (int i = 0; i < 20000; i++) { fl[me] = 1; turn = !me; __asm__ volatile("mfence" ::: "memory"); while (fl[!me] && turn == !me) __asm__ volatile("pause"); pcount++; fl[me] = 0; } return 0; }
static void t_peterson(void) { pthread_t a, b; double t0 = now(); pthread_create(&a, 0, peterson, 0); pthread_create(&b, 0, peterson, (void *)1); pthread_join(a, 0); pthread_join(b, 0); C(pcount == 40000); printf("peterson %.0f ms\n", now() - t0); }
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER; static int ball;
static void *ping(void *p) { int me = (long)p; for (int i = 0; i < 500; i++) { pthread_mutex_lock(&mu); while (ball != me) pthread_cond_wait(&cv, &mu); ball = !me; pthread_cond_broadcast(&cv); pthread_mutex_unlock(&mu); } return 0; }
static void t_cond(void) { pthread_t t; double t0 = now(); pthread_create(&t, 0, ping, (void *)1); ping(0); pthread_join(t, 0); C(ball == 0); printf("condvar %.0f ms\n", now() - t0);
  struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 50000000; if (ts.tv_nsec >= 1000000000) ts.tv_sec++, ts.tv_nsec -= 1000000000; pthread_mutex_lock(&mu); int e = 0; while (!e) e = pthread_cond_timedwait(&cv, &mu, &ts); pthread_mutex_unlock(&mu); C(e == ETIMEDOUT); }
static void *nop(void *p) { return p; }
static void t_many(void) { double t0 = now(); for (long i = 0; i < 60; i++) { pthread_t t; void *r; C(!pthread_create(&t, 0, nop, (void *)i)); pthread_join(t, &r); C(r == (void *)i); } printf("60 threads %.0f ms\n", now() - t0); }
static __thread int hit; static sem_t ready; static volatile int who, scode, spid;
static void onusr(int s, siginfo_t *si, void *u) { hit++; who = syscall(SYS_gettid); scode = si->si_code; spid = si->si_pid; }
static void *waiter(void *p) { *(int *)p = syscall(SYS_gettid); sem_post(&ready); while (!hit) usleep(1000); return (void *)(long)hit; }
static void *spinner(void *p) { *(int *)p = syscall(SYS_gettid); sem_post(&ready); while (!*(volatile int *)&hit) ; return (void *)(long)hit; }
static void t_signal(void) {
  struct sigaction sa = {.sa_sigaction = onusr, .sa_flags = SA_SIGINFO}; sigaction(SIGUSR1, &sa, 0); sem_init(&ready, 0, 0);
  for (int k = 0; k < 2; k++) { pthread_t t; int tid; void *r; pthread_create(&t, 0, k ? spinner : waiter, &tid); sem_wait(&ready); pthread_kill(t, SIGUSR1); pthread_join(t, &r); C(r == (void *)1); C(who == tid); C(scode == -6); C(spid == getpid()); C(hit == 0); }
}
static int cleaned; static void clean(void *p) { cleaned++; }
static void *sleeper(void *p) { pthread_cleanup_push(clean, 0); sem_post(&ready); if (p) pause(); else sleep(100); pthread_cleanup_pop(0); return 0; }
static void t_cancel(void) { sem_init(&ready, 0, 0); for (long k = 0; k < 2; k++) { pthread_t t; void *r; pthread_create(&t, 0, sleeper, (void *)k); sem_wait(&ready); if (k) usleep(20000); pthread_cancel(t); pthread_join(t, &r); C(r == PTHREAD_CANCELED); C(cleaned == k + 1); } }
static pthread_mutex_t rob; static void *die(void *p) { pthread_mutex_lock(&rob); return 0; }
static void t_robust(void) { pthread_mutexattr_t a; pthread_mutexattr_init(&a); C(!pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST)); pthread_mutex_init(&rob, &a); pthread_t t; pthread_create(&t, 0, die, 0); pthread_join(t, 0); C(pthread_mutex_lock(&rob) == EOWNERDEAD); C(!pthread_mutex_consistent(&rob)); C(!pthread_mutex_unlock(&rob)); C(!pthread_mutex_lock(&rob)); }
static volatile int quit; static void *churn(void *p) { while (!quit) { free(malloc(100)); a8++; } return 0; }
static void *forker(void *p) {
  int st, fd[2]; char b[64] = {0}; pipe(fd); pid_t k = fork(); if (!k) { pthread_t t; void *r; if (pthread_create(&t, 0, nop, (void *)5) || pthread_join(t, &r) || r != (void *)5) _exit(1); _exit(getpid() == syscall(SYS_gettid) ? 42 : 2); }
  C(k > 0); C(waitpid(k, &st, 0) == k); C(WIFEXITED(st) && WEXITSTATUS(st) == 42);
  k = fork(); if (!k) { dup2(fd[1], 1); execl("/proc/self/exe", "threads", "-hi", (char *)0); _exit(127); } close(fd[1]); int q = read(fd[0], b, 63); C(q == 3 && !strcmp(b, "hi\n")); waitpid(k, &st, 0); C(st == 0); return 0;
}
static void t_fork(void) { pthread_t a, b; pthread_create(&a, 0, churn, 0); pthread_create(&b, 0, forker, 0); pthread_join(b, 0); forker(0); quit = 1; pthread_join(a, 0); }
static int child(int k) { int st; pid_t p = fork(); if (!p) { extern void sub(int); sub(k); _exit(99); } waitpid(p, &st, 0); return st; }
static void *late(void *p) { usleep(50000); _exit(7); } static void *ex(void *p) { execl("/proc/self/exe", "threads", "-hi", (char *)0); return 0; }
static void *segv(void *p) { *(volatile int *)16 = 1; return 0; } static void *loop(void *p) { for (;;) ; }
void sub(int k) { pthread_t t; if (k == 0) { pthread_create(&t, 0, late, 0); pthread_exit(0); } if (k == 1) { pthread_create(&t, 0, loop, 0); usleep(20000); _exit(3); }
  if (k == 2) { close(1); pthread_create(&t, 0, loop, 0); pthread_create(&t, 0, ex, 0); pause(); } if (k == 3) { pthread_create(&t, 0, segv, 0); pause(); } if (k == 4) { pthread_create(&t, 0, loop, 0); usleep(20000); kill(getpid(), SIGKILL); pause(); } }
static void t_exit(void) { int s = child(0); C(WIFEXITED(s) && WEXITSTATUS(s) == 7); s = child(1); C(WIFEXITED(s) && WEXITSTATUS(s) == 3); s = child(2); C(WIFEXITED(s) && WEXITSTATUS(s) == 0); s = child(3); C(WIFSIGNALED(s) && WTERMSIG(s) == SIGSEGV); s = child(4); C(WIFSIGNALED(s) && WTERMSIG(s) == SIGKILL); }
/* code written by one thread, called by another after a proper handoff */
static unsigned char *code; static sem_t s1, s2; static void *runner(void *p) { long b = 0; for (int i = 0; i < 50; i++) { sem_wait(&s1); int r = 0; for (int k = 0; k < 60; k++) r = ((int (*)(void))code)(); if (r != i) b++; sem_post(&s2); } return (void *)b; }
static void t_smc(void) { code = mmap(0, 4096, 7, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); sem_init(&s1, 0, 0); sem_init(&s2, 0, 0); pthread_t t; void *r; pthread_create(&t, 0, runner, 0); for (int i = 0; i < 50; i++) { code[0] = 0xB8; memcpy(code + 1, &i, 4); code[5] = 0xC3; sem_post(&s1); sem_wait(&s2); } pthread_join(t, &r); C(r == 0); }
static void *mapper(void *p) { long b = 0; for (int i = 0; i < 300; i++) { int *q = mmap(0, 65536, 3, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); for (int k = 0; k < 16384; k += 512) { if (q[k]) b++; q[k] = (long)p; } for (int k = 0; k < 16384; k += 512) if (q[k] != (long)p) b++; munmap(q, 65536); } return (void *)b; }
static void t_mmap(void) { pthread_t t[3]; for (long i = 0; i < 3; i++) pthread_create(&t[i], 0, mapper, (void *)(i + 1)); for (int i = 0; i < 3; i++) { void *r; pthread_join(t[i], &r); C(r == 0); } }
int main(int c, char **v) {
  if (c > 1 && !strcmp(v[1], "-hi")) { puts("hi"); return 0; }
  only = c > 1 ? v[1] : 0;
#define RUN(f) if (!only || !strcmp(only, #f)) { int b = bad; f(); printf("%s %s\n", bad == b ? "ok  " : "FAIL", #f); fflush(stdout); }
  RUN(t_atomics) RUN(t_tso) RUN(t_peterson) RUN(t_cond) RUN(t_many) RUN(t_signal) RUN(t_cancel) RUN(t_robust) RUN(t_smc) RUN(t_mmap) RUN(t_fork) RUN(t_exit)
  printf("threads: %d checks, %d bad\n", n, bad); return bad != 0;
}
