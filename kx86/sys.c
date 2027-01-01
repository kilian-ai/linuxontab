// Linux x86-64 syscall ABI on top of the wasm kernel's own syscalls (SDM/psABI:
// nr in rax; rdi rsi rdx r10 r8 r9; rcx and r11 clobbered), plus signals.
#define _GNU_SOURCE
#include "kx.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/uio.h>
#include <sys/epoll.h>
#include <sys/fsuid.h>
#include <grp.h>
#include <sys/time.h>
#include <sys/eventfd.h>
#include <sys/sendfile.h>
#include <sys/timerfd.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
extern char **environ;

u64 brk_start, brk_cur, brk_end;
struct ksa { u64 handler, flags, restorer, mask; };
static struct ksa sas[65];
// Per-thread signal state lives in the cpu.
#define sigmask (c->sigmask)
#define alt_sp (c->alt_sp)
#define alt_size (c->alt_size)
#define alt_flags (c->alt_flags)
#define sig_pending (c->sig_pending)
#define suspended (c->suspended)
#define suspend_mask (c->suspend_mask)
#define pend (THR(c)->pend)
#define LOCKED(x) ({ mem_lock(); i64 r_ = (x); mem_unlock(); r_; })

// Runs on the thread the kernel picked, always at a host syscall. wasm32 siginfo: signo, errno, code, pid, uid, value.
static void on_host_sig(int n, int *si, void *uc) { cpu *c = &self->c; struct pnd *q = &pend[n]; if (si) q->code = si[2], q->a = si[3], q->b = si[4], q->v = si[5]; q->on = 1; sig_pending = 1; }
// Raw calls: guest C libraries use signals 32-34, which the host's musl reserves.
static int host_action(int n, u64 handler, u32 fl) {
  u32 h[4] = {handler == 0 ? 0 : handler == 1 ? 1 : (u32)(uintptr_t)on_host_sig, fl | (handler > 1 ? 4 : 0), ~0u, ~0u}; return syscall(SYS_rt_sigaction, n, h, 0, 8);
}

#define E(x) ({ long r_ = (x); r_ < 0 ? (i64)-errno : (i64)r_; })
#define PTR(a, n, w) ({ u8 *p_ = memk(c, a, (n) ? (n) : 1, w); if (!p_) { c->sig = 0; return -EFAULT; } p_; })
#define BUF(a, n, w) ((n) ? PTR(a, n, w) : gbase)
static const char *str(cpu *c, u64 a) {
  if (a >> 32 || sh_is(a)) { for (u32 n = 4096 - (a & 4095), e = n + 4096; n <= e; n += 4096) { char *q = (char *)memk(c, a, n, 0); if (!q) { c->sig = 0; return 0; } if (memchr(q, 0, n)) return q; } return 0; }   // the next page only if the string gets there
  for (u64 p = a;; p++) { u8 *q = mem(c, p, 1, 0); if (!q) { c->sig = 0; return 0; } if (!*q) return (char *)gbase + a; if (p - a > 4095) return 0; }
}
// Existing absolute paths under KX86_ROOT hide the guest system's own.
static const char *root; static char *rootbuf(cpu *c) { thr *t = THR(c); return t->path[t->pathn ^= 1]; }
static const char *redir(cpu *c, const char *p) {
  if (!root || *p != '/' || !strncmp(p, root, strlen(root)) || !strncmp(p, "/proc/", 6) || !strncmp(p, "/dev/", 5) || !strcmp(p, "/") || !strcmp(p, "/tmp")) return p;
  char *b = rootbuf(c); snprintf(b, 4400, "%s%s", root, p); struct stat s; return lstat(b, &s) < 0 ? p : b;
}
#define STR(a) ({ const char *s_ = str(c, a); if (!s_) return -EFAULT; redir(c, s_); })
#define RAW(a) ({ const char *s_ = str(c, a); if (!s_) return -EFAULT; s_; })

static void put_stat(u8 *p, const struct stat *s) {
  u64 v[18] = {s->st_dev, s->st_ino, s->st_nlink, (u32)s->st_mode | (u64)s->st_uid << 32, s->st_gid, s->st_rdev, s->st_size, s->st_blksize, s->st_blocks,
               s->st_atim.tv_sec, s->st_atim.tv_nsec, s->st_mtim.tv_sec, s->st_mtim.tv_nsec, s->st_ctim.tv_sec, s->st_ctim.tv_nsec};
  memcpy(p, v, 144);
}
static i64 do_stat(cpu *c, int dir, const char *path, u64 out, int fl) {
  struct stat s; if (fstatat(dir, path, &s, fl) < 0) return -errno; put_stat(PTR(out, 144, 1), &s); return 0;
}
static i64 iov(cpu *c, int fd, u64 a, int n, int w, off_t at) {   // at < 0: use the file position
  if (n < 0 || n > 1024) return -EINVAL; if (!n) return 0;
  struct iovec v[n]; u8 *p = PTR(a, n * 16, 0);
  for (int k = 0; k < n; k++) { u64 q[2]; memcpy(q, p + 16 * k, 16); if (q[1] > 0x7fffffff) return -EINVAL; v[k].iov_base = BUF(q[0], q[1], !w); v[k].iov_len = q[1]; }
  return E(at < 0 ? w ? writev(fd, v, n) : readv(fd, v, n) : w ? pwritev(fd, v, n, at) : preadv(fd, v, n, at));
}
static int ts_in(cpu *c, u64 a, struct timespec *t) { i64 v[2]; u8 *p = memk(c, a, 16, 0); if (!p) { c->sig = 0; return -EFAULT; } memcpy(v, p, 16); t->tv_sec = v[0]; t->tv_nsec = v[1]; return 0; }
static int ownfd(int fd) { return sh_ownfd(fd) || cache_ownfd(fd); }   // ours, not the guest's
static int put2(cpu *c, u64 a, i64 x, i64 y) { i64 v[2] = {x, y}; u8 *p = memk(c, a, 16, 1); if (!p) { c->sig = 0; return -EFAULT; } memcpy(p, v, 16); return 0; }
static void put_ru(u8 *p, const struct rusage *r) { i64 v[18] = {r->ru_utime.tv_sec, r->ru_utime.tv_usec, r->ru_stime.tv_sec, r->ru_stime.tv_usec, r->ru_maxrss}; memcpy(p, v, 144); }

