// MAP_SHARED memory.
//
// Every process has its own wasm memory, so two processes cannot map the same
// bytes. Each shared object (a file, or an unlinked file standing for anonymous
// memory) is therefore in one of two modes in each process:
//
//   fast      only this process maps it (or nobody can write it): ordinary
//             guest memory, full speed, written back on msync, munmap, fork,
//             exec and exit.
//   coherent  several processes map it. Its pages have no fast bits and the
//             bytes live in one place for everybody:
//             - in a segment: 64 KiB chunks of env.lot_shm, a second wasm
//               memory that all processes share (shmem.wat). sva[] gives the
//               address of each page there. Translated code gets a copy of the
//               operand in a scratch page and stores it back after the
//               instruction (sh_xlat, sh_put); locked instructions are
//               compare-and-swap loops on the segment.
//             - in the file, if the host has no second memory, it is full, or
//               the file is on a real disk, where programs that do not map it
//               may read and write it: every instruction that touches it runs
//               in the interpreter on a private copy, under one machine-wide
//               lock held from load to store. Correct, and very slow.
//
// Which it is, page by page, is decided once by the first process to need it,
// under the lock, and recorded in the segment's directory. The registry file
// of the object names the directory. Invariant: while a process that can write
// is in fast mode, no chunk of the object is in use.
//
// A process that maps an object others hold in fast mode asks them to switch
// (registry file + KX_SIG) and waits. System calls never get pointers into
// shared pages: they use bounce buffers, so a mode change cannot lose data.
#define _GNU_SOURCE
#include "kx.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#define DIR "/dev/shm/.kx86"
#define MAXO 256
#define MAXR 2048
#define MAXE 128
#define TMP 65536
#define CH 65536          // bytes per chunk
#define DIRN 16384        // chunks in a directory: 1 GiB of an object
// One process in an object's registry file. One more at the end describes the
// object: pid = directory of its segment (0 none yet, 1 the file is the memory),
// ppid = nobody can find it by name.
struct ent { u32 pid, ppid; u8 live, wr, fast, want; };
struct obj { u8 used, anon, wr, coh; int refs, fd; u64 dev, ino, size; u32 hits, dir; };
struct reg { u64 a, len, off; int o; };
struct waiter { u64 dev, ino, off, seq; u32 pid, tid, state, bits; };   // state: 0 free, 1 waiting, 2 woken
struct shrec { struct shrec *next; u64 a; u32 n; u8 w; u8 *twin; u8 buf[]; };
static struct obj so[MAXO]; static struct reg rg[MAXR]; int sh_nreg; static int nfile;
static volatile int sl, al; static int lockfd = -1, wfd = -1; static volatile int sh_req; static u8 tmp[TMP], tmp2[TMP];
u32 *sva; static volatile int sh_alone; u32 sh_looked, sh_lookat = 1 << 16;
#define looked sh_looked
#define lookat sh_lookat
 static u64 shmdev; int sh_files;

static void *xalloc(u32 n) { kx_lock(&al); void *p = malloc(n); kx_unlock(&al); if (!p) { klog("out of host memory\n"); _exit(127); } return p; }
static void xfree(void *p) { kx_lock(&al); free(p); kx_unlock(&al); }
static int highfd(int fd) { int h = fcntl(fd, F_DUPFD_CLOEXEC, 900); if (h < 0) h = fcntl(fd, F_DUPFD_CLOEXEC, 200); if (h < 0) h = fcntl(fd, F_DUPFD_CLOEXEC, 0); return h; }
static int openhigh(const char *p, int fl) { int fd = open(p, fl | O_CLOEXEC, 0666); if (fd < 0) return -1; fchmod(fd, 0666); int h = highfd(fd); close(fd); return h; }   // usable by every user, whatever the umask
int sh_ownfd(int fd) { if (fd < 0) return 0; if (fd == lockfd || fd == wfd) return 1; if (sh_nreg) for (int k = 0; k < MAXO; k++) if (so[k].used && so[k].fd == fd) return 1; return 0; }

// ---- the memory all processes share ----
#include "shmem.h"
enum { F_LD, F_ST, F_CAS, F_IN, F_OUT, F_ZERO, F_SIZE };
static int shmok = -1;   // does this host have it?
static u32 shfn(void) {   // this thread's table slot of the functions in shmem.wat, 0 = none
  cpu *c = &self->c; if (c->shf || !shmok) return c->shf; if (getenv("KX86_SHM") && *getenv("KX86_SHM") == '0') return shmok = 0;
  long f = syscall(10001, shmem_wasm, (int)sizeof shmem_wasm); if (f <= 0) { klog("no common memory here: shared mappings will be slow\n"); return shmok = 0; } shmok = 1; return c->shf = f;
}
#define SF(n, ty) ((ty)(uintptr_t)(self->c.shf + (n)))   // after shfn()
static u64 xld(u32 a, u32 n) { return SF(F_LD, u64 (*)(u32, u32))(a, n); }
static void xst(u32 a, u64 v, u32 n) { SF(F_ST, void (*)(u32, u64, u32))(a, v, n); }
static u64 xcas(u32 a, u64 o, u64 v, u32 n) { return SF(F_CAS, u64 (*)(u32, u64, u64, u32))(a, o, v, n); }
#define WHOLE(a, n) ((n) <= 8 && !((n) & (n) - 1) && !((a) & (n) - 1))   // one atomic access
static void xget(u8 *p, u32 a, u32 n) {
  shfn(); if (WHOLE(a, n)) { u64 v = xld(a, n); memcpy(p, &v, n); } else if (n == 16 && !(a & 7)) { u64 v[2] = {xld(a, 8), xld(a + 8, 8)}; memcpy(p, v, 16); } else SF(F_OUT, void (*)(u8 *, u32, u32))(p, a, n);
}
static void xput(u32 a, const u8 *p, u32 n) {
  shfn(); if (WHOLE(a, n)) { u64 v = 0; memcpy(&v, p, n); xst(a, v, n); } else if (n == 16 && !(a & 7)) { u64 v[2]; memcpy(v, p, 16); xst(a, v[0], 8); xst(a + 8, v[1], 8); } else SF(F_IN, void (*)(u32, const u8 *, u32))(a, p, n);
}
// Chunk allocator, under the lock. Word 0: first free chunk, each names the
// next; word 1: everything from here on is unused, and zero.
static u32 chunk(void) {
  if (!shfn()) return 0; u64 size = (u64)SF(F_SIZE, u32 (*)(void))() << 16; u32 a = size ? xld(0, 4) : 0; if (a) { xst(0, xld(a, 4), 4); SF(F_ZERO, void (*)(u32, u32))(a, CH); return a; }
  a = size ? xld(4, 4) : 0; if (!a) a = CH; if ((u64)a + CH > size) return 0; xst(4, a + CH, 4); return a;
}
static void unchunk(u32 a) { xst(a, xld(0, 4), 4); xst(0, a, 4); }
static void undir(u32 d) { if (d < 2 || !shfn()) return; for (u32 k = 0; k < DIRN; k++) { u32 a = xld(d + 4 * k, 4); if (a > 1) unchunk(a); } unchunk(d); }
static u32 where(struct obj *o, u64 off) { if (o->dir < 2 || off >> 16 >= DIRN || !shfn()) return 0; u32 a = xld(o->dir + (off >> 16) * 4, 4); return a > 1 ? a + (off & (CH - 1)) : 0; }

