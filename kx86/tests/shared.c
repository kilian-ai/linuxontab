/* MAP_SHARED: between threads, fork children and unrelated processes; atomics, futexes, files. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
static int n, bad; static const char *only, *me;
#define C(x) do { n++; if (!(x)) { bad++; printf("BAD line %d: %s (errno %d)\n", __LINE__, #x, errno); fflush(stdout); } } while (0)
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static void *anon(size_t z) { void *p = mmap(0, z, 3, MAP_SHARED | MAP_ANONYMOUS, -1, 0); C(p != MAP_FAILED); return p; }
static int waitok(pid_t p) { int s; while (waitpid(p, &s, 0) < 0 && errno == EINTR) ; return s == 0; }
struct sh { _Atomic int a, b, go; _Atomic long l; _Atomic char c[8]; int plain; pthread_mutex_t m; pthread_cond_t cv; sem_t s1, s2; int ball; char buf[9000]; };
static void t_basic(void) {
  int *p = anon(8192); C(p[0] == 0 && p[2047] == 0); p[0] = 7; pid_t k = fork();
  if (!k) { if (p[0] != 7) _exit(1); p[1] = 8; strcpy((char *)p + 4090, "across pages"); _exit(0); }
  C(waitok(k)); C(p[1] == 8); C(!strcmp((char *)p + 4090, "across pages")); k = fork(); if (!k) { execl(me, me, "-exit", (char *)0); _exit(9); } C(waitok(k)); C(p[1] == 8);
  for (int i = 0; i < 300; i++) p[2]++; C(p[2] == 300); C(!munmap(p, 8192));
}
static void t_atomic(void) {
  struct sh *s = anon(sizeof *s); double t0 = now(); pid_t k[3]; enum { N = 1500 };
  for (int i = 0; i < 3; i++) if (!(k[i] = fork())) { while (!s->go) __builtin_ia32_pause(); for (int j = 0; j < N; j++) { s->a++; atomic_fetch_add(&s->l, 5); s->c[i]++; int v = s->b; while (!atomic_compare_exchange_weak(&s->b, &v, v + 1)) ; } _exit(0); }
  s->go = 1; for (int j = 0; j < N; j++) { s->a++; atomic_fetch_add(&s->l, 5); int v = s->b; while (!atomic_compare_exchange_weak(&s->b, &v, v + 1)) ; }
  for (int i = 0; i < 3; i++) C(waitok(k[i])); C(s->a == 4 * N); C(s->b == 4 * N); C(s->l == 20 * N); C(s->c[1] == (char)N); printf("atomics %.0f ms\n", now() - t0);
}
static void minit(struct sh *s) { pthread_mutexattr_t a; pthread_mutexattr_init(&a); pthread_mutexattr_setpshared(&a, 1); pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST); pthread_mutex_init(&s->m, &a); pthread_condattr_t c; pthread_condattr_init(&c); pthread_condattr_setpshared(&c, 1); pthread_cond_init(&s->cv, &c); sem_init(&s->s1, 1, 0); sem_init(&s->s2, 1, 0); }
static void t_mutex(void) {
  struct sh *s = anon(sizeof *s); minit(s); double t0 = now(); pid_t k[2]; for (int i = 0; i < 2; i++) if (!(k[i] = fork())) { for (int j = 0; j < 300; j++) { pthread_mutex_lock(&s->m); int v = s->plain; if (!(j & 15)) sched_yield(); s->plain = v + 1; pthread_mutex_unlock(&s->m); } _exit(0); }
  C(waitok(k[0])); C(waitok(k[1])); C(s->plain == 600); printf("mutex %.0f ms\n", now() - t0); t0 = now();
  if (!(k[0] = fork())) { for (int i = 0; i < 100; i++) { sem_wait(&s->s1); s->plain++; sem_post(&s->s2); } _exit(0); } s->plain = 0; for (int i = 0; i < 100; i++) { sem_post(&s->s1); sem_wait(&s->s2); if (s->plain != i + 1) C(0); } C(waitok(k[0])); printf("100 semaphore round trips %.0f ms\n", now() - t0); t0 = now();
  if (!(k[0] = fork())) { for (int i = 0; i < 50; i++) { pthread_mutex_lock(&s->m); while (!s->ball) pthread_cond_wait(&s->cv, &s->m); s->ball = 0; pthread_cond_signal(&s->cv); pthread_mutex_unlock(&s->m); } _exit(0); }
  for (int i = 0; i < 50; i++) { pthread_mutex_lock(&s->m); while (s->ball) pthread_cond_wait(&s->cv, &s->m); s->ball = 1; pthread_cond_signal(&s->cv); pthread_mutex_unlock(&s->m); } C(waitok(k[0])); printf("50 condvar hand-offs %.0f ms\n", now() - t0);
  if (!(k[0] = fork())) { pthread_mutex_lock(&s->m); _exit(0); } waitok(k[0]); C(pthread_mutex_lock(&s->m) == EOWNERDEAD); C(!pthread_mutex_consistent(&s->m)); C(!pthread_mutex_unlock(&s->m));
}
static long fx(void *p, int op, int v, void *t, void *q, int v3) { return syscall(SYS_futex, p, op, v, t, q, v3); }
static void t_futex(void) {
  _Atomic int *p = anon(4096); struct timespec ts = {0, 30000000}; for (int pass = 0; pass < 2; pass++) {
    double t0 = now(); C(fx((void *)p, FUTEX_WAIT, 1, 0, 0, 0) < 0 && errno == EAGAIN); C(fx((void *)p, FUTEX_WAIT, 0, &ts, 0, 0) < 0 && errno == ETIMEDOUT); double d = now() - t0; C(d > 25 && d < 2000); C(fx((void *)p, FUTEX_WAKE, 9, 0, 0, 0) == 0);
    pid_t k[3]; if (!pass) { k[0] = fork(); if (!k[0]) { usleep(300000); _exit(0); } } else { waitok(k[0]); } }
  pid_t k[3]; p[1] = 0; for (int i = 0; i < 3; i++) if (!(k[i] = fork())) { p[1]++; long r = fx((void *)p, FUTEX_WAIT, 0, 0, 0, 0); p[2]++; _exit(r != 0); }
  while (p[1] < 3) usleep(1000); usleep(50000); C(fx((void *)p, FUTEX_WAKE, 1, 0, 0, 0) == 1); usleep(30000); C(p[2] == 1); C(fx((void *)p, FUTEX_CMP_REQUEUE, 0, (void *)9, (void *)(p + 8), 0) == 2); C(fx((void *)p, FUTEX_WAKE, 9, 0, 0, 0) == 0); C(fx((void *)(p + 8), FUTEX_WAKE, 9, 0, 0, 0) == 2); for (int i = 0; i < 3; i++) C(waitok(k[i])); C(p[2] == 3);
}
static void t_file(void) {   /* an unrelated process maps the same file while we hold it in fast mode */
  int f = open("/tmp/shf", O_RDWR | O_CREAT | O_TRUNC, 0666); C(f >= 0); C(!ftruncate(f, 10000)); int *p = mmap(0, 12288, 3, MAP_SHARED, f, 0); C(p != MAP_FAILED); p[0] = 11; p[2400] = 22;
  C(!msync(p, 12288, MS_SYNC)); int v = 0; C(pread(f, &v, 4, 0) == 4 && v == 11); p[1] = 12; C(pread(f, &v, 4, 4) == 4 && v == 12); v = 99; C(pwrite(f, &v, 4, 8) == 4); C(p[2] == 99);
  int pi[2], po[2]; pipe(pi); pipe(po); pid_t k = fork(); if (!k) { close(pi[1]); dup2(pi[0], 0); dup2(po[1], 1); execl(me, me, "-peer", (char *)0); _exit(9); } close(po[1]); close(pi[0]);
  char c; C(read(po[0], &c, 1) == 1 && c == 'r'); C(p[10] == 11 + 22); p[11] = 555; C(write(pi[1], "x", 1) == 1); C(read(po[0], &c, 1) == 1 && c == 'y'); C(p[12] == 556); close(pi[1]); C(waitok(k));
  double t0 = now(); for (int i = 0; i < 200000; i++) ((volatile int *)p)[20 + (i & 7)]++; double d = now() - t0; C(p[20] == 25000); C(d < 1000); printf("200000 updates after the peer left %.0f ms\n", d);
  p[2] = 1234; C(!munmap(p, 12288)); C(pread(f, &v, 4, 8) == 4 && v == 1234); struct stat s; C(!fstat(f, &s) && s.st_size == 10000);
  int r = open("/tmp/shf", O_RDONLY); C(mmap(0, 4096, 3, MAP_SHARED, r, 0) == MAP_FAILED && errno == EACCES); int *q = mmap(0, 4096, 1, MAP_SHARED, r, 0); C(q != MAP_FAILED && q[2] == 1234); C(mprotect(q, 4096, 3) < 0 && errno == EACCES); v = 4321; C(pwrite(f, &v, 4, 8) == 4); C(q[2] == 4321); munmap(q, 4096); close(r);
  int *a = mmap(0, 4096, 3, MAP_SHARED, f, 0), *b = mmap(0, 4096, 3, MAP_SHARED, f, 0); C(a != b); a[5] = 77; C(b[5] == 77); b[5] = 78; C(a[5] == 78); munmap(a, 4096); C(b[5] == 78); munmap(b, 4096); close(f);
}
static long writes(void) { unsigned long v[5] = {0}; FILE *f = fopen("/sys/block/vda/stat", "r"); if (!f) return -1; fscanf(f, "%lu %lu %lu %lu %lu", v, v + 1, v + 2, v + 3, v + 4); fclose(f); return v[4]; }
static void t_durable(void) {   // MAP_SYNC must be refused on a normal disk; MS_SYNC must reach the disk
  int f = open("/root/shd", O_RDWR | O_CREAT | O_TRUNC, 0666); C(f >= 0); C(!ftruncate(f, 65536)); fsync(f);
  C(mmap(0, 65536, 3, 3 | 0x80000, f, 0) == MAP_FAILED && errno == EOPNOTSUPP); C(mmap(0, 65536, 3, 3 | 0x200000, f, 0) == MAP_FAILED && errno == EOPNOTSUPP); C(mmap(0, 4096, 3, 3 | MAP_ANONYMOUS, -1, 0) == MAP_FAILED && errno == EINVAL);
  char *p = mmap(0, 65536, 3, 3 | MAP_POPULATE | MAP_NORESERVE, f, 0); C(p != MAP_FAILED); char *q = mmap(0, 65536, 3, MAP_SHARED | 0x80000, f, 0); C(q != MAP_FAILED); munmap(q, 65536);
  long w = writes(); for (int k = 0; k < 20; k++) { p[k * 3000] = k + 1; C(!msync(p, 65536, MS_SYNC)); } if (w >= 0) C(writes() - w >= 20);
  C(msync(p, 65536, MS_SYNC | MS_ASYNC) < 0 && errno == EINVAL); C(!msync(p, 65536, MS_ASYNC)); char c; C(pread(f, &c, 1, 57000) == 1 && c == 20); munmap(p, 65536); close(f); unlink("/root/shd");
}
static int peer(void) { int f = open("/tmp/shf", O_RDWR); int *p = mmap(0, 12288, 3, MAP_SHARED, f, 0); close(f); if (p == MAP_FAILED) return 1; p[10] = p[0] + p[2400]; write(1, "r", 1); char c; if (read(0, &c, 1) != 1 || p[11] != 555) return 2; p[12] = p[11] + 1; write(1, "y", 1); read(0, &c, 1); return 0; }
static void t_syscall(void) {   /* the kernel reads and writes shared buffers, also while another process is active in them */
  struct sh *s = anon(sizeof *s); int p[2]; pipe(p); int t = open("/tmp/shf", O_RDWR | O_CREAT, 0666); ftruncate(t, 10000); close(t); pid_t k = fork(); if (!k) { int r = read(p[0], s->buf + 100, 50); s->buf[150] = 'Z'; _exit(r != 5); }
  usleep(50000); strcpy(s->buf + 110, "mine"); C(write(p[1], "hello", 5) == 5); C(waitok(k)); C(!memcmp(s->buf + 100, "hello", 5)); C(!strcmp(s->buf + 110, "mine")); C(s->buf[150] == 'Z');
  strcpy(s->buf, "/tmp/shf"); struct stat *st = (void *)(s->buf + 4000); C(!stat(s->buf, st)); C(st->st_size == 10000); int f = open("/tmp/shb", O_RDWR | O_CREAT | O_TRUNC, 0666); memset(s->buf, 'q', 9000); struct iovec v[2] = {{s->buf, 5000}, {s->buf + 5000, 4000}}; C(writev(f, v, 2) == 9000); memset(s->buf, 0, 9000); C(pread(f, s->buf, 9000, 0) == 9000); C(s->buf[0] == 'q' && s->buf[8999] == 'q'); close(f);
}
static volatile int stop; static int *tp; static void *hammer(void *p) { int i = (long)p; while (!stop) ((volatile int *)tp)[i]++; return 0; }
static void t_demote(void) {   /* mode change under running threads must not lose a store */
  tp = anon(4096); pthread_t t[3]; for (long i = 0; i < 3; i++) pthread_create(&t[i], 0, hammer, (void *)(i + 1)); int last[4] = {0}, back = 0;
  for (int r = 0; r < 12; r++) { usleep(5000); pid_t k = fork(); if (!k) { tp[10 + r] = r + 1; _exit(0); } C(waitok(k)); for (int i = 1; i < 4; i++) { int v = ((volatile int *)tp)[i]; if (v < last[i]) back++; last[i] = v; } }
  stop = 1; for (int i = 0; i < 3; i++) pthread_join(t[i], 0); C(back == 0); for (int r = 0; r < 12; r++) C(tp[10 + r] == r + 1); for (int i = 1; i < 4; i++) C(tp[i] > 100);
}
static void t_memfd(void) {
  int f = syscall(SYS_memfd_create, "x", 1); C(f >= 0); C(!ftruncate(f, 65536)); char *p = mmap(0, 65536, 3, MAP_SHARED, f, 0); C(p != MAP_FAILED); strcpy(p + 40000, "via memfd"); int sv[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sv); pid_t k = fork();
  if (!k) { munmap(p, 65536); close(f); char d; struct iovec v = {&d, 1}; char ct[CMSG_SPACE(4)]; struct msghdr h = {.msg_iov = &v, .msg_iovlen = 1, .msg_control = ct, .msg_controllen = sizeof ct}; if (recvmsg(sv[1], &h, 0) != 1) _exit(1); struct cmsghdr *m = CMSG_FIRSTHDR(&h); if (!m || m->cmsg_type != SCM_RIGHTS || m->cmsg_len != CMSG_LEN(4)) _exit(2); int g; memcpy(&g, CMSG_DATA(m), 4); char *q = mmap(0, 65536, 3, MAP_SHARED, g, 0); if (q == MAP_FAILED) _exit(3); if (strcmp(q + 40000, "via memfd")) _exit(4); strcpy(q + 100, "reply"); _exit(0); }
  char d = 1; struct iovec v = {&d, 1}; char ct[CMSG_SPACE(4)] = {0}; struct msghdr h = {.msg_iov = &v, .msg_iovlen = 1, .msg_control = ct, .msg_controllen = sizeof ct}; struct cmsghdr *m = CMSG_FIRSTHDR(&h); m->cmsg_level = SOL_SOCKET; m->cmsg_type = SCM_RIGHTS; m->cmsg_len = CMSG_LEN(4); memcpy(CMSG_DATA(m), &f, 4); C(sendmsg(sv[0], &h, 0) == 1); C(waitok(k)); C(!strcmp(p + 100, "reply"));
  char *q = mremap(p, 65536, 131072, MREMAP_MAYMOVE); C(q != MAP_FAILED); C(!strcmp(q + 40000, "via memfd")); q[100000 - 60000] = 'V'; C(!munmap(q + 4096, 4096)); C(q[100] == 'r' && q[40000] == 'V');
}
static void t_kill(void) { volatile int *p = anon(4096); pid_t k = fork(); if (!k) { p[0] = 1; for (;;) p[1]++; } while (!((volatile int *)p)[0]) usleep(1000); kill(k, SIGKILL); int s; waitpid(k, &s, 0); C(WIFSIGNALED(s)); p[2] = 5; C(p[2] == 5); double t0 = now(); for (int i = 0; i < 100000; i++) ((volatile int *)p)[3]++; C(p[3] == 100000); C(now() - t0 < 1000); }
int main(int c, char **v) {
  me = "/proc/self/exe"; if (c > 1 && !strcmp(v[1], "-exit")) return 0; if (c > 1 && !strcmp(v[1], "-peer")) return peer(); only = c > 1 ? v[1] : 0;
#define RUN(f) if (!only || !strcmp(only, #f)) { int b = bad; f(); printf("%s %s\n", bad == b ? "ok  " : "FAIL", #f); fflush(stdout); }
  RUN(t_basic) RUN(t_atomic) RUN(t_mutex) RUN(t_futex) RUN(t_file) RUN(t_durable) RUN(t_syscall) RUN(t_demote) RUN(t_memfd) RUN(t_kill)
  printf("shared: %d checks, %d bad\n", n, bad); return bad != 0;
}