static i64 do_mmap(cpu *c, u64 a, u64 len, int prot, int fl, int fd, i64 off) {
  int fixed = !!(fl & (0x10 | 0x100000));
  if (off & 4095) return -EINVAL;
  if (!(fl & 0x20)) { struct stat s; if (fstat(fd, &s) < 0) return -errno; if (!S_ISREG(s.st_mode)) return -ENODEV; }
  i64 r = mem_map(a, len, prot, fixed); if (r < 0 || (fl & 0x20)) return r;
  for (u64 k = 0; k < len;) { u32 f = r >> 32 ? hi_force(r + k) : r + k; u64 m = r >> 32 ? 65536 - ((r + k) & 65535) : len; if (m > len - k) m = len - k; ssize_t n = f ? pread(fd, gbase + f, m, off + k) : (errno = ENOMEM, -1); if (n < 0) { int e = errno; mem_unmap(r, len); return -e; } if (!n) break; k += n; }
  if (prot & 4) cache_filecode(r, len); return r;
}
// O_DIRECT asks to bypass the page cache. Without an MMU the kernel cannot pin
// user pages, so such reads and writes fail with EFAULT. Use the cache instead;
// fsync and O_SYNC work as before, and F_GETFL does not show the flag.
static int buffered(int fl) { if (fl & O_DIRECT) klog("O_DIRECT ignored\n"); return fl & ~O_DIRECT; }
static i64 do_open(int dir, const char *s, int fl, int mode) {
  fl = buffered(fl); if (strstr(s, "/dev/shm/")) sh_files = 1;
  int fd = openat(dir, s, fl, mode); if (fd >= 0) return fd; int e = errno; if (e != ENOENT || strncmp(s, "/proc/", 6) || (fl & 3)) return -e;
  // this kernel has no cgroups, but start scripts read the file to see where they are
  const char *t = strchr(s + 6, '/'); if (!t || strcmp(t, "/cgroup")) return -e; char nm[64]; for (int k = 0; k < 2 && fd < 0; k++) { snprintf(nm, 64, "%s/.kx-cgroup-%d", k ? "/tmp" : "/dev/shm", (int)syscall(SYS_gettid)); fd = open(nm, O_RDWR | O_CREAT | O_EXCL | (fl & O_CLOEXEC), 0600); } if (fd < 0) return -e;
  unlink(nm); write(fd, "0::/\n", 5); lseek(fd, 0, 0); return fd;
}
// System V shared memory on top of shared file mappings (the kernel has none).
// A segment is a file named after its id; who is attached is not counted.
static i64 sysv_shm(cpu *c, u32 nr, u64 a, u64 b, u64 d) {
  static struct { u64 at, len; } seg[32]; static u32 seq; char nm[2][64]; int fd = -1, k;
#define NAMES(id) for (k = 0; k < 2; k++) snprintf(nm[k], 64, "%s/.kx-sysv-%x", k ? "/tmp" : "/dev/shm", (u32)(id))
  if (nr == 67) { for (k = 0; k < 32; k++) if (seg[k].len && seg[k].at == a) { u64 n = seg[k].len; seg[k].len = 0; sh_unmap(a, n); mem_lock(); mem_unmap(a, n); mem_unlock(); return 0; } return -EINVAL; }
  if (nr == 29) {
    u32 key = a, id = key ? key & 0x7fffffff : (0x40000000 | (getpid() & 0xffff) << 12 | (__atomic_add_fetch(&seq, 1, 5) & 0xfff)); NAMES(id); struct stat s;
    if (key) { for (k = 0; k < 2 && fd < 0; k++) fd = open(nm[k], O_RDWR | O_CLOEXEC); if (fd >= 0) { fstat(fd, &s); close(fd); if ((d & 03000) == 03000) return -EEXIST; return b > (u64)s.st_size ? -EINVAL : id; } if (errno == EACCES) return -EACCES; if (!(d & 01000)) return -ENOENT; }
    if (!b || b >> 31) return -EINVAL;
    for (k = 0; k < 2 && fd < 0; k++) fd = open(nm[k], O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, d & 0777); if (fd < 0) return -errno;
    int e = ftruncate(fd, (b + 4095) & ~4095ull) < 0 ? errno : 0; close(fd); if (e) { unlink(nm[k - 1]); return -e; } return id; }
  NAMES(a);
  if (nr == 30) {
    if (b & 4095 && !(d & 020000)) return -EINVAL; if (b) b &= ~4095ull; int ro = !!(d & 010000); struct stat s; for (k = 0; k < 32 && seg[k].len; k++); if (k == 32) return -EMFILE; int slot = k;
    for (k = 0; k < 2 && fd < 0; k++) fd = open(nm[k], (ro ? O_RDONLY : O_RDWR) | O_CLOEXEC); if (fd < 0) return errno == ENOENT ? -EINVAL : -errno; fstat(fd, &s);
    i64 r = b && !(d & 040000) && mem_any(b, s.st_size) ? -EINVAL : sh_mmap(c, b, s.st_size, ro ? 1 : 3, b ? 0x11 : 1, fd, 0); close(fd); if (r >= 0 || r < -4095) seg[slot].at = r, seg[slot].len = s.st_size; return r; }
  struct stat s; for (k = 0; k < 2; k++) if (!stat(nm[k], &s)) break; if (k == 2) return -EINVAL;
  if (!(b & 0xff)) return unlink(nm[k]) < 0 ? -errno : 0;   // gone at once; what is mapped stays
  if ((b & 0xff) == 1) return 0; if ((b & 0xff) != 2) return -EINVAL;
  u8 *p = PTR(d, 112, 1); memset(p, 0, 112); u32 v[6] = {(u32)a, s.st_uid, s.st_gid, s.st_uid, s.st_gid, s.st_mode & 0777}; memcpy(p, v, 24); u64 z = s.st_size; memcpy(p + 48, &z, 8); i64 t = s.st_ctime; memcpy(p + 72, &t, 8); return 0;
#undef NAMES
}
static i64 do_mremap(cpu *c, u64 a, u64 old, u64 len, int fl, u64 to) {   // by copying; there is no page table to edit
  old = (old + 4095) & ~4095ull; len = (len + 4095) & ~4095ull;
  if (a & 4095 || !len || !old || fl & ~3 || (fl & 2 && (!(fl & 1) || to & 4095 || (to < a + old && a < to + len)))) return -EINVAL;
  if (!mem_mapped(a, old)) return -EFAULT;
  if (!(fl & 2) && len <= old) { if (len < old) mem_unmap(a + len, old - len); return a; }
  int prot = (a >> 32 ? hi_perm(a) : pp[a >> 12]) & 7; i64 r;
  if (a >> 32 || (fl & 2 && to >> 32) || len >> 30) {
    if (!(fl & 1)) return -ENOMEM; r = mem_map(fl & 2 ? to : 0, len, prot, !!(fl & 2)); if (r < 0) return r;
    for (u64 k = 0; k < old && k < len; k += 4096) { u32 s = flat_l(a + k), d; if (s && (d = r >> 32 ? hi_force(r + k) : r + k)) memcpy(gbase + d, gbase + s, 4096); } mem_unmap(a, old); return r; }
  if (!(fl & 2)) { r = mem_map(a + old, len - old, prot, 0); if (r == (i64)(a + old)) return a; if (r >= 0) mem_unmap(r, len - old); if (!(fl & 1)) return -ENOMEM; }
  r = mem_map(fl & 2 ? to : 0, len, prot, !!(fl & 2)); if (r < 0) return r;
  memcpy(gbase + r, gbase + a, old < len ? old : len); mem_unmap(a, old); return r;
}
static u64 do_brk(u64 a) {
  if (a < brk_start || a > brk_end) return brk_cur;
  u64 o = (brk_cur + 4095) & -4096ull, n = (a + 4095) & -4096ull;
  if (n > o) { if (mem_map(o, n - o, 3, 1) < 0) return brk_cur; } else if (n < o) mem_unmap(n, o - n);
  return brk_cur = a;
}
static int is_x86_elf(const char *path) {
  u8 h[20]; int fd = open(path, O_RDONLY | O_CLOEXEC), ok = 0; if (fd < 0) return 0;
  if (read(fd, h, 20) == 20) ok = !memcmp(h, "\177ELF\2\1", 6) && h[18] == 62; close(fd); return ok;
}
static int deliverable(cpu *c, u64 m) { for (int s = 1; s <= 64; s++) if (pend[s].on && !(m >> (s - 1) & 1)) return 1; return 0; }
static u64 hmask(u64 m) { return m & ~(1ull << (KX_SIG - 1)); }
#define MASKED(at, call) ({ u64 m_ = 0, *mp = 0; if (at) { memcpy(&m_, PTR(at, 8, 0), 8); mp = &m_; } u64 h_ = hmask(m_); u64 *hp = mp ? &h_ : 0; (void)hp; i64 q_ = E(call); \
  if (mp && q_ == -EINTR && deliverable(c, m_)) { suspend_mask = sigmask; suspended = 1; sigmask = m_; sig_pending = 1; } q_; })