// ---- the lock: a mutex between threads, then a file lock between processes ----
static void on_sig(int n, int *si, void *uc) { self->c.dsig = 1; if (si && si[2] == -6) { self->wk = 1; return; } sh_req = 1; self->c.sig_pending = 1; }
static void sweep(void);
static int init(void) {
  static int done; if (done) return 0; mkdir("/dev/shm", 01777); mkdir(DIR, 01777); chmod(DIR, 01777);
  if ((lockfd = openhigh(DIR "/lock", O_RDWR | O_CREAT)) < 0 || (wfd = openhigh(DIR "/waiters", O_RDWR | O_CREAT)) < 0) { klog("shared memory: cannot create " DIR ": %s\n", strerror(errno)); return -ENOSPC; }
  u32 h[4] = {(u32)(uintptr_t)on_sig, 4, ~0u, ~0u}; syscall(SYS_rt_sigaction, KX_SIG, h, 0, 8); done = 1; struct stat s; if (!fstat(lockfd, &s)) shmdev = s.st_dev; sweep(); return 0;
}
static void flk(int ty) { struct flock f = {0}; f.l_type = ty; f.l_len = 1; while (lockfd >= 0 && fcntl(lockfd, ty == F_UNLCK ? 37 : 38, &f) < 0 && errno == EINTR) ; }   // F_OFD_SETLK(W)
void sh_lock(void) { __atomic_add_fetch(&self->safe, 1, 5); kx_lock(&sl); flk(F_WRLCK); __atomic_sub_fetch(&self->safe, 1, 5); __atomic_thread_fence(5); }
void sh_unlock(void) { int e = errno; flk(F_UNLCK); kx_unlock(&sl); errno = e; }

// ---- registry ----
static int dead(struct ent *e) { return kill(e->pid ? e->pid : e->ppid, 0) < 0 && errno == ESRCH; }
// Objects whose users were all killed: take the memory of those nobody can find
// again. Others keep their contents for whoever opens them next.
static void sweep(void) {
  struct __dirstream *d = opendir(DIR); struct dirent *t; if (!d) return; sh_lock();
  while ((t = readdir(d))) if (t->d_name[0] == 'r') {
    char b[300]; snprintf(b, sizeof b, DIR "/%s", t->d_name); int f = open(b, O_RDONLY | O_CLOEXEC), n = 0; if (f < 0) continue; struct ent e[MAXE + 1] = {0}; pread(f, e, sizeof e, 0); close(f);
    for (int k = 0; k < MAXE; k++) n += e[k].live && !dead(&e[k]); if (!n && (e[MAXE].ppid || e[MAXE].pid < 2)) { undir(e[MAXE].pid); unlink(b); }
  }
  sh_unlock(); closedir(d);
}
static int ropen(struct obj *o) { char b[80]; snprintf(b, sizeof b, DIR "/r-%llx-%llx", o->dev, o->ino); int f = open(b, O_RDWR | O_CREAT | O_CLOEXEC, 0666); if (f >= 0) fchmod(f, 0666); return f; }
static int rload(struct obj *o, struct ent *e) {   // returns the open registry, dead processes removed
  int f = ropen(o); memset(e, 0, sizeof(struct ent) * (MAXE + 1)); if (f < 0) return -1; pread(f, e, sizeof(struct ent) * (MAXE + 1), 0); o->dir = e[MAXE].pid;
  for (int k = 0; k < MAXE; k++) if (e[k].live && dead(&e[k])) e[k].live = 0;
  return f;
}
static void rsave(int f, struct ent *e) { if (f >= 0) { pwrite(f, e, sizeof(struct ent) * (MAXE + 1), 0); close(f); } }
static struct ent *mine(struct ent *e, int add) {
  u32 me = getpid(); for (int k = 0; k < MAXE; k++) if (e[k].live && e[k].pid == me) return &e[k];
  if (add) for (int k = 0; k < MAXE; k++) if (!e[k].live) { e[k] = (struct ent){.pid = me, .live = 1}; return &e[k]; } return 0;
}
static int conflict(struct obj *o, struct ent *e) { u32 me = getpid(); int n = 0, w = o->wr; for (int k = 0; k < MAXE; k++) if (e[k].live && e[k].pid != me) n++, w |= e[k].wr; return n && w; }
static int aliased(int i) {   // two views of the same bytes in this process
  if (so[i].wr) for (int a = 0; a < sh_nreg; a++) if (rg[a].o == i) for (int b = a + 1; b < sh_nreg; b++) if (rg[b].o == i && rg[a].off < rg[b].off + rg[b].len && rg[b].off < rg[a].off + rg[a].len) return 1;
  return 0;
}

