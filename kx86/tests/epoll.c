/* epoll, eventfd, timerfd, signalfd, signal masks in waits, and what libuv does with them. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/select.h>
#include <sys/sendfile.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
static int n, bad;
#define C(x) do { n++; if (!(x)) { bad++; printf("BAD line %d: %s (errno %d)\n", __LINE__, #x, errno); fflush(stdout); } } while (0)
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static volatile int hit; static void on(int s) { hit++; }
static void *later(void *p) { usleep(40000); uint64_t v = 3; write((int)(long)p, &v, 8); return 0; }
static void *killer(void *p) { usleep(40000); pthread_kill(*(pthread_t *)p, SIGUSR1); return 0; }
int main(void) {
  struct epoll_event ev = {0}, out[8]; int e = epoll_create1(EPOLL_CLOEXEC), p[2]; C(e >= 0); C(sizeof ev == 12); C(!pipe(p));
  ev.events = EPOLLIN; ev.data.u64 = 0x1122334455667788; C(!epoll_ctl(e, EPOLL_CTL_ADD, p[0], &ev)); C(epoll_ctl(e, EPOLL_CTL_ADD, p[0], &ev) < 0 && errno == EEXIST); C(epoll_wait(e, out, 8, 0) == 0);
  double t = now(); C(epoll_wait(e, out, 8, 30) == 0); C(now() - t > 25); write(p[1], "abc", 3); C(epoll_wait(e, out, 8, -1) == 1); C(out[0].events == EPOLLIN && out[0].data.u64 == 0x1122334455667788);
  C(epoll_wait(e, out, 8, 0) == 1); ev.events = EPOLLIN | EPOLLET; ev.data.u64 = 42; C(!epoll_ctl(e, EPOLL_CTL_MOD, p[0], &ev)); C(epoll_wait(e, out, 8, 0) == 1 && out[0].data.u64 == 42); C(epoll_wait(e, out, 8, 0) == 0); write(p[1], "d", 1); C(epoll_wait(e, out, 8, 0) == 1);
  int f = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC); uint64_t v; C(f >= 0); C(read(f, &v, 8) < 0 && errno == EAGAIN); ev.events = EPOLLIN; ev.data.fd = f; C(!epoll_ctl(e, EPOLL_CTL_ADD, f, &ev)); pthread_t th; pthread_create(&th, 0, later, (void *)(long)f); t = now(); C(epoll_wait(e, out, 8, 5000) == 1 && out[0].data.fd == f); C(now() - t < 2000); C(read(f, &v, 8) == 8 && v == 3); pthread_join(th, 0);
  int sv[2]; C(!socketpair(AF_UNIX, SOCK_STREAM, 0, sv)); ev.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP; ev.data.fd = sv[0]; C(!epoll_ctl(e, EPOLL_CTL_ADD, sv[0], &ev)); C(epoll_wait(e, out, 8, 0) == 1 && out[0].events == EPOLLOUT); close(sv[1]); C(epoll_wait(e, out, 8, 0) == 1 && (out[0].events & (EPOLLRDHUP | EPOLLHUP)) == (EPOLLRDHUP | EPOLLHUP)); close(sv[0]); C(epoll_wait(e, out, 8, 0) == 0);
  int tf = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK); struct itimerspec it = {{0, 20000000}, {0, 20000000}}, cur; C(!timerfd_settime(tf, 0, &it, 0)); ev.events = EPOLLIN; ev.data.fd = tf; C(!epoll_ctl(e, EPOLL_CTL_ADD, tf, &ev)); t = now(); C(epoll_wait(e, out, 8, 5000) == 1 && out[0].data.fd == tf); C(now() - t > 10); usleep(50000); C(read(tf, &v, 8) == 8 && v >= 2); C(!timerfd_gettime(tf, &cur) && cur.it_interval.tv_nsec == 20000000); C(!epoll_ctl(e, EPOLL_CTL_DEL, tf, 0)); close(tf);
  sigset_t m, o, z; sigemptyset(&z); sigemptyset(&m); sigaddset(&m, SIGUSR2); sigprocmask(SIG_BLOCK, &m, &o); int sf = signalfd(-1, &m, SFD_NONBLOCK); struct signalfd_siginfo si; C(sf >= 0); C(read(sf, &si, sizeof si) < 0); kill(getpid(), SIGUSR2); C(read(sf, &si, sizeof si) == sizeof si && si.ssi_signo == SIGUSR2 && si.ssi_pid == getpid()); close(sf);
  /* a blocked signal is delivered only inside a wait that unblocks it */
  signal(SIGUSR1, on); sigemptyset(&m); sigaddset(&m, SIGUSR1); sigprocmask(SIG_BLOCK, &m, 0); pthread_t self = pthread_self(); struct timespec ts = {5, 0}; struct pollfd pf = {f, POLLIN};
  for (int k = 0; k < 4; k++) { hit = 0; raise(SIGUSR1); C(hit == 0); int r = k == 0 ? epoll_pwait(e, out, 8, 5000, &z) : k == 1 ? ppoll(&pf, 1, &ts, &z) : k == 2 ? pselect(0, 0, 0, 0, &ts, &z) : sigsuspend(&z); C(r < 0 && errno == EINTR); C(hit == 1); sigprocmask(SIG_BLOCK, 0, &o); C(sigismember(&o, SIGUSR1)); }
  hit = 0; pthread_create(&th, 0, killer, &self); C(epoll_pwait(e, out, 8, 5000, &z) < 0 && errno == EINTR && hit == 1); pthread_join(th, 0); C(epoll_pwait(e, out, 8, 10, &z) == 0); C(ppoll(&pf, 1, &(struct timespec){0, 1000000}, &z) == 0);
  C(syscall(441, e, out, 8, &(struct timespec){0, 1000000}, 0, 8) == 0);
  int a = open("/tmp/sfa", O_RDWR | O_CREAT | O_TRUNC, 0600); write(a, "0123456789", 10); off_t off = 4; char b[16]; pipe(p); C(sendfile(p[1], a, &off, 6) == 6 && off == 10); C(read(p[0], b, 16) == 6 && !memcmp(b, "456789", 6));
  char sx[256]; C(!syscall(332, AT_FDCWD, "/tmp/sfa", 0, 0x7ff, sx)); C(*(uint64_t *)(sx + 40) == 10); C(!syscall(436, a, a, 0)); C(fcntl(a, F_GETFD) < 0);
  printf("epoll: %d checks, %d bad\n", n, bad); return bad != 0;
}