static i64 do_select(cpu *c, int n, u64 r, u64 w, u64 x, u64 to, u64 sm, int ns) {
  if (n < 0 || n > FD_SETSIZE) return -EINVAL; u32 bytes = (n + 63) / 64 * 8; fd_set f[3]; u64 at[3] = {r, w, x}; struct timespec t;
  u64 ma = 0; if (sm) memcpy(&ma, PTR(sm, 16, 0), 8);
  for (int k = 0; k < 3; k++) { FD_ZERO(&f[k]); if (at[k] && n) memcpy(&f[k], PTR(at[k], bytes, 1), bytes); }
  if (to) { int e = ts_in(c, to, &t); if (e) return e; if (!ns) { if (t.tv_sec < 0 || t.tv_nsec < 0) return -EINVAL; t.tv_sec += t.tv_nsec / 1000000; t.tv_nsec = t.tv_nsec % 1000000 * 1000; } }
  struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
  i64 tv[2] = {t.tv_sec, t.tv_nsec}; u32 sp[2]; i64 q = MASKED(ma, syscall(SYS_pselect6_time64, n, r ? &f[0] : 0, w ? &f[1] : 0, x ? &f[2] : 0, to ? tv : 0, (sp[0] = (u32)(uintptr_t)hp, sp[1] = 8, sp)));
  if (to) {   // Linux writes back the time left
    clock_gettime(CLOCK_MONOTONIC, &t1); i64 left = (t.tv_sec - t1.tv_sec + t0.tv_sec) * 1000000000ll + t.tv_nsec - t1.tv_nsec + t0.tv_nsec; if (left < 0) left = 0;
    i64 v[2] = {left / 1000000000, left % 1000000000 / (ns ? 1 : 1000)}; memcpy(PTR(to, 16, 1), v, 16);
  }
  if (q < 0) return q; for (int k = 0; k < 3; k++) if (at[k] && n) memcpy(PTR(at[k], bytes, 1), &f[k], bytes); return q;
}
// cmsghdr: {u64 len; int level, type} aligned to 8 on x86-64, {u32 len; int level, type} aligned to 4 here; the payloads agree.
static i64 msg(cpu *c, int fd, u64 a, int fl, int send) {
  struct { u64 name; u32 nlen, p0; u64 iov, iovlen, ctl, ctllen; u32 flags, p1; } g; memcpy(&g, PTR(a, 56, !send), 56);
  if (g.iovlen > 1024) return -EMSGSIZE; if (g.nlen > 128) g.nlen = 128; if (g.ctllen > 4096) { if (send) return -ENOBUFS; g.ctllen = 4096; }
  struct iovec v[g.iovlen + 1]; u8 *p = BUF(g.iov, g.iovlen * 16, 0), *gc = BUF(g.ctl, g.ctllen, !send); u32 ctl[1028], hn = 0;
  for (u32 k = 0; k < g.iovlen; k++) { u64 q[2]; memcpy(q, p + 16 * k, 16); if (q[1] > 0x7fffffff) return -EINVAL; v[k].iov_base = BUF(q[0], q[1], !send); v[k].iov_len = q[1]; }
  struct msghdr h = {.msg_iov = v, .msg_iovlen = g.iovlen}; if (g.name) h.msg_name = BUF(g.name, g.nlen, !send), h.msg_namelen = g.nlen;
  if (send) for (u64 k = 0; k + 16 <= g.ctllen;) { u64 n; memcpy(&n, gc + k, 8); if (n < 16 || k + n > g.ctllen) return -EINVAL; ctl[hn / 4] = n - 4; memcpy((u8 *)ctl + hn + 4, gc + k + 8, n - 8); hn += (n - 4 + 3) & -4u; k += (n + 7) & -8ull; }
  if (send ? hn : g.ctllen) h.msg_control = ctl, h.msg_controllen = send ? hn : g.ctllen;
  i64 r = send ? sendmsg(fd, &h, fl) : recvmsg(fd, &h, fl); if (r < 0) return -errno;
  if (!send) {
    u64 o = 0; g.flags = h.msg_flags & ~0x40000000;
    for (u32 k = 0; k + 12 <= h.msg_controllen;) {
      u32 n = ctl[k / 4]; u64 x = (u64)n + 4; if (n < 12 || k + n > h.msg_controllen) break; if (o + x > g.ctllen) { g.flags |= MSG_CTRUNC; if (ctl[k / 4 + 1] == SOL_SOCKET && ctl[k / 4 + 2] == SCM_RIGHTS) for (u32 j = k + 12; j + 4 <= k + n; j += 4) close(ctl[j / 4]); }
      else { memcpy(gc + o, &x, 8); memcpy(gc + o + 8, (u8 *)ctl + k + 4, n - 4); o += (x + 7) & -8ull; if (o > g.ctllen) o = g.ctllen; } k += (n + 3) & -4u; }
    g.nlen = h.msg_namelen; g.ctllen = o; memcpy(PTR(a, 56, 1), &g, 56); } return r;
}
static i64 do_socket(cpu *c, int nr, u64 a, u64 b, u64 d, u64 r10, u64 r8, u64 r9) {
  int fd = a; socklen_t l = 0; struct sockaddr_storage ss; i64 r;
  switch (nr) {
    case 41: return E(socket(a, b, d));
    case 42: case 49: if (d > sizeof ss) return -EINVAL; return E(nr == 42 ? connect(fd, (void *)BUF(b, d, 0), d) : bind(fd, (void *)BUF(b, d, 0), d));
    case 44: if (r9 > sizeof ss) return -EINVAL; return E(sendto(fd, BUF(b, d, 0), d, r10, r8 ? (void *)BUF(r8, r9, 0) : 0, r8 ? r9 : 0));
    case 46: return msg(c, fd, b, d, 1); case 47: return msg(c, fd, b, d, 0);
    case 48: return E(shutdown(fd, b)); case 50: return E(listen(fd, b));
    case 53: { int v[2]; u8 *p = PTR(r10, 8, 1); if (socketpair(a, b, d, v) < 0) return -errno; memcpy(p, v, 8); return 0; }
    case 54: if ((int)r8 < 0 || r8 > 65536) return -EINVAL; if (b == 1) d = d == 20 ? SO_RCVTIMEO : d == 21 ? SO_SNDTIMEO : d; return E(setsockopt(fd, b, d, BUF(r10, r8, 0), r8));
    case 55: { memcpy(&l, PTR(r8, 4, 1), 4); if ((int)l < 0) return -EINVAL; if (l > 65536) l = 65536; if (b == 1) d = d == 20 ? SO_RCVTIMEO : d == 21 ? SO_SNDTIMEO : d;
      if (getsockopt(fd, b, d, BUF(r10, l, 1), &l) < 0) return -errno; memcpy(PTR(r8, 4, 1), &l, 4); return 0; }
    case 43: case 288: case 45: case 51: case 52: {   // these return an address
      u64 ap = nr == 45 ? r8 : b, lp = nr == 45 ? r9 : d; u32 cap = 0; if (ap) { memcpy(&cap, PTR(lp, 4, 1), 4); if ((int)cap < 0) return -EINVAL; } l = sizeof ss; void *sa = ap ? &ss : 0; socklen_t *sl = ap ? &l : 0;
      r = nr == 45 ? recvfrom(fd, BUF(b, d, 1), d, r10, sa, sl) : nr == 51 ? getsockname(fd, (void *)&ss, &l) : nr == 52 ? getpeername(fd, (void *)&ss, &l) : accept4(fd, sa, sl, nr == 288 ? r10 : 0);
      if (r < 0) return -errno; if (ap) { u32 m = l < cap ? l : cap; if (m) memcpy(PTR(ap, m, 1), &ss, m); memcpy(PTR(lp, 4, 1), &l, 4); } return r; }
  }
  return -ENOSYS;
}
static i64 do_exec(cpu *c, u64 path, u64 av, u64 ev) {
  const char *f = STR(path); if (!strcmp(f, "/proc/self/exe")) f = guest_exe;
  char *a[1028], *e[1028]; int n = 3, m = 0; u64 v;
  for (; n < 1026; av += 8) { memcpy(&v, PTR(av, 8, 0), 8); if (!v) break; a[n++] = (char *)RAW(v); } a[n] = 0;
  for (; ev && m < 1026; ev += 8) { memcpy(&v, PTR(ev, 8, 0), 8); if (!v) break; e[m++] = (char *)RAW(v); } e[m] = 0;
  if (access(f, X_OK) < 0) return -errno;
  cache_exit(); if (is_x86_elf(f)) { a[0] = "kx86"; a[1] = "-0"; a[2] = (char *)f; if (n == 3) a[n++] = (char *)f, a[n] = 0; sh_leave(); execve("/proc/self/exe", a, e); }
  else sh_leave(), execve(f, a + 3, e);
  m = errno; sh_rejoin(); return -m;
}
struct pfd32 { int fd; short ev, rev; };
static i64 do_clock(cpu *c, int id, u64 out, int res) { struct timespec t; if ((res ? clock_getres(id, &t) : clock_gettime(id, &t)) < 0) return -errno; return out ? put2(c, out, t.tv_sec, t.tv_nsec) : 0; }