// ---- contents ----
static u64 fsize(struct obj *o) { struct stat s; return o->size = fstat(o->fd, &s) < 0 ? 0 : s.st_size; }
static ssize_t rd(int fd, u8 *p, u32 n, u64 off) { u32 k = 0; while (k < n) { ssize_t r = pread(fd, p + k, n - k, off + k); if (r < 0 && errno == EINTR) continue; if (r <= 0) break; k += r; } memset(p + k, 0, n - k); return k; }
static void wrt(struct obj *o, const u8 *p, u32 n, u64 off) { if (off + n > o->size && off + n > fsize(o)) { if (off >= o->size) return; n = o->size - off; } for (u32 k = 0; k < n;) { ssize_t r = pwrite(o->fd, p + k, n - k, off + k); if (r < 0 && errno == EINTR) continue; if (r <= 0) { klog("shared write-back: %s\n", strerror(errno)); return; } k += r; } }
static void oread(struct obj *o, u8 *p, u32 n, u64 off) { for (u32 k; n; p += k, off += k, n -= k) { k = CH - (off & (CH - 1)); if (k > n) k = n; u32 a = where(o, off); if (a) xget(p, a, k); else rd(o->fd, p, k, off); } }
static void owrite(struct obj *o, const u8 *p, u32 n, u64 off) { for (u32 k; n; p += k, off += k, n -= k) { k = CH - (off & (CH - 1)); if (k > n) k = n; u32 a = where(o, off); if (a) xput(a, p, k); else wrt(o, p, k, off); } }
static void unload(struct obj *o) {   // segment -> file, changed pages only
  if (o->dir < 2 || !o->wr || o->fd < 0) return; u64 sz = fsize(o);
  for (u64 off = 0; off < sz && off >> 16 < DIRN; off += CH) { u32 a = where(o, off), n = sz - off < CH ? sz - off : CH; if (!a) continue; rd(o->fd, tmp, n, off); xget(tmp2, a, n); for (u32 p = 0; p < n; p += 4096) { u32 q = n - p < 4096 ? n - p : 4096; if (memcmp(tmp + p, tmp2 + p, q)) wrt(o, tmp2 + p, q, off + p); } }
}
static void reload(struct obj *o, u64 off, u64 n) {   // file -> segment
  for (u64 e = off + n; off < e && off >> 16 < DIRN;) { u32 k = CH - (off & (CH - 1)), a = where(o, off); if (k > e - off) k = e - off; if (a) { rd(o->fd, tmp, k, off); xput(a, tmp, k); } off += k; }
}
// Look the pages of an object up again; all off while it is not coherent.
static void setsva(int i, int on) {
  if (!sva) return; for (int r = 0; r < sh_nreg; r++) if (rg[r].o == i) for (u64 k = 0; k < rg[r].len;) { u64 off = rg[r].off + k; u32 a = on ? where(&so[i], off) : 0; do { __atomic_store_n(&sva[(rg[r].a + k) >> 12], a, 5); k += 4096; if (a) a += 4096; } while (k < rg[r].len && (rg[r].off + k) & (CH - 1)); }
}
// Give the object a segment unless that was decided before. e = its registry.
static void segment(int i, struct ent *e) {
  struct obj *o = &so[i]; if (e[MAXE].pid) { o->dir = e[MAXE].pid; return; } struct stat s; int ok = o->anon || (o->dev == shmdev && !fstat(o->fd, &s));
  u32 d = ok ? chunk() : 0; e[MAXE].pid = o->dir = d ? d : 1; e[MAXE].ppid = o->anon || (ok && !s.st_nlink);
}
// The object is coherent and everybody knows: put its pages into the segment.
static void attach(int i) {
  struct obj *o = &so[i]; if (o->dir < 2 || !shfn()) return;
  if (!sva) { mem_lock(); i64 a = mem_map_low(0, glimit >> 10, 0, 0); mem_unlock(); if (a < 0) { klog("no room for the shared page table\n"); _exit(127); } sva = (u32 *)(gbase + a); }
  if (!(jv & 16)) { jit_variant(16); thr_quiesce(); }   // from now on translated code stores back what it gets from sh_xlat
  for (int r = 0; r < sh_nreg; r++) if (rg[r].o == i) for (u64 k = rg[r].off >> 16; k <= (rg[r].off + rg[r].len - 1) >> 16 && k < DIRN; k++) if (!xld(o->dir + k * 4, 4)) {
    u32 a = chunk(); if (a && !o->anon) { rd(o->fd, tmp, CH, k << 16); for (u32 p = 0; p < CH; p += 4096) { u32 x = 0; while (x < 4096 && !*(u64 *)(tmp + p + x)) x += 8; if (x < 4096) xput(a + p, tmp + p, 4096); } }
    if (!a) klog("common memory is full\n"); xst(o->dir + k * 4, a ? a : 1, 4); }
  setsva(i, 1);
}
static void flush(int i) {   // fast mode: memory -> file, changed pages only
  struct obj *o = &so[i]; if (o->coh || !o->wr || o->fd < 0) return; u64 sz = o->dir > 1 ? ~0ull : fsize(o);
  for (int r = 0; r < sh_nreg; r++) if (rg[r].o == i) for (u64 k = 0; k < rg[r].len && rg[r].off + k < sz; k += TMP) {
    u64 n = rg[r].len - k; if (n > TMP) n = TMP; if (n > sz - rg[r].off - k) n = sz - rg[r].off - k; u8 *m = gbase + rg[r].a + k; oread(o, tmp, n, rg[r].off + k);
    for (u32 p = 0; p < n; p += 4096) { u32 q = n - p < 4096 ? n - p : 4096; if (memcmp(tmp + p, m + p, q)) { memcpy(tmp + p, m + p, q); owrite(o, tmp + p, q, rg[r].off + k + p); } }
  }
}
static void load(int i, int r) { for (u64 k = 0; k < rg[r].len; k += TMP) { u64 n = rg[r].len - k; if (n > TMP) n = TMP; oread(&so[i], tmp, n, rg[r].off + k); u8 *m = gbase + rg[r].a + k; for (u32 p = 0; p < n; p += 4096) if (memcmp(m + p, tmp + p, 4096)) memcpy(m + p, tmp + p, 4096); } }
static void setmode(int i, int coh) { mem_lock(); for (int r = 0; r < sh_nreg; r++) if (rg[r].o == i) mem_flag(rg[r].a, rg[r].len, coh ? P_COH : 0, P_COH); mem_unlock(); __atomic_thread_fence(5); so[i].coh = coh; so[i].hits = 0; }
static void demote(int i, struct ent *e) {
  struct obj *o = &so[i]; segment(i, e); if (o->coh) return; setmode(i, 1); thr_quiesce();   // no thread still holds a fast pointer
  attach(i); setsva(i, 0); o->coh = 0; flush(i); o->coh = 1; setsva(i, 1);
  for (int r = 0; r < sh_nreg; r++) if (rg[r].o == i) thr_wake_range(gbase + rg[r].a, rg[r].len);   // futex sleepers look again
}
static void promote(int i, struct ent *e) {   // this process is alone with it
  struct obj *o = &so[i]; if (o->dir > 1) { setsva(i, 0); thr_quiesce(); }
  for (int r = 0; r < sh_nreg; r++) if (rg[r].o == i) load(i, r);
  if (o->dir > 1 && (o->anon || o->wr)) { if (!o->anon) unload(o); undir(o->dir); e[MAXE].pid = o->dir = 0; } setmode(i, 0);
}

