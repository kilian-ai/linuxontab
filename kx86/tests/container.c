// What containers need from kx86: fxsave, signal waiting, user ids, SysV
// shared memory, timers, positional vector I/O.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
static int ok, bad;
#define T(x) do { if (x) ok++; else { bad++; printf("FAIL line %d: %s (errno %d)\n", __LINE__, #x, errno); } } while (0)
static volatile int got; static void onalrm(int s) { got++; }
static sigset_t st; static volatile int seen;
static void *waiter(void *a) { int s = 0; sigwait(&st, &s); seen = s; return 0; }
static void *blocked(void *a) { sleep(30); return 0; }
int main(void) {
  // fxsave / fxrstor
  static unsigned char a[512] __attribute__((aligned(16))), b[512] __attribute__((aligned(16)));
  long double v = 3.25L; double lo = 1.5, back = 0; long double top = 0;
  __asm__ volatile("fninit; fldt %1; movsd %2, %%xmm5; fxsave %0; fstp %%st(0); pxor %%xmm5, %%xmm5; fxrstor %0; fstpt %3; movsd %%xmm5, %4" : "+m"(a) : "m"(v), "m"(lo), "m"(top), "m"(back) : "xmm5", "memory");
  T(top == v); T(back == lo); T(*(unsigned short *)a == 0x37F); T(a[4] == 0x80); T((a[3] >> 3 & 7) == 7); T(*(unsigned *)(a + 24) == 0x1F80); T(*(unsigned *)(a + 28) == 0xFFFF); T(a[32 + 9] == 0x40 && a[32 + 7] == 0xD0);
  __asm__ volatile("fninit; fxsave %0" : "=m"(b)); T(b[4] == 0);
  // waiting for signals
  siginfo_t si; struct timespec z = {0, 0}, t = {0, 50000000}; sigemptyset(&st); sigaddset(&st, SIGUSR1); sigaddset(&st, SIGTERM);
  pthread_sigmask(SIG_BLOCK, &st, 0); T(sigtimedwait(&st, &si, &z) == -1 && errno == EAGAIN); T(sigtimedwait(&st, &si, &t) == -1 && errno == EAGAIN);
  kill(getpid(), SIGUSR1); sigset_t p; sigpending(&p); T(sigismember(&p, SIGUSR1)); T(sigtimedwait(&st, &si, &t) == SIGUSR1 && si.si_signo == SIGUSR1 && si.si_pid == getpid()); sigpending(&p); T(!sigismember(&p, SIGUSR1));
  for (int r = 0; r < 5; r++) { pthread_t w; seen = 0; pthread_create(&w, 0, waiter, 0); if (r & 1) usleep(30000); pthread_kill(w, SIGTERM); pthread_join(w, 0); T(seen == SIGTERM); seen = 0; pthread_create(&w, 0, waiter, 0); if (r & 1) usleep(30000); kill(getpid(), SIGTERM); pthread_join(w, 0); T(seen == SIGTERM); }
  pid_t c = fork(); if (!c) { usleep(30000); kill(getppid(), SIGUSR1); _exit(0); } T(sigwaitinfo(&st, &si) == SIGUSR1 && si.si_pid == c); waitpid(c, 0, 0);
  // timers
  signal(SIGALRM, onalrm); struct itimerval it = {{0, 0}, {0, 30000}}, o; T(!setitimer(ITIMER_REAL, &it, 0)); T(!getitimer(ITIMER_REAL, &o) && o.it_value.tv_usec > 0 && o.it_value.tv_usec <= 30000); for (int k = 0; k < 20 && !got; k++) usleep(10000); T(got == 1);
  // ids, in a child
  c = fork(); if (!c) { uid_t r, e, s; gid_t g[2] = {5, 6}, h[4]; int f = 0; f |= setgroups(2, g); f |= getgroups(4, h) != 2 || h[1] != 6; f |= setresgid(7, 7, 7); f |= setresuid(8, 8, 8); f |= getresuid(&r, &e, &s) || r != 8 || e != 8 || s != 8; f |= getresgid(&r, &e, &s) || r != 7 || s != 7; f |= setuid(0) != -1; _exit(f ? 1 : 0); }
  int s; waitpid(c, &s, 0); T(WIFEXITED(s) && !WEXITSTATUS(s));
  T(!prctl(PR_SET_PDEATHSIG, SIGHUP)); int ds = 0; T(!prctl(PR_GET_PDEATHSIG, &ds) && ds == SIGHUP); prctl(PR_SET_PDEATHSIG, 0);
  // System V shared memory
  int id = shmget(IPC_PRIVATE, 100000, IPC_CREAT | 0600); T(id >= 0); volatile int *m = shmat(id, 0, 0); T(m != (void *)-1); T(m[0] == 0); m[1] = 7;
  c = fork(); if (!c) { m[2] = m[1] + 1; volatile int *q = shmat(id, 0, 0); q[3] = 9; _exit(0); } waitpid(c, &s, 0); T(m[2] == 8 && m[3] == 9);
  struct shmid_ds d; T(!shmctl(id, IPC_STAT, &d) && d.shm_segsz >= 100000); T(!shmctl(id, IPC_RMID, 0)); T(shmat(id, 0, 0) == (void *)-1); m[4] = 5; T(m[4] == 5); T(!shmdt((void *)m)); T(shmdt((void *)m) == -1 && errno == EINVAL);
  key_t key = 0x1234567; id = shmget(key, 4096, IPC_CREAT | IPC_EXCL | 0600); T(id >= 0); T(shmget(key, 4096, IPC_CREAT | IPC_EXCL | 0600) == -1 && errno == EEXIST); T(shmget(key, 4096, 0) == id); shmctl(id, IPC_RMID, 0); T(shmget(key, 4096, 0) == -1 && errno == ENOENT);
  // files
  char nm[] = "/tmp/ctXXXXXX"; int fd = mkstemp(nm); unlink(nm); struct iovec io[2] = {{"ab", 2}, {"cd", 2}}; char r1[3] = {0}, r2[3] = {0}; struct iovec in[2] = {{r1, 2}, {r2, 2}};
  T(syscall(328, fd, io, 2, 3L, 0L, 0) == 4); T(syscall(327, fd, in, 2, 3L, 0L, 0) == 4 && !memcmp(r1, "ab", 2) && !memcmp(r2, "cd", 2)); T(syscall(327, fd, in, 1, 3L, 0L, 0x1000) == -1 && errno == EOPNOTSUPP);
  T(!posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL)); T(posix_fadvise(999, 0, 0, 0) == EBADF);
  int sh = open("/dev/shm/ct", O_RDWR | O_CREAT, 0600); if (sh >= 0) { unlink("/dev/shm/ct"); T(!posix_fallocate(sh, 0, 12176)); T(lseek(sh, 0, SEEK_END) == 12176); }
  int sp[2]; socketpair(AF_UNIX, SOCK_STREAM, 0, sp); int on = 1; T(!ioctl(sp[0], FIOASYNC, &on)); T(!fcntl(sp[0], F_SETOWN, getpid()));
  { int q = open("/tmp/sfr", O_RDWR | O_CREAT, 0600); write(q, "x", 1); T(syscall(277, q, 0L, 0L, 2) == 0 && syscall(277, q, 0L, 1L, 7) == 0); T(syscall(277, q, 0L, 0L, 64) < 0 && errno == EINVAL); { static char z[8192] __attribute__((aligned(4096))); memset(z, 7, 8192); int o = open("/var/tmp/odir", O_RDWR | O_CREAT | O_DIRECT, 0600); if (o < 0) o = open("/root/odir", O_RDWR | O_CREAT | O_DIRECT, 0600); T(o >= 0 && pwrite(o, z, 8192, 0) == 8192); z[1] = 0; T(pread(o, z, 8192, 0) == 8192 && z[1] == 7); T(fcntl(o, F_SETFL, O_DIRECT) == 0 && pread(o, z, 4096, 4096) == 4096); close(o); } T(syscall(162) == 0 && syscall(306, q) == 0); T(syscall(306, 999) < 0 && errno == EBADF); T(syscall(277, 999, 0L, 0L, 2) < 0 && errno == EBADF); close(q); }
  int dg[2]; socketpair(AF_UNIX, SOCK_DGRAM, 0, dg); char d1[8] = "one", d2[8] = "three"; struct iovec dv[2] = {{d1, 3}, {d2, 5}}; struct mmsghdr mm[2] = {{{0, 0, dv, 1}}, {{0, 0, dv + 1, 1}}};
  T(sendmmsg(dg[0], mm, 2, 0) == 2 && mm[0].msg_len == 3 && mm[1].msg_len == 5); char e1[8] = {0}, e2[8] = {0}; struct iovec ev[2] = {{e1, 8}, {e2, 8}}; struct mmsghdr rm[3] = {{{0, 0, ev, 1}}, {{0, 0, ev + 1, 1}}, {{0, 0, ev, 1}}};
  T(recvmmsg(dg[1], rm, 3, 0, 0) == 2 && rm[1].msg_len == 5 && !strcmp(e1, "one") && !strcmp(e2, "three"));
  fd = open("/proc/self/cgroup", O_RDONLY); T(fd >= 0 && read(fd, b, 9) > 3);
  // ends with a thread still asleep, as servers do
  pthread_t w; pthread_create(&w, 0, blocked, 0); printf("container: %d ok, %d failed\n", ok, bad); fflush(stdout); exit(!!bad);
}