static i64 call(cpu *c, u32 nr, u64 a, u64 b, u64 d, u64 r10, u64 r8, u64 r9) {
  char cwd[4096];
  switch (nr) {
    case 0: return E(read(a, BUF(b, d, 1), d));
    case 1: return E(write(a, BUF(b, d, 0), d));
    case 2: return do_open(AT_FDCWD, STR(a), b, d);
    case 3: if (ownfd(a)) return -EBADF; sh_file(a, 0, 0, 0); return E(close(a));
    case 436: { if (a > b) return -EINVAL; u32 top = b > 4095 ? 4095 : b; for (u32 k = a; k <= top; k++) if (!ownfd(k)) { if (d & 4) fcntl(k, F_SETFD, FD_CLOEXEC); else close(k); } return 0; }
    case 4: return do_stat(c, AT_FDCWD, STR(a), b, 0);
    case 5: { struct stat s; if (fstat(a, &s) < 0) return -errno; put_stat(PTR(b, 144, 1), &s); return 0; }
    case 6: return do_stat(c, AT_FDCWD, STR(a), b, AT_SYMLINK_NOFOLLOW);
    case 7: if (b > 4096) return -EINVAL; return E(poll((void *)BUF(a, b * 8, 1), b, (int)d));
    case 8: { off_t o = lseek(a, b, d); return o < 0 ? -errno : o; }
    case 9:
      // MAP_SHARED_VALIDATE promises an error for flags that cannot be honoured. Databases ask for
      // MAP_SYNC this way: "yes" means persistent memory, and they stop calling fsync.
      if ((r10 & 15) == 3) { if (r10 & 0x20) return -EINVAL; if (r10 & ~0x7c07f973ull) { klog("mmap flags %llx refused\n", r10); return -EOPNOTSUPP; } r10 &= ~2ull; } if (r9 & 4095) return -EINVAL;
      if (r10 & 0x100000) { if (mem_any(a, b)) return -EEXIST; r10 &= ~0x100000ull; r10 |= 0x10; }
      if ((r10 & 3) == 1) return sh_mmap(c, a, b, d, r10, (int)r8, r9); if (!(r10 & 3)) return -EINVAL; if ((r10 & 0x10) && !(a & 4095)) sh_unmap(a, b);
      if (!(r10 & 0x20)) sh_file(r8, 0, 0, 0); return LOCKED(do_mmap(c, a, b, d, r10, (int)r8, r9));
    case 10: if ((d & 2) && !sh_canwrite(a, b)) return -EACCES; return LOCKED(mem_protect(a, b, d));
    case 11: if (!(a & 4095)) sh_unmap(a, b); return LOCKED(mem_unmap(a, b));
    case 12: return LOCKED(do_brk(a));
    case 13: {
      if (a < 1 || a > 64 || r10 != 8 || ((a == SIGKILL || a == SIGSTOP) && b)) return -EINVAL; struct ksa old = sas[a];
      if (b) { memcpy(&sas[a], PTR(b, 32, 0), 32);
        if (a != KX_SIG && a != SIGSEGV && a != SIGILL && a != SIGFPE && a != SIGBUS && a != SIGTRAP) {
          if (host_action(a, sas[a].handler, sas[a].flags & 3) < 0) { int e = errno; sas[a] = old; return -e; } } }
      if (d) memcpy(PTR(d, 32, 1), &old, 32); return 0; }
    case 14: {
      if (r10 != 8) return -EINVAL; u64 old = sigmask, v;
      if (b) { memcpy(&v, PTR(b, 8, 0), 8); if (a == 0) sigmask |= v; else if (a == 1) sigmask &= ~v; else if (a == 2) sigmask = v; else return -EINVAL; sigmask &= ~(1ull << (SIGKILL - 1) | 1ull << (SIGSTOP - 1)); host_mask(c); sig_pending = 1; }
      if (d) memcpy(PTR(d, 8, 1), &old, 8); return 0; }
    case 16: { static const struct { u32 nr; u16 n; u8 w; } t[] = {{TCGETS, 36, 1}, {0x802C542A, 44, 1}, {0x402C542B, 44, 0}, {0x402C542C, 44, 0}, {0x402C542D, 44, 0} /* TCGETS2 and friends */, {TCSETS, 36, 0}, {TCSETSW, 36, 0}, {TCSETSF, 36, 0}, {TIOCGWINSZ, 8, 1}, {TIOCSWINSZ, 8, 0}, {FIONREAD, 4, 1}, {FIONBIO, 4, 0}, {FIOASYNC, 4, 0}, {TIOCGPGRP, 4, 1}, {TIOCSPGRP, 4, 0}, {TIOCGSID, 4, 1}};
      for (u32 k = 0; k < sizeof t / sizeof *t; k++) if (t[k].nr == b) return E(ioctl(a, (int)b, PTR(d, t[k].n, t[k].w)));
      if (b == TIOCSCTTY || b == TIOCNOTTY || b == FIOCLEX || b == FIONCLEX) return E(ioctl(a, (int)b, (int)d));
      klog("ioctl 0x%x not translated\n", (u32)b); return -ENOTTY; }
    case 17: return E(pread(a, BUF(b, d, 1), d, r10));
    case 18: return E(pwrite(a, BUF(b, d, 0), d, r10));
    case 19: return iov(c, a, b, d, 0, -1);
    case 20: return iov(c, a, b, d, 1, -1);
    case 21: return E(access(STR(a), b));
    case 22: case 293: { int fd[2]; u8 *p = PTR(a, 8, 1); if (pipe2(fd, nr == 22 ? 0 : b) < 0) return -errno; memcpy(p, fd, 8); return 0; }
    case 24: sched_yield(); return 0;
    case 25: if (sh_is(a) && !(a & 4095)) return sh_mremap(c, a, b, d, r10); return LOCKED(do_mremap(c, a, b, d, r10, r8));
    case 327: case 328: if ((i64)r10 < -1) return -EINVAL; if (r9 & ~0xfull) return -EOPNOTSUPP; { i64 q = iov(c, a, b, d, nr == 328, r10); if (q >= 0 && nr == 328 && r9 & 6) fdatasync(a); return q; }   // RWF_APPEND is refused
    case 295: case 296: if ((i64)r10 < 0) return -EINVAL; return iov(c, a, b, d, nr == 296, r10);
    case 23: case 270: return do_select(c, a, b, d, r10, r8, nr == 270 ? r9 : 0, nr == 270);
    case 271: { struct timespec t; if (d) { int e = ts_in(c, d, &t); if (e) return e; } if (b > 4096) return -EINVAL; i64 tv[2]; if (d) tv[0] = t.tv_sec, tv[1] = t.tv_nsec; void *q = BUF(a, b * 8, 1); return MASKED(r10, syscall(SYS_ppoll_time64, q, (long)b, d ? tv : 0, hp, 8)); }
    // epoll_event is packed (12 bytes) on x86-64, 16 bytes here
    case 213: if ((int)a <= 0) return -EINVAL; return E(epoll_create1(0)); case 291: return E(epoll_create1(a));
    case 233: { struct epoll_event ev = {0}; if (r10) { u8 *p = PTR(r10, 12, 0); memcpy(&ev.events, p, 4); memcpy(&ev.data, p + 4, 8); } return E(epoll_ctl(a, b, d, r10 ? &ev : 0)); }
    case 232: case 281: case 441: {
      i64 n = (int)d; if (n <= 0 || n > 0x0aaaaaaa) return -EINVAL; if (n > 1024) n = 1024; u8 *p = PTR(b, n * 12, 1); struct epoll_event ev[n]; i64 tv[2], q; u64 mk = nr == 232 ? 0 : r8;
      if (nr == 441) { if (r10) memcpy(tv, PTR(r10, 16, 0), 16); q = MASKED(mk, syscall(SYS_epoll_pwait2, (int)a, ev, (int)n, r10 ? tv : 0, hp, 8)); } else q = MASKED(mk, syscall(SYS_epoll_pwait, (int)a, ev, (int)n, (int)r10, hp, 8));
      for (int k = 0; k < q; k++) memcpy(p + 12 * k, &ev[k].events, 4), memcpy(p + 12 * k + 4, &ev[k].data, 8); return q; }
    case 284: return E(eventfd((u32)a, 0)); case 290: return E(eventfd((u32)a, b));
    case 283: return E(timerfd_create(a, b));
    case 286: { i64 v[4]; memcpy(v, PTR(d, 32, 0), 32); struct itimerspec n = {{v[0], v[1]}, {v[2], v[3]}}, o; if (timerfd_settime(a, b, &n, r10 ? &o : 0) < 0) return -errno; if (r10) { i64 w[4] = {o.it_interval.tv_sec, o.it_interval.tv_nsec, o.it_value.tv_sec, o.it_value.tv_nsec}; memcpy(PTR(r10, 32, 1), w, 32); } return 0; }
    case 287: { struct itimerspec o; if (timerfd_gettime(a, &o) < 0) return -errno; i64 w[4] = {o.it_interval.tv_sec, o.it_interval.tv_nsec, o.it_value.tv_sec, o.it_value.tv_nsec}; memcpy(PTR(b, 32, 1), w, 32); return 0; }
    case 282: case 289: { if (d != 8) return -EINVAL; u64 m; memcpy(&m, PTR(b, 8, 0), 8); m = hmask(m); return E(syscall(SYS_signalfd4, (int)a, &m, 8, nr == 289 ? (int)r10 : 0)); }
    case 319: {   // memfd_create: an unlinked file, without sealing
      static u32 seq; char nm[64]; int fd = -1; if (b & ~7ull) return -EINVAL; RAW(a); mkdir("/dev/shm", 01777); for (int k = 0; k < 2 && fd < 0; k++) { sh_files = 1; snprintf(nm, sizeof nm, "%s/.kx-memfd-%d-%u", k ? "/tmp" : "/dev/shm", getpid(), __atomic_add_fetch(&seq, 1, 5)); fd = open(nm, O_RDWR | O_CREAT | O_EXCL | (b & 1 ? O_CLOEXEC : 0), 0777); } if (fd < 0) return -errno; unlink(nm); return fd; }
    case 332: { const char *s = STR(b); return E(syscall(SYS_statx, (int)a, s, (int)d, (int)r10, PTR(r8, 256, 1))); }
    case 40: { off_t o = 0; if (d) memcpy(&o, PTR(d, 8, 1), 8); sh_file(b, 0, 0, 0); ssize_t q = sendfile(a, b, d ? &o : 0, r10 > 0x7ffff000 ? 0x7ffff000 : r10); if (q < 0) return -errno; if (d) memcpy(PTR(d, 8, 1), &o, 8); return q; }
    case 425: case 253: case 294: case 326: return -ENOSYS;   // io_uring, inotify, copy_file_range: callers have fallbacks
    case 41 ... 55: case 288: return do_socket(c, nr, a, b, d, r10, r8, r9);
    case 307: { u32 k = 0, n = d > 1024 ? 1024 : d; for (; k < n; k++) { i64 q = do_socket(c, 46, a, b + 64 * k, r10, 0, 0, 0); if (q < 0) return k ? k : q; u32 v = q; memcpy(PTR(b + 64 * k + 56, 4, 1), &v, 4); } return k; }   // sendmmsg
    case 299: { u32 k = 0, n = d > 1024 ? 1024 : d; for (; k < n; k++) { i64 q = do_socket(c, 47, a, b + 64 * k, (r10 & ~0x10000ull) | (k ? 0x40 : 0), 0, 0, 0); if (q < 0) return k ? k : q; u32 v = q; memcpy(PTR(b + 64 * k + 56, 4, 1), &v, 4); } return k; }   // recvmmsg: waits for the first only
    case 28: { if (a & 4095) return -EINVAL; b = (b + 4095) & -4096ull; if (!b) return 0; mem_lock(); int ok = mem_mapped(a, b); mem_unlock(); if (!ok) return -ENOMEM;
      if (d == 4) { if (sh_nreg && !(a >> 32)) for (u64 p = a; p < a + b; p += 4096) if (sh_is(p)) return 0; mem_lock(); mem_zero(a, b); mem_unlock(); } return 0; }
    case 26: if (a & 4095 || d & ~7ull || (d & 5) == 5) return -EINVAL; if (b && !mem_mapped(a, b)) return -ENOMEM; return sh_sync(a, b, d & 4);
    case 32: return E(dup(a));
    case 33: if (ownfd(b)) return -EBUSY; return E(dup2(a, b));
    case 292: if (ownfd(b)) return -EBUSY; return E(dup3(a, b, d));
    case 35: case 230: { struct timespec t, m; u64 in = nr == 35 ? a : d, out = nr == 35 ? b : r10; int e = ts_in(c, in, &t); if (e) return e; if (nr == 35 ? nanosleep(&t, &m) < 0 : (errno = clock_nanosleep(a, b, &t, &m))) { e = errno; if (out && e == EINTR) put2(c, out, m.tv_sec, m.tv_nsec); return -e; } return 0; }
    case 34: do { pause(); sh_service(); } while (!deliverable(c, sigmask)); return -EINTR;
    case 37: return alarm(a);
    case 36: case 38: { struct itimerval n, o; i64 v[4]; u64 out = nr == 36 ? b : d; if (a > 2) return -EINVAL; if (nr == 38) { memset(v, 0, 32); if (b) memcpy(v, PTR(b, 32, 0), 32); n = (struct itimerval){{v[0], v[1]}, {v[2], v[3]}}; if (setitimer(a, &n, &o) < 0) return -errno; } else if (getitimer(a, &o) < 0) return -errno;
      if (out) { v[0] = o.it_interval.tv_sec; v[1] = o.it_interval.tv_usec; v[2] = o.it_value.tv_sec; v[3] = o.it_value.tv_usec; memcpy(PTR(out, 32, 1), v, 32); } return 0; }
    case 277: if (d && fcntl((int)a, F_GETFD) >= 0 && !(r10 & ~7ull)) return (r10 & 5) ? E(fdatasync(a)) : 0; return fcntl((int)a, F_GETFD) < 0 ? -EBADF : (r10 & ~7ull) ? -EINVAL : 0;   // sync_file_range: WRITE alone only asks for early writing
    case 221: { struct stat s; return fstat(a, &s) < 0 ? -errno : 0; }   // fadvise64: only a hint
    case 39: return getpid();
    case 56: return sys_clone(c, a, b, d, r10, r8);
    case 57: case 58: return sys_clone(c, SIGCHLD, 0, 0, 0, 0);
    case 59: return do_exec(c, a, b, d);
    case 60: thread_exit(c, a & 255);
    case 231: cache_exit(); jit_stats(); robust_all(c); sh_leave(); _exit(a);
    case 61: { int st = 0; struct rusage ru; int p = wait4((int)a, &st, d, r10 ? &ru : 0); if (p < 0) return -errno; if (b && p) memcpy(PTR(b, 4, 1), &st, 4); if (r10) put_ru(PTR(r10, 144, 1), &ru); return p; }
    case 62: return E(kill((int)a, b));
    case 200: return E(syscall(SYS_tkill, (int)a, (int)b));
    case 234: return E(syscall(SYS_tgkill, (int)a, (int)b, (int)d));
    case 63: { struct utsname u; u8 *p = PTR(a, 390, 1); if (uname(&u) < 0) return -errno; strcpy(u.machine, "x86_64"); memcpy(p, u.sysname, 65); memcpy(p + 65, u.nodename, 65); memcpy(p + 130, u.release, 65); memcpy(p + 195, u.version, 65); memcpy(p + 260, u.machine, 65); memset(p + 325, 0, 65); return 0; }
    case 72: { int cmd = b; if (cmd == 5) cmd = F_GETLK; else if (cmd == 6) cmd = F_SETLK; else if (cmd == 7) cmd = F_SETLKW;
      if (b >= 5 && b <= 7) { struct flock f; u8 *p = PTR(d, 32, 1); memset(&f, 0, sizeof f); i64 v[2]; memcpy(&f.l_type, p, 2); memcpy(&f.l_whence, p + 2, 2); memcpy(v, p + 8, 16); f.l_start = v[0]; f.l_len = v[1]; if (fcntl(a, cmd, &f) < 0) return -errno; if (b == 5) { int q = f.l_pid; v[0] = f.l_start; v[1] = f.l_len; memcpy(p, &f.l_type, 2); memcpy(p + 2, &f.l_whence, 2); memcpy(p + 8, v, 16); memcpy(p + 24, &q, 4); } return 0; }
      if (b > 7 && b != 1030 && b != 8 && b != 9) return -EINVAL; if (cmd == F_SETFL) d = buffered(d); return E(fcntl(a, cmd, (long)d)); }
    case 73: return E(syscall(SYS_flock, (int)a, (int)b));
    case 162: sync(); return 0; case 306: return E(syscall(SYS_syncfs, (int)a));
    case 74: return E(fsync(a)); case 75: return E(fdatasync(a));
    case 76: return E(truncate(STR(a), b)); case 77: { struct stat s; s.st_size = 0; if (sh_nreg || sh_files) fstat(a, &s), sh_file(a, 0, 0, 0); i64 q = E(ftruncate(a, b)); sh_file(a, 1, b, (u64)s.st_size > b ? ((s.st_size + 4095) & -4096ull) - b : 0); return q; }
    case 79: { if (!getcwd(cwd, sizeof cwd)) return -errno; u32 n = strlen(cwd) + 1; if (n > b) return -ERANGE; memcpy(PTR(a, n, 1), cwd, n); return n; }
    case 80: return E(chdir(STR(a))); case 81: return E(fchdir(a));
    case 82: return E(rename(STR(a), STR(b))); case 83: return E(mkdir(STR(a), b)); case 84: return E(rmdir(STR(a)));
    case 85: return E(open(STR(a), O_CREAT | O_WRONLY | O_TRUNC, b)); case 86: return E(link(STR(a), STR(b))); case 87: return E(unlink(STR(a))); case 88: return E(symlink(RAW(a), STR(b)));
    case 89: case 267: { const char *s = STR(nr == 89 ? a : b); u64 out = nr == 89 ? b : d, n = nr == 89 ? d : r10; if ((i64)n <= 0) return -EINVAL; if (n > 4096) n = 4096; u8 *p = PTR(out, n, 1);
      if (!strcmp(s, "/proc/self/exe")) { u32 k = strlen(guest_exe); if (k > n) k = n; memcpy(p, guest_exe, k); return k; } return E(readlinkat(nr == 89 ? AT_FDCWD : (int)a, s, (char *)p, n)); }
    case 90: return E(chmod(STR(a), b)); case 91: return E(fchmod(a, b)); case 92: return E(chown(STR(a), b, d)); case 93: return E(fchown(a, b, d)); case 94: return E(lchown(STR(a), b, d));
    case 95: return umask(a);
    case 96: { struct timeval t; gettimeofday(&t, 0); return a ? put2(c, a, t.tv_sec, t.tv_usec) : 0; }
    case 98: { struct rusage r; if (getrusage((int)a, &r) < 0) return -errno; put_ru(PTR(b, 144, 1), &r); return 0; }
    case 99: { struct sysinfo s; if (sysinfo(&s) < 0) return -errno; u8 *p = PTR(a, 112, 1); u64 v[14] = {s.uptime, s.loads[0], s.loads[1], s.loads[2], s.totalram, s.freeram, s.sharedram, s.bufferram, s.totalswap, s.freeswap, s.procs, s.totalhigh, s.freehigh, s.mem_unit}; memcpy(p, v, 112); return 0; }
    case 100: { struct tms t; clock_t r = times(&t); if (a) { i64 v[4] = {t.tms_utime, t.tms_stime, t.tms_cutime, t.tms_cstime}; memcpy(PTR(a, 32, 1), v, 32); } return (u32)r; }
    case 102: return getuid(); case 104: return getgid(); case 107: return geteuid(); case 108: return getegid(); case 105: return E(setuid(a)); case 106: return E(setgid(a));
    case 109: return E(setpgid(a, b)); case 110: return getppid(); case 111: return getpgrp(); case 112: return E(setsid()); case 121: return E(getpgid(a)); case 124: return E(getsid(a));
    case 113: return E(setreuid(a, b)); case 114: return E(setregid(a, b)); case 117: return E(setresuid(a, b, d)); case 119: return E(setresgid(a, b, d));
    case 116: if (a > 65536) return -EINVAL; return E(syscall(SYS_setgroups, (int)a, a ? BUF(b, a * 4, 0) : 0));
    case 118: case 120: { u32 v[3]; if ((nr == 118 ? getresuid(v, v + 1, v + 2) : getresgid(v, v + 1, v + 2)) < 0) return -errno; memcpy(PTR(a, 4, 1), v, 4); memcpy(PTR(b, 4, 1), v + 1, 4); memcpy(PTR(d, 4, 1), v + 2, 4); return 0; }
    case 122: return setfsuid(a); case 123: return setfsgid(a);
    case 126: { u32 h[2], v[6] = {0}; memcpy(h, PTR(a, 8, 0), 8); int n = h[0] == 0x19980330 ? 12 : 24; memcpy(v, PTR(b, n, 0), n); return E(syscall(SYS_capset, h, v)); }
    case 29: case 30: case 31: case 67: return sysv_shm(c, nr, a, b, d);
    case 115: return E(getgroups(a, (void *)BUF(b, a * 4, 1)));
    case 127: { u64 m = 0, h = 0; if (b > 8) return -EINVAL; syscall(SYS_rt_sigpending, &h, 8); for (int s = 1; s <= 64; s++) if (pend[s].on && sigmask >> (s - 1) & 1) m |= 1ull << (s - 1); m |= hmask(h); memcpy(PTR(a, b, 1), &m, b); return 0; }
    case 128: {   // rt_sigtimedwait
      u64 m; if (r10 != 8) return -EINVAL; memcpy(&m, PTR(a, 8, 0), 8); m &= ~(1ull << (SIGKILL - 1) | 1ull << (SIGSTOP - 1)); struct timespec t, e, now; if (b) PTR(b, 128, 1);
      if (d) { int q = ts_in(c, d, &t); if (q) return q; if (t.tv_sec < 0 || (u32)t.tv_nsec >= 1000000000) return -EINVAL; clock_gettime(CLOCK_MONOTONIC, &e); e.tv_sec += t.tv_sec; if ((e.tv_nsec += t.tv_nsec) >= 1000000000) e.tv_sec++, e.tv_nsec -= 1000000000; }
      for (;;) {
        int si[32] = {0}, s = 0, r = 0; for (int k = 1; k <= 64 && !s; k++) if (m >> (k - 1) & 1 && pend[k].on) { struct pnd q = pend[k]; pend[k].on = 0; s = k; si[2] = q.code; si[3] = q.a; si[4] = q.b; si[5] = q.v; }
        if (!s) { i64 tv[2]; if (d) { clock_gettime(CLOCK_MONOTONIC, &now); i64 ns = (e.tv_sec - now.tv_sec) * 1000000000ll + e.tv_nsec - now.tv_nsec; if (ns < 0) ns = 0; tv[0] = ns / 1000000000; tv[1] = ns % 1000000000; }
          u64 h = hmask(m); r = syscall(SYS_rt_sigtimedwait_time64, &h, si, d ? tv : 0, 8); if (r > 0) s = r; else if (errno != EINTR) return -errno; }
        if (s) { if (b) { u8 *p = PTR(b, 128, 1); u64 v = (u32)si[5]; memset(p, 0, 128); memcpy(p, &s, 4); memcpy(p + 8, si + 2, 4); memcpy(p + 16, si + 3, 8); memcpy(p + 24, &v, 8); } return s; }
        sh_service(); if (deliverable(c, sigmask)) return -EINTR; }
    }
    case 130: { u64 m; memcpy(&m, PTR(a, 8, 0), 8); m &= ~(1ull << (SIGKILL - 1) | 1ull << (SIGSTOP - 1)); u64 h = hmask(m);
      do { syscall(SYS_rt_sigsuspend, &h, 8); sh_service(); } while (!deliverable(c, m)); sig_pending = 1; suspend_mask = sigmask; suspended = 1; sigmask = m; return -EINTR; }
    case 131: { if (b) { u64 v[3] = {alt_sp, alt_flags, alt_size}; memcpy(PTR(b, 24, 1), v, 24); } if (a) { u64 v[3]; memcpy(v, PTR(a, 24, 0), 24); alt_flags = v[1]; if (alt_flags & 2) alt_sp = alt_size = 0; else { if (v[2] < 2048) return -ENOMEM; alt_sp = v[0]; alt_size = v[2]; } } return 0; }
    case 158: if (a == 0x1002) { if (b >> 47) return -EPERM; c->fs = b; return 0; } if (a == 0x1001) { if (b >> 47) return -EPERM; c->gs = b; return 0; } if (a == 0x1003 || a == 0x1004) { memcpy(PTR(b, 8, 1), a == 0x1003 ? &c->fs : &c->gs, 8); return 0; } return -EINVAL;
    case 157: if (a == 15) return E(syscall(SYS_prctl, 15, RAW(b), 0, 0, 0)); if (a == 16) return E(syscall(SYS_prctl, 16, PTR(b, 16, 1), 0, 0, 0));
      switch (a) { case 1: case 3: case 4: case 7: case 8: case 23: case 24: case 27: case 28: case 30: case 36: case 38: case 39: case 47: return E(syscall(SYS_prctl, (int)a, (long)b, (long)d, (long)r10, (long)r8));   // plain numbers
        case 2: case 37: return E(syscall(SYS_prctl, (int)a, PTR(b, 4, 1), 0, 0, 0)); } return -EINVAL;
    case 186: return syscall(SYS_gettid);
    case 125: { u32 h[2]; memcpy(h, PTR(a, 8, 0), 8); u32 v3[3] = {1, 1, 1}; if (h[0] != 0x20080522 && h[0] != 0x19980330) { h[0] = 0x20080522; memcpy(PTR(a, 8, 1), h, 8); return -EINVAL; } if (!b) return 0; u32 n = h[0] == 0x20080522 ? 24 : 12; return E(syscall(SYS_capget, PTR(a, 8, 1), PTR(b, n, 1))); }
    case 201: { i64 t = time(0); if (a) memcpy(PTR(a, 8, 1), &t, 8); return t; }
    case 202: {   // the kernel's own futexes on host addresses; shared pages go to shm.c
      int op = (b & 0x17f) | 128, o = op & 0x7f; if (a & 3) return -EINVAL;
      if (sh_is(a)) { i64 q[2]; int tm = r10 && (o == 0 || o == 9); if (tm) memcpy(q, PTR(r10, 16, 0), 16); return sh_futex(c, a, op, d, tm ? q : 0, r10, r8, r9); }
      u8 *p = PTR(a, 4, 0), *p2 = 0; i64 ts[2]; void *t = 0;
      if (o == 0 || o == 9) { if (r10) { memcpy(ts, PTR(r10, 16, 0), 16); t = ts; } } else if (o >= 3 && o <= 5) { if (r8 & 3) return -EINVAL; p2 = PTR(r8, 4, o == 5); t = (void *)(uintptr_t)(u32)r10; } else if (o == 6 || o == 13) { if (r10) { memcpy(ts, PTR(r10, 16, 0), 16); t = ts; } PTR(a, 4, 1); } else if (o == 7 || o == 8) PTR(a, 4, 1);   // priority inheritance: the kernel writes the word
      else if (o != 1 && o != 10) return -ENOSYS;
      return E(kx_futex(p, op, d, t, p2, r9)); }
    case 217: { if (d > 1u << 20) d = 1u << 20; return E(syscall(SYS_getdents64, (int)a, PTR(b, d, 1), (long)d)); }
    case 218: c->clear_tid = a; return syscall(SYS_gettid);
    case 273: if (b != 24) return -EINVAL; THR(c)->robust = a; return 0;
    case 274: if (a && a != syscall(SYS_gettid)) return -EPERM; { u64 v = 24; memcpy(PTR(d, 8, 1), &v, 8); memcpy(PTR(b, 8, 1), &THR(c)->robust, 8); return 0; }
    case 203: return 0;
    case 137: case 138: {
      struct statfs f; if ((nr == 137 ? statfs(STR(a), &f) : fstatfs(a, &f)) < 0) return -errno;
      u64 o[15] = {(u32)f.f_type, f.f_bsize, f.f_blocks, f.f_bfree, f.f_bavail, f.f_files, f.f_ffree, 0, f.f_namelen, f.f_frsize, f.f_flags}; memcpy(&o[7], &f.f_fsid, 8); memcpy(PTR(b, 120, 1), o, 120); return 0; }
    case 285: if ((i64)d < 0 || (i64)r10 <= 0) return -EINVAL; if ((d + r10) >> 31) return -EFBIG; { if (!syscall(SYS_fallocate, (int)a, (int)b, (long)d, (long)r10)) return 0; struct stat s; if (errno != EOPNOTSUPP || b || fstat(a, &s) < 0 || !S_ISREG(s.st_mode)) return errno == EOPNOTSUPP ? -EOPNOTSUPP : -errno; return (i64)(d + r10) > s.st_size ? E(ftruncate(a, d + r10)) : 0; }   // this kernel takes the 64-bit arguments as single words
    case 204: { u8 m[128] = {0}; int n = E(syscall(SYS_sched_getaffinity, (int)a, 128, m)); if (n < 0) return n; if (b < 8) return -EINVAL; if (b > 128) b = 128; memcpy(PTR(d, b, 1), m, b); return b < 8 ? b : 8; }
    case 141: case 142: case 144: case 145: return 0;
    case 143: memset(PTR(b, 4, 1), 0, 4); return 0;
    case 146: case 147: return 0;
    case 309: if (a) memset(PTR(a, 4, 1), 0, 4); if (b) memset(PTR(b, 4, 1), 0, 4); return 0;
    case 324: case 334: case 435: return -ENOSYS;   // membarrier, rseq, clone3: C libraries fall back
    case 228: return do_clock(c, a, b, 0); case 229: return do_clock(c, a, b, 1);
    case 257: { const char *s = STR(b); return do_open((int)a, s, d, r10); }
    case 258: return E(mkdirat((int)a, STR(b), d)); case 260: return E(fchownat((int)a, STR(b), d, r10, r8)); case 262: { const char *s = STR(b); if (!*s && (r10 & 0x1000)) { struct stat t; if (fstat((int)a, &t) < 0) return -errno; put_stat(PTR(d, 144, 1), &t); return 0; } return do_stat(c, (int)a, s, d, r10); }
    case 263: return E(unlinkat((int)a, STR(b), d)); case 264: return E(renameat((int)a, STR(b), (int)d, STR(r10))); case 265: return E(linkat((int)a, STR(b), (int)d, STR(r10), r8)); case 266: return E(symlinkat(RAW(a), (int)b, STR(d)));
    case 268: return E(fchmodat((int)a, STR(b), d, 0)); case 269: case 439: return E(faccessat((int)a, STR(b), d, nr == 439 ? r10 : 0));
    case 280: { struct timespec t[2]; if (d) { int e = ts_in(c, d, t); if (!e) e = ts_in(c, d + 16, t + 1); if (e) return e; } if (!b) return E(futimens((int)a, d ? t : 0)); return E(utimensat((int)a, STR(b), d ? t : 0, r10)); }
    case 302: case 97: { int res = nr == 97 ? a : b; u64 in = nr == 97 ? 0 : d, out = nr == 97 ? b : r10; struct rlimit l; u64 v[2]; if (in) memcpy(v, PTR(in, 16, 0), 16); if (getrlimit(res, &l) < 0) return -errno; if (out && put2(c, out, l.rlim_cur, l.rlim_max)) return -EFAULT; if (in) { l.rlim_cur = v[0]; l.rlim_max = v[1]; return E(setrlimit(res, &l)); } return 0; }
    case 318: return E(syscall(SYS_getrandom, BUF(a, b, 1), (long)b, (int)d));
  }
  klog("unsupported syscall %u(%llx, %llx, %llx)\n", nr, a, b, d);
  return -ENOSYS;
}