// Enter the object in its registry and settle the mode with the other users.
static void join(int i) {   // lock held, may be dropped and retaken
  struct obj *o = &so[i]; struct ent e[MAXE + 1];
  for (;;) {
    int f = rload(o, e), busy = 0; struct ent *m = mine(e, 1); if (!m) { demote(i, e); rsave(f, e); attach(i); return; }   // registry full
    m->wr = o->wr; m->want = 0; int c = conflict(o, e); if (c) { demote(i, e); for (int k = 0; k < MAXE; k++) if (e[k].live && e[k].pid != m->pid && e[k].fast) { busy = 1; e[k].want = 1; kill(e[k].pid, KX_SIG); } }
    else if (aliased(i)) demote(i, e); else if (o->coh) promote(i, e);
    m->fast = !o->coh; rsave(f, e); if (!busy) { if (o->coh) attach(i); return; }
    sh_unlock(); sh_service(); struct timespec t = {0, 300000}; nanosleep(&t, 0); sh_lock();
  }
}
static void leave(int i) {
  struct obj *o = &so[i]; if (o->fd < 0) return; struct ent e[MAXE + 1]; int f = rload(o, e), n = 0; flush(i); if (o->coh && !o->anon) unload(o); struct ent *m = mine(e, 0); if (m) m->live = 0;
  for (int k = 0; k < MAXE; k++) n += e[k].live; if (!n) { undir(o->dir); o->dir = e[MAXE].pid = 0; } rsave(f, e); if (!n) { char b[80]; snprintf(b, sizeof b, DIR "/r-%llx-%llx", o->dev, o->ino); unlink(b); }
}
void sh_service(void) {   // another process wants in
  if (!sh_req && !sh_alone) return; int al1 = sh_alone; sh_req = sh_alone = 0; sh_lock();
  if (al1) for (int i = 0; i < MAXO; i++) if (so[i].used && so[i].coh && so[i].dir > 1) {   // the others may have gone: then back to fast memory, less and less eagerly
    struct ent e[MAXE + 1]; int f = rload(&so[i], e); struct ent *m = mine(e, 0); if (m && !conflict(&so[i], e) && !aliased(i)) { promote(i, e); m->fast = 1; if (lookat < 1 << 26) lookat *= 2; } rsave(f, e); }
  for (int i = 0; i < MAXO; i++) if (so[i].used && so[i].fd >= 0 && !so[i].coh) { struct ent e[MAXE + 1]; int f = rload(&so[i], e); struct ent *m = mine(e, 0); if (m && m->want) { demote(i, e); m->want = m->fast = 0; } rsave(f, e); }
  sh_unlock();
}