// ---- signal frames: struct rt_sigframe from arch/x86/include/asm/sigframe.h ----
#define UC 8            // offset of ucontext; mcontext at +40, sigmask at +296
#define SI (UC + 304)
static const u8 gorder[17] = {8, 9, 10, 11, 12, 13, 14, 15, RDI, RSI, RBP, RBX, RDX, RAX, RCX, RSP, 255};
static void frame(cpu *c, int sig, int code, u64 addr, int sync, const struct pnd *q) {
  struct ksa *k = &sas[sig]; u64 sp = c->r[RSP] - 128;
  if ((k->flags & 0x08000000) && alt_size && !(sp >= alt_sp && sp < alt_sp + alt_size)) sp = alt_sp + alt_size;
  u64 fp = (sp - 512) & -64ull; sp = ((fp - (SI + 128)) & -16ull) - 8;
  u8 *p = memk(c, sp, SI + 128, 1), *f = p ? memk(c, fp, 512, 1) : 0;
  if (!f) { c->sig = 0; klog("no stack for signal %d\n", sig); host_action(SIGSEGV, 0, 0); sigmask = 0; host_mask(c); kill(getpid(), SIGSEGV); _exit(139); }
  memset(p, 0, SI + 128); memset(f, 0, 512); memcpy(p, &k->restorer, 8);
  u64 g[23] = {0}; for (int j = 0; j < 16; j++) g[j] = c->r[gorder[j]];
  g[16] = c->rip; g[17] = get_flags(c) | 0x202 | c->df << 10; g[18] = 0x33 | (u64)0x2b << 48; g[19] = sync ? c->err : 0;
  g[20] = sig == SIGSEGV ? (code == 128 ? 13 : 14) : sig == SIGILL ? 6 : sig == SIGFPE ? 0 : 3; g[21] = sigmask; g[22] = sync ? addr : 0;
  memcpy(p + UC + 40, g, 184); u64 save = suspended ? suspend_mask : sigmask; suspended = 0;
  u64 st[3] = {alt_sp, alt_flags, alt_size}; memcpy(p + UC + 16, st, 24); memcpy(p + UC + 224, &fp, 8); memcpy(p + UC + 296, &save, 8);
  memcpy(f, &c->fcw, 2); memcpy(f + 24, &c->mxcsr, 4); memcpy(f + 160, c->x, 256);
  int si[4] = {sig, 0, code, 0}; memcpy(p + SI, si, 16); if (sync) memcpy(p + SI + 16, &addr, 8); else if (q) { u32 w[3] = {q->a, q->b, q->v}; memcpy(p + SI + 16, w, 12); }
  c->r[RSP] = sp; c->rip = k->handler; c->r[RDI] = sig; c->r[RSI] = sp + SI; c->r[RDX] = sp + UC; c->r[RAX] = 0; c->df = 0;
  sigmask |= k->mask; if (!(k->flags & 0x40000000)) sigmask |= 1ull << (sig - 1);
  if (k->flags & 0x80000000) k->handler = 0; host_mask(c); if (c->shrec) sh_commit(c);
}
static void sigreturn(cpu *c) {
  u64 sp = c->r[RSP] - 8; u8 *p = memk(c, sp, SI, 0); if (!p) { deliver_exc(c); return; }
  u64 g[23], fp; memcpy(g, p + UC + 40, 184); for (int j = 0; j < 16; j++) c->r[gorder[j]] = g[j]; c->rip = g[16]; set_flags(c, g[17]); c->df = g[17] >> 10 & 1;
  memcpy(&sigmask, p + UC + 296, 8); sigmask &= ~(1ull << (SIGKILL - 1) | 1ull << (SIGSTOP - 1)); memcpy(&fp, p + UC + 224, 8);
  if (fp) { u8 *f = memk(c, fp, 512, 0); if (f) { memcpy(&c->fcw, f, 2); memcpy(&c->mxcsr, f + 24, 4); memcpy(c->x, f + 160, 256); } else c->sig = 0; }
  if (c->shrec) sh_commit(c); host_mask(c); sig_pending = 1;
}
void deliver_exc(cpu *c) {
  int sig = c->sig; c->sig = 0; struct ksa *k = &sas[sig];
  if (k->handler > 1 && !(sigmask >> (sig - 1) & 1)) { klog("signal %d code %d addr %llx rip %llx rsp %llx\n", sig, c->code, c->addr, c->rip, c->r[RSP]); frame(c, sig, c->code, c->addr, 1, 0); return; }
  klog("fatal signal %d code %d addr %llx rip %llx\n", sig, c->code, c->addr, c->rip);
  if (kx_log) { u8 b[12] = {0}, *m; for (int j = 0; j < 12 && (m = memk(c, c->rip + j, 1, 0)); j++) b[j] = *m; sh_commit(c); klog("  bytes %02x %02x %02x %02x %02x %02x %02x %02x  rsp %llx\n", b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], c->r[RSP]); 
    u64 f = c->r[RBP]; for (int k = 0; k < 24 && (m = memk(c, f, 16, 0)); k++) { u64 v[2]; memcpy(v, m, 16); sh_commit(c); klog("  from %llx\n", v[1]); if (v[0] <= f) break; f = v[0]; } c->sig = 0; }   // callers, if the program keeps frame pointers
  host_action(sig, 0, 0); sigmask &= ~(1ull << (sig - 1)); host_mask(c); sh_leave(); syscall(SYS_tkill, syscall(SYS_gettid), sig); _exit(128 + sig);
}
void deliver_pending(cpu *c) {
  sig_pending = 0; if (sh_nreg) { THR(c)->safe++; sh_service(); THR(c)->safe--; __atomic_thread_fence(5); }
  for (int s = 1; s <= 64; s++) if (pend[s].on && !(sigmask >> (s - 1) & 1)) { pend[s].on = 0; if (sas[s].handler > 1) { struct pnd q = pend[s]; frame(c, s, q.code, 0, 0, &q); for (int t = 1; t <= 64; t++) if (pend[t].on) sig_pending = 1; return; } }
}
// read/write on a file this process also maps: see sh_file
static int filecall(u32 nr) { return nr <= 1 ? 1 + nr : nr >= 17 && nr <= 20 ? 1 + (nr & 1 ? nr == 18 || nr == 20 : nr == 18 || nr == 20) : nr == 295 ? 1 : nr == 296 ? 2 : nr == 74 || nr == 75 ? 1 : 0; }
void do_syscall(cpu *c) {
  u64 at = c->rip, next = at + 2; u32 nr = c->r[RAX];
  if (nr == 15) { sigreturn(c); return; }
  c->rip = next; c->r[RCX] = next; c->r[11] = get_flags(c) | 0x202 | c->df << 10;
  if (kx_log > 2) klog("enter %u(%llx, %llx, %llx, %llx) at %llx\n", nr, c->r[RDI], c->r[RSI], c->r[RDX], c->r[10], at);
  int fc = sh_nreg || sh_files ? filecall(nr) : 0; __atomic_add_fetch(&THR(c)->safe, 1, 5); if (fc) sh_file(c->r[RDI], 0, 0, 0);
  i64 r = c->r[RAX] >> 32 ? -ENOSYS : call(c, nr, c->r[RDI], c->r[RSI], c->r[RDX], c->r[10], c->r[8], c->r[9]);
  if (c->shrec) sh_commit(c); if (fc == 2 && r > 0) sh_file(c->r[RDI], 1, nr == 18 || nr == 296 ? c->r[10] : (u64)lseek(c->r[RDI], 0, SEEK_CUR) - r, r);
  sh_service(); __atomic_sub_fetch(&THR(c)->safe, 1, 5); __atomic_thread_fence(5);
  if (r == -EINTR && c->dsig && !deliverable(c, sigmask)) { c->dsig = 0; if (!suspended) { c->rip = at; return; } }   // only KX_SIG: the program must not notice
  c->dsig = 0;
  if (kx_log > 1) klog("syscall %u(%llx, %llx, %llx) = %lld\n", nr, c->r[RDI], c->r[RSI], c->r[RDX], r);
  if (r == -EINTR && nr != 130 && nr != 34 && nr != 35 && nr != 7 && nr != 230 && nr != 232 && nr != 281 && nr != 441 && nr != 271 && nr != 270 && nr != 23) {   // SA_RESTART: run the call again after the handler
    for (int s = 1; s <= 64; s++) if (pend[s].on && !(sigmask >> (s - 1) & 1)) { if (sas[s].flags & 0x10000000) { c->rip = at; return; } break; }
  }
  c->r[RAX] = r;
}

void sys_init(void) { root = getenv("KX86_ROOT"); if (root && !*root) root = 0; }