// ---- access to coherent pages ----
static struct reg *find(u64 a) { static int last; int l = last; if (l < sh_nreg && a - rg[l].a < rg[l].len) return &rg[l]; for (int r = 0; r < sh_nreg; r++) if (a - rg[r].a < rg[r].len) { last = r; return &rg[r]; } return 0; }
static int any(u64 a, u32 n, int bit) { for (u64 p = a >> 12; p <= (a + n - 1) >> 12; p++) if (pp[flat(p << 12) >> 12] & bit) return 1; return 0; }
static void move(u64 a, u8 *b, u32 n, int out) {
  while (n) {
    u32 k = 4096 - (a & 4095); if (k > n) k = n; u32 f = flat(a), x = f && sva && pp[f >> 12] & P_COH ? sva[f >> 12] : 0;
    if (x) { x += f & 4095; if (out) xput(x, b, k); else xget(b, x, k); a += k; b += k; n -= k; continue; }
    struct reg *r = pp[f >> 12] & P_COH ? find(f) : 0;
    if (!f) { if (!out) memset(b, 0, k); } else if (r) { u64 off = r->off + f - r->a; if (out) owrite(&so[r->o], b, k, off); else oread(&so[r->o], b, k, off); } else if (out) memcpy(gbase + f, b, k); else memcpy(b, gbase + f, k);
    a += k; b += k; n -= k;
  }
}
static struct shrec *rec(cpu *c, u64 a, u32 n, int w, int twin) {
  struct shrec *r = xalloc(sizeof *r + n * (twin ? 2 : 1)); r->next = 0; r->a = a; r->n = n; r->w = w; r->twin = twin ? r->buf + n : 0; move(a, r->buf, n, 0); if (twin) memcpy(r->twin, r->buf, n);
  struct shrec **q = (struct shrec **)&c->shrec; while (*q) q = &(*q)->next; *q = r; return r;
}
// An instruction touches coherent memory: take the lock until sh_end. Also
// used, without the lock, for operands that are not contiguous in the arena.
// shl: 1 = lock held, 2 = sh_end needed.
static int segs(u64 a, u32 n) {   // are all shared pages of this range in segments?
  if (!sva) return 0; for (u64 p = a >> 12; p <= (a + n - 1) >> 12; p++) { u32 f = flat(p << 12) >> 12; if (pp[f] & P_SH && !(pp[f] & P_COH && __atomic_load_n(&sva[f], 5))) return 0; } return 1;
}
static void look(cpu *c) { if (++looked >= lookat) { looked = 0; sh_alone = 1; c->sig_pending = 1; } }
// Translated code wants n bytes at arena address f, on a coherent page: copy
// them to the thread's scratch page. After a store, sh_put takes them back.
u32 sh_xlat(cpu *c, u32 f, u32 n, int w) {
  u32 a = sva ? sva[f >> 12] : 0, o = f & 4095; if (!a || o + n > 4096 || n > 16 || !(pp[f >> 12] & (w ? P_W : P_R))) return 0; look(c);
  if (!c->scr) { mem_lock(); i64 s = mem_map_low(0, 4096, 0, 0); mem_unlock(); if (s < 0) return 0; c->scr = s; }
  xget(gbase + c->scr + o, a + o, n); if (w) { c->shn = n; c->sha = a + o; } return c->scr + o;
}
void sh_put(cpu *c) { xput(c->sha, gbase + c->scr + (c->sha & 4095), c->shn); c->shn = 0; }
// Operand of a locked instruction: its segment address, 0 if it has none.
u32 sh_lockaddr(u64 a, u32 n) { u32 f = flat(a); return f && sva && pp[f >> 12] & P_COH && (f & 4095) + n <= 4096 && sva[f >> 12] && shfn() ? sva[f >> 12] + (f & 4095) : 0; }
u64 sh_ld(u32 a, u32 n) { u64 v = 0; xget((u8 *)&v, a, n); return v; }
int sh_cas(u32 a, u64 old, u64 v, u32 n) { if (WHOLE(a, n)) return xcas(a, old, v, n) == old; sh_lock(); u64 x = 0; xget((u8 *)&x, a, n); if (x == old) xput(a, (u8 *)&v, n); sh_unlock(); return x == old; }   // split lock: atomic only against other split locks
u8 *sh_access(cpu *c, u64 a, u32 n, int w) { if (sh_nreg && !(c->shl & 1) && any(a, n, P_COH) && !segs(a, n)) { sh_lock(); c->shl |= 1; } c->shl |= 2; u32 f = mem_span(a, n); return !f || (sh_nreg && any(a, n, P_COH)) ? rec(c, a, n, w, 0)->buf : gbase + f; }
void sh_end(cpu *c, int ok) {
  u64 a = 0; int had = 0; for (struct shrec *r = c->shrec, *n; r; r = n) { n = r->next; if (ok && r->w) move(r->a, r->buf, r->n, 1); a = r->a; had = 1; xfree(r); } c->shrec = 0; if (!(c->shl & 1)) { c->shl = 0; if (sva) look(c); return; }
  struct reg *r = had ? find(flat(a)) : 0;
  if (r && ++so[r->o].hits % 64 == 0) {   // alone again? then go back to fast memory
    struct ent e[MAXE + 1]; int i = r->o, f = rload(&so[i], e); if (!conflict(&so[i], e) && !aliased(i)) { struct ent *m = mine(e, 1); if (m) { promote(i, e); m->fast = 1; } } rsave(f, e);
  }
  c->shl = 0; sh_unlock();
}
// A thread in a system call does not hold up mode changes (safe > 0). To copy
// from a segment without the lock it has to, for that moment.
static int hold(u64 a, u32 n) { int s = self->safe; __atomic_store_n(&self->safe, 0, 5); __atomic_thread_fence(5); if (segs(a, n)) return s; __atomic_store_n(&self->safe, s, 5); return -1; }
static void unhold(int s) { __atomic_store_n(&self->safe, s, 5); }
// Memory for a system call (never under the lock while it runs): a private
// copy if the range is shared; sh_commit stores the bytes that changed.
u8 *memk(cpu *c, u64 a, u32 n, int w) {
  if (!sh_nreg && n <= 4096 && !(a >> 32) && pf[a >> 12] & (w ? Q_WN : Q_RN)) return gbase + a;
  if (!mem_check(c, a, n, w ? P_W : P_R)) return 0; int s = sh_nreg && any(a, n, P_SH); u32 f = mem_span(a, n); if (f && !s) return gbase + f;
  int h = s ? hold(a, n) : -1; if (s && h < 0) sh_lock(); struct shrec *r = rec(c, a, n, w, w); if (h >= 0) unhold(h); else if (s) sh_unlock(); return r->buf;
}
void sh_commit(cpu *c) {
  for (struct shrec *r = c->shrec, *n; r; r = n) {
    n = r->next; if (r->w && memcmp(r->buf, r->twin, r->n)) { int s = sh_nreg, h = s ? hold(r->a, r->n) : -1; if (s && h < 0) sh_lock(); for (u32 k = 0; k < r->n;) { if (r->buf[k] == r->twin[k]) { k++; continue; } u32 j = k; while (j < r->n && r->buf[j] != r->twin[j]) j++; move(r->a + k, r->buf + k, j - k, 1); k = j; } if (h >= 0) unhold(h); else if (s) sh_unlock(); }
    xfree(r);
  }
  c->shrec = 0;
}

// ---- mappings ----
static int addreg(u64 a, u64 len, u64 off, int i) { if (sh_nreg == MAXR) return -1; rg[sh_nreg] = (struct reg){a, len, off, i}; __atomic_thread_fence(5); sh_nreg++; so[i].refs++; return 0; }
static void drop(int i) { if (--so[i].refs) return; leave(i); if (so[i].fd >= 0) close(so[i].fd); if (!so[i].anon) nfile--; so[i].used = 0; }
static void cut(u64 a, u64 len) {   // forget [a, a+len)
  for (int r = 0; r < sh_nreg; r++) {
    struct reg x = rg[r]; if (x.a >= a + len || a >= x.a + x.len) continue; flush(x.o); if (sva) for (u64 p = x.a > a ? x.a : a; p < x.a + x.len && p < a + len; p += 4096) sva[p >> 12] = 0; so[x.o].refs++; rg[r--] = rg[--sh_nreg]; so[x.o].refs--;
    if (x.a < a) addreg(x.a, a - x.a, x.off, x.o); if (x.a + x.len > a + len) addreg(a + len, x.a + x.len - a - len, x.off + a + len - x.a, x.o); drop(x.o);
  }
}
static void cut1(u64 f, u64 len, u64 x) { cut(f, len); }
static void ro1(u64 f, u64 len, u64 x) { for (int r = 0; r < sh_nreg; r++) if (rg[r].a < f + len && f < rg[r].a + rg[r].len && !so[rg[r].o].wr) *(int *)(uintptr_t)x = 0; }
struct syncs { int n, err, fd[16]; u8 o[MAXO]; };
static void sync1(u64 f, u64 len, u64 x) {
  struct syncs *s = (void *)(uintptr_t)x; for (int r = 0; r < sh_nreg; r++) if (rg[r].a < f + len && f < rg[r].a + rg[r].len) {
    int o = rg[r].o; flush(o); if (so[o].coh && !so[o].anon) unload(&so[o]); if (!s || so[o].anon || s->o[o]) continue; s->o[o] = 1;
    int h = s->n < 16 ? highfd(so[o].fd) : -1; if (h >= 0) s->fd[s->n++] = h; else if (fdatasync(so[o].fd) < 0) s->err = errno; }
}
static void each(u64 a, u64 len, void (*f)(u64, u64, u64), u64 x) { if (!sh_nreg || !len) return; sh_lock(); if (a >> 32) { mem_lock(); hi_each(a, len, f, x); mem_unlock(); } else f(a, len, x); sh_unlock(); }
void sh_unmap(u64 a, u64 len) { each(a, (len + 4095) & -4096ull, cut1, 0); }
static i64 mmap1(cpu *c, u64 a, u64 len, int prot, int fl, int fd, i64 off, int high) {
  struct stat s; int anon = !!(fl & 0x20), fixed = !!(fl & (0x10 | 0x100000)), wr = 1, i, isnew = 0; i64 e; if (!len) return -EINVAL; if (len > glimit) return -ENOMEM; len = (len + 4095) & -4096ull;
  if (!anon) { int m = fcntl(fd, F_GETFL); if (m < 0) return -errno; m &= O_ACCMODE; if (m == O_WRONLY || ((prot & 2) && m != O_RDWR)) return -EACCES; wr = m == O_RDWR; if (fstat(fd, &s) < 0) return -errno; if (!S_ISREG(s.st_mode)) return -ENODEV; }
  if ((e = init()) < 0) return e; if (fixed) { if (a & 4095 || a + len > glimit) return a & 4095 ? -EINVAL : -ENOMEM; sh_unmap(a, len); }
  sh_lock();
  for (i = 0; i < MAXO && (anon || !(so[i].used && so[i].fd >= 0 && so[i].dev == s.st_dev && so[i].ino == s.st_ino)); i++) ;
  if (i == MAXO) {
    for (i = 0; i < MAXO && so[i].used; i++) ; if (i == MAXO) { sh_unlock(); return -ENOMEM; } isnew = 1;
    so[i] = (struct obj){.used = 1, .anon = anon, .wr = wr, .coh = !anon, .fd = -1}; if (!anon) { so[i].dev = s.st_dev; so[i].ino = s.st_ino; if ((so[i].fd = highfd(fd)) < 0) { so[i].used = 0; sh_unlock(); return -ENOMEM; } nfile++; }
  } else if (wr && !so[i].wr) { int h = highfd(fd); close(so[i].fd); so[i].fd = h; so[i].wr = 1; }
  mem_lock(); i64 r = high ? a : mem_map_low(a, len, prot, fixed); if (r >= 0) mem_flag(r, len, P_SH | P_COH, 0); mem_unlock();   // nobody gets in before it is filled
  if (!isnew) flush(i);   // the new view is filled from the file
  if (r < 0 || addreg(r, len, anon ? 0 : off, i) < 0) { so[i].refs++; drop(i); sh_unlock(); return r < 0 ? r : -ENOMEM; }
  if (!anon) { if (!so[i].coh) load(i, find(r) - rg); join(i); }
  mem_lock(); mem_flag(r, len, so[i].coh ? P_COH : 0, P_COH); mem_unlock(); sh_unlock(); return r;
}
i64 sh_mmap(cpu *c, u64 a, u64 len, int prot, int fl, int fd, i64 off) {
  if (!(fl & 0x10) || !(a >> 32)) return mmap1(c, a, len, prot, fl, fd, off, 0);
  if (a & 4095 || !len) return -EINVAL; len = (len + 4095) & -4096ull; sh_unmap(a, len); mem_lock(); i64 r = mem_map(a, len, prot, 1); mem_unlock(); if (r < 0) return r;
  for (u64 k = 0, n; k < len; k += n) {   // one region per chunk, filled at once
    n = 65536 - ((a + k) & 65535); if (n > len - k) n = len - k; mem_lock(); u32 f = hi_force(a + k); mem_unlock(); r = f ? mmap1(c, f, n, prot, fl, fd, off + k, 1) : -ENOMEM; if (r < 0) { sh_unmap(a, len); mem_lock(); mem_unmap(a, len); mem_unlock(); return r; } }
  return a;
}
i64 sh_mremap(cpu *c, u64 a, u64 old, u64 len, int fl) {   // a is a shared page
  old = (old + 4095) & -4096ull; len = (len + 4095) & -4096ull; if (fl & ~1 || !old || !len) return -EINVAL; if (a >> 32) { klog("mremap of shared memory above 4 GiB not supported\n"); return -ENOMEM; } if (len <= old) { if (len < old) { sh_unmap(a + len, old - len); mem_lock(); mem_unmap(a + len, old - len); mem_unlock(); } return a; }
  if (!(fl & 1)) return -ENOMEM; sh_lock(); struct reg *q = find(a); if (!q || a + old > q->a + q->len) { sh_unlock(); return -EFAULT; } int i = q->o; u64 off = q->off + a - q->a; int prot = pp[a >> 12] & 7;
  if (!so[i].coh) setmode(i, 1), thr_quiesce(), so[i].coh = 0;
  if (so[i].anon && so[i].fd >= 0 && fsize(&so[i]) < off + len) ftruncate(so[i].fd, off + len);
  mem_lock(); i64 r = mem_map_low(0, len, prot, 0); if (r >= 0) mem_flag(r, len, P_SH | P_COH, 0); mem_unlock();
  if (r >= 0) { if (!so[i].coh) { flush(i); if (so[i].fd >= 0) rd(so[i].fd, gbase + r, len, off); memcpy(gbase + r, gbase + a, old); } addreg(r, len, off, i); cut(a, old); mem_lock(); mem_unmap(a, old); mem_unlock(); }
  setmode(i, so[i].coh); if (so[i].coh) attach(i); sh_unlock(); return r;
}
int sh_canwrite(u64 a, u64 len) { int ok = 1; each(a, len, ro1, (uintptr_t)&ok); return ok; }
// msync: put the changes into the file and, with MS_SYNC, the file on the disk.
i64 sh_sync(u64 a, u64 len, int disk) {
  struct syncs s; if (!disk) { each(a, len, sync1, 0); return 0; } memset(&s, 0, sizeof s); each(a, len, sync1, (uintptr_t)&s);
  for (int k = 0; k < s.n; k++) { if (fdatasync(s.fd[k]) < 0) s.err = errno; close(s.fd[k]); } return s.err ? -EIO : 0;   // not under the lock: disks are slow
}
// read(), write() and friends on a file that is mapped here in fast mode or is
// in a segment, whoever maps it. After a write: n bytes at off are new.
void sh_file(int fd, int after, u64 off, u64 n) {
  struct stat s; if ((!nfile && !sh_files) || fstat(fd, &s) < 0 || !S_ISREG(s.st_mode)) return; if (sh_files && init() < 0) return; int seen = 0; sh_lock();
  for (int i = 0; i < MAXO; i++) if (so[i].used && !so[i].anon && so[i].dev == s.st_dev && so[i].ino == s.st_ino) { seen = 1; if (so[i].coh) { if (!after) unload(&so[i]); else reload(&so[i], off, n); } else if (!after) flush(i); else for (int r = 0; r < sh_nreg; r++) if (rg[r].o == i) load(i, r); }
  if (!seen && s.st_dev == shmdev) {
    struct obj o = {.wr = 1, .dev = s.st_dev, .ino = s.st_ino}; char b[80]; snprintf(b, sizeof b, DIR "/r-%llx-%llx", o.dev, o.ino); int f = open(b, O_RDONLY | O_CLOEXEC); struct ent h;
    if (f >= 0) { if (pread(f, &h, sizeof h, sizeof h * MAXE) == sizeof h && h.pid > 1) { o.dir = h.pid; snprintf(b, sizeof b, "/proc/self/fd/%d", fd); if ((o.fd = open(b, O_RDWR | O_CLOEXEC)) >= 0) { if (after) reload(&o, off, n); else unload(&o); close(o.fd); } } close(f); }
  }
  sh_unlock();
}

// ---- process life cycle ----
void sh_prefork(void) {   // the child is about to become a second user of everything; leaves the lock held
  sh_lock(); kx_lock(&al);
  for (int i = 0; i < MAXO; i++) if (so[i].used) {
    struct obj *o = &so[i]; kx_unlock(&al);
    if (o->fd < 0) {   // anonymous memory gets its file now
      static u32 seq; char b[80]; u64 top = 0; for (int r = 0; r < sh_nreg; r++) if (rg[r].o == i && rg[r].off + rg[r].len > top) top = rg[r].off + rg[r].len;
      snprintf(b, sizeof b, DIR "/m-%d-%u", getpid(), seq++); o->fd = openhigh(b, O_RDWR | O_CREAT | O_EXCL); struct stat s; if (o->fd < 0 || ftruncate(o->fd, top) < 0 || fstat(o->fd, &s) < 0) klog("shared memory: %s\n", strerror(errno)); unlink(b); o->dev = s.st_dev; o->ino = s.st_ino;
    }
    struct ent e[MAXE + 1]; int f = rload(o, e); struct ent *m = mine(e, 1); if (m) m->wr = o->wr;
    for (int k = 0; k < MAXE; k++) if (!e[k].live) { e[k] = (struct ent){.ppid = getpid(), .live = 1, .wr = o->wr}; break; }
    if (conflict(o, e)) { int was = o->coh; demote(i, e); if (was) attach(i); } if (m) m->fast = !o->coh; rsave(f, e); kx_lock(&al);
  }
}
void sh_postfork(int ok) {
  kx_unlock(&al); if (!ok) for (int i = 0; i < MAXO; i++) if (so[i].used) { struct ent e[MAXE + 1]; int f = rload(&so[i], e); for (int k = 0; k < MAXE; k++) if (e[k].live && !e[k].pid && e[k].ppid == getpid()) { e[k].live = 0; break; } rsave(f, e); }
  sh_unlock();
}
void sh_child(cpu *c) {
  sl = al = 0; c->shl = 0; c->shf = c->shn = 0; c->shrec = 0; c->dsig = 0; self->safe = 1; self->fwait = 0; sh_req = 0; if (lockfd < 0) return;
  close(lockfd); lockfd = openhigh(DIR "/lock", O_RDWR | O_CREAT); if (!sh_nreg) return; sh_lock();   // file locks belong to the open file, which was the parent's
  for (int i = 0; i < MAXO; i++) if (so[i].used) { struct ent e[MAXE + 1]; int f = rload(&so[i], e), k; for (k = 0; k < MAXE; k++) if (e[k].live && !e[k].pid && e[k].ppid == getppid()) { e[k].pid = getpid(); e[k].fast = !so[i].coh; break; } rsave(f, e); if (k == MAXE) join(i); }
  sh_unlock();
}
void sh_leave(void) { if (!sh_nreg) return; sh_lock(); for (int i = 0; i < MAXO; i++) if (so[i].used) leave(i); sh_unlock(); }   // exit, exec, fatal signal
void sh_rejoin(void) { if (!sh_nreg) return; sh_lock(); for (int i = 0; i < MAXO; i++) if (so[i].used && so[i].fd >= 0) join(i); sh_unlock(); }   // exec failed

// ---- futexes on shared pages ----
// Coherent: waiters are entries in one file, in arrival order; a waker marks
// them and sends KX_SIG, which ends the sleep on the thread's own word.
static int wload(struct waiter **w) { struct stat s; fstat(wfd, &s); int n = s.st_size / sizeof **w; *w = xalloc((n + 1) * sizeof **w); pread(wfd, *w, n * sizeof **w, 0); return n; }
static void wsave(struct waiter *w, int k) { pwrite(wfd, &w[k], sizeof *w, (u64)k * sizeof *w); }
static u32 word(u64 f) { u32 v; struct reg *r = find(f); if (pp[f >> 12] & P_COH && r) oread(&so[r->o], (u8 *)&v, 4, r->off + f - r->a); else v = __atomic_load_n((u32 *)(gbase + f), 5); return v; }
static int wake(struct obj *o, u64 off, u32 max, u32 bits) {
  struct waiter *w; int n = wload(&w), got = 0;
  while ((u32)got < max) { int b = -1; for (int k = 0; k < n; k++) if (w[k].state == 1 && w[k].dev == o->dev && w[k].ino == o->ino && w[k].off == off && (w[k].bits & bits) && (b < 0 || w[k].seq < w[b].seq)) b = k;
    if (b < 0) break; w[b].state = 2; if (syscall(SYS_tgkill, w[b].pid, w[b].tid, KX_SIG) < 0) w[b].state = 0; else got++; wsave(w, b); }
  xfree(w); return got;
}
static i64 mono(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ll + t.tv_nsec; }
int sh_is(u64 a) { return sh_nreg && !(a >> 47) && pp[flat(a) >> 12] & P_SH; }
i64 sh_futex(cpu *c, u64 a, int op, u32 val, const i64 *ts, u32 val2, u64 a2, u32 val3) {
  int o = op & 0x7f, rt = op & 0x100; u32 bits = o == 9 || o == 10 ? val3 : ~0u; if (!bits) return -EINVAL; if (!mem_check(c, a, 4, P_R)) { c->sig = 0; return -EFAULT; }
  a = flat(a); a2 = a2 >> 47 ? 0 : flat(a2);
  sh_lock(); struct reg *r = find(a); struct obj *q = &so[r->o]; u64 off = r->off + a - r->a; u32 *h = (u32 *)(gbase + a);
  if (o == 0 || o == 9) {
    if (word(a) != val) { sh_unlock(); return -EAGAIN; }
    i64 end = -1; if (ts) { i64 t = ts[0] > 4000000000ll ? 4000000000000000000ll : ts[0] * 1000000000 + ts[1]; if (o == 0) end = mono() + t; else if (!rt) end = t; else { struct timespec n; clock_gettime(CLOCK_REALTIME, &n); end = mono() + t - (n.tv_sec * 1000000000ll + n.tv_nsec); } }
    thr *t = self;
    if (!q->coh) {
      __atomic_store_n(&t->fwait, (uintptr_t)h, 5); sh_unlock(); i64 abs[2] = {end / 1000000000, end % 1000000000};
      long z = kx_futex(h, 9 | 128, val, end < 0 ? 0 : abs, 0, bits), e = errno;
      __atomic_store_n(&t->fwait, 0, 5); return z < 0 ? -e : 0;
    }
    struct waiter *w, x = {q->dev, q->ino, off, 0, getpid(), syscall(SYS_gettid), 1, bits}; int n = wload(&w), k = n; for (int j = n - 1; j >= 0; j--) { if (!w[j].state) k = j; else { if (kill(w[j].pid, 0) < 0 && errno == ESRCH) { w[j].state = 0; wsave(w, j); k = j; } if (w[j].seq >= x.seq) x.seq = w[j].seq + 1; } }
    xfree(w); pwrite(wfd, &x, sizeof x, (u64)k * sizeof x); i64 res;
    for (;;) {
      t->wk = 0; pread(wfd, &x, sizeof x, (u64)k * sizeof x); i64 left = end < 0 ? 1 : end - mono(); int s = 0; for (int j = 1; j <= 64; j++) if (t->pend[j].on && !(c->sigmask >> (j - 1) & 1)) s = 1;
      res = x.state == 2 ? 0 : left <= 0 ? -ETIMEDOUT : s ? -EINTR : 1; if (res <= 0) { x.state = 0; pwrite(wfd, &x, sizeof x, (u64)k * sizeof x); break; }
      sh_unlock(); sh_service(); i64 rel[2] = {left / 1000000000, left % 1000000000}; kx_futex((void *)&t->wk, 128, 0, end < 0 ? 0 : rel, 0, 0); sh_lock();
    }
    sh_unlock(); return res;
  }
  if (o == 1 || o == 10) { i64 n = q->coh ? wake(q, off, val, bits) : kx_futex(h, 138, val, 0, 0, bits); sh_unlock(); return n; }
  if (o == 3 || o == 4) {
    if (o == 4 && word(a) != val3) { sh_unlock(); return -EAGAIN; }
    struct reg *s = a2 && pp[a2 >> 12] & P_SH ? find(a2) : 0; i64 n;
    if (!q->coh) n = s && !so[s->o].coh ? kx_futex(h, o | 128, val, (void *)(uintptr_t)val2, gbase + a2, val3) : kx_futex(h, 129, 0x7fffffff, 0, 0, 0);
    else { n = wake(q, off, val, ~0u); if (s && so[s->o].coh) { struct waiter *w; int m = wload(&w); for (u32 j = 0; j < val2; j++) { int b = -1; for (int k = 0; k < m; k++) if (w[k].state == 1 && w[k].dev == q->dev && w[k].ino == q->ino && w[k].off == off && (b < 0 || w[k].seq < w[b].seq)) b = k; if (b < 0) break; w[b].dev = so[s->o].dev; w[b].ino = so[s->o].ino; w[b].off = s->off + a2 - s->a; wsave(w, b); n++; } xfree(w); } else n += wake(q, off, 0x7fffffff, ~0u); }
    sh_unlock(); return n < 0 ? -errno : n;
  }
  sh_unlock(); klog("futex operation %d on shared memory not supported\n", o); return -ENOSYS;
}
