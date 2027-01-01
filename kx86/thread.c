// Guest threads, fork and host locks.
//
// A guest thread is a kernel thread with its own wasm instance. Linear memory
// is shared, function tables are not, so translations (table slots) belong to
// one thread: `thr` carries that thread's CPU, region table and decode cache.
// All guest state is in `thr`, so fork needs no asyncify: the child starts in
// fork_entry on a fresh stack and continues from the copied `thr`.
#include "kx.h"
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
#define MAXTHR 1024
#define STACK (1u << 20)
int mt; thr T0; _Thread_local thr *self;
static thr *all[MAXTHR]; static int nall; static volatile int ml, jl;

__asm__(".globaltype __stack_pointer, i32\n.globaltype __tls_base, i32\n");
static inline u32 get_sp(void) { u32 p; __asm__ volatile("global.get __stack_pointer\n local.set %0" : "=r"(p)); return p; }
static inline u32 get_tls(void) { u32 p; __asm__ volatile("global.get __tls_base\n local.set %0" : "=r"(p)); return p; }
#define SET_SP(p) __asm__ volatile("local.get %0\n global.set __stack_pointer" ::"r"(p))
#define SET_TLS(p) __asm__ volatile("local.get %0\n global.set __tls_base" ::"r"(p))
extern void __wasm_init_tls(void *);
__attribute__((import_module("linux"), import_name("get_thread_area"))) char *host_tp(void);

// ---- locks: kernel futexes, never memory.atomic.wait, which would stop the virtual CPU ----
long kx_futex(void *p, int op, u32 v, const i64 *ts, void *p2, u32 v3) {
  static int old; if (!old) { long r = syscall(SYS_futex_time64, p, op, v, ts, p2, v3); if (r >= 0 || errno != ENOSYS) return r; old = 1; }
  int o = op & 0x7f; i32 t[2]; if (ts && (o == 0 || o == 9)) { t[0] = ts[0] > 0x7fffffff ? 0x7fffffff : ts[0]; t[1] = ts[1]; ts = (void *)t; }
  return syscall(SYS_futex, p, op, v, ts, p2, v3);
}
void kx_lock(volatile int *l) { int z = 0; if (!mt || __atomic_compare_exchange_n(l, &z, 1, 0, 5, 5)) return; while (__atomic_exchange_n(l, 2, 5)) kx_futex((void *)l, 128, 2, 0, 0, 0); }
void kx_unlock(volatile int *l) { if (mt && __atomic_exchange_n(l, 0, 5) == 2) { int e = errno; kx_futex((void *)l, 129, 1, 0, 0, 0); errno = e; } }
void mem_lock(void) { kx_lock(&ml); } void mem_unlock(void) { kx_unlock(&ml); }
void jit_lock(void) { kx_lock(&jl); } void jit_unlock(void) { kx_unlock(&jl); }

static void block_signals(void) { u32 m[2] = {~0u, ~0u}; syscall(SYS_rt_sigprocmask, 2, m, 0, 8); }
void host_mask(cpu *c) { u32 m[2] = {c->sigmask, c->sigmask >> 32 & ~(1u << (KX_SIG - 33))}; syscall(SYS_rt_sigprocmask, 2, m, 0, 8); }
static void put32(cpu *c, u64 a, u32 v) { u8 *p = memk(c, a, 4, 1); if (p) memcpy(p, &v, 4); else c->sig = 0; }

void thread_init(void) { self = &T0; T0.alive = 1; T0.tid = syscall(SYS_gettid); T0.stack_top = get_sp() & -16u; T0.c.alt_flags = 2; }

// The child must not touch its stack or thread-locals before both are set up.
__attribute__((noinline)) static void thread_main(thr *t) {
  self = t; host_mask(&t->c);
  int tid = t->tid = syscall(SYS_gettid); if (t->ptid) put32(&t->c, t->ptid, tid); if (t->ctid) put32(&t->c, t->ctid, tid);
  sh_commit(&t->c); t->safe = 0; __atomic_thread_fence(5); run(&t->c);
}
static int thread_entry(void *a) { thr *t = a; SET_SP(t->stack_top); __wasm_init_tls(t->tls); thread_main(t); return 0; }

// Wait until no other thread can still be using a pointer it checked earlier:
// each is in a system call (which uses private copies) or passed the dispatcher.
void thr_quiesce(void) {
  for (int k = -1; k < nall; k++) {
    thr *t = k < 0 ? &T0 : all[k]; if (t == self || !t->alive) continue; u32 e = t->epoch; t->c.sig_pending = 1;
    while (t->alive && !t->safe && t->epoch == e) { i64 z[2] = {0, 100000}; int w = 0; kx_futex(&w, 128, 0, z, 0, 0); }
  }
  __atomic_thread_fence(5);
}
void thr_wake_range(u8 *p, u64 n) {
  for (int k = -1; k < nall; k++) { thr *t = k < 0 ? &T0 : all[k]; u32 f; while (t->alive && (f = t->fwait) - (uintptr_t)p < n) { kx_futex((void *)(uintptr_t)f, 129, 0x7fffffff, 0, 0, 0); i64 z[2] = {0, 100000}; int w = 0; kx_futex(&w, 128, 0, z, 0, 0); } }
}
// ---- regions by page ----
void region_install(cpu *c, u64 ip, u32 fn, const u32 *pages, int n) {   // mem_lock held
  thr *t = THR(c); u32 h = HASH(ip);
  if (t->pn + n > t->pcap) {
    u32 cap = t->pcap ? t->pcap * 2 : 8192; i64 a = cap > 1 << 20 ? -1 : mem_map_low(0, (u64)cap * sizeof(struct pnode), 0, 0);
    if (a < 0) { memset(t->ht, 0, sizeof t->ht); memset(t->vt, 0, sizeof t->vt); memset(t->phead, 0, sizeof t->phead); t->pn = 0; if (!t->pcap) return; }   // start over
    else { struct pnode *q = (struct pnode *)(gbase + a), *old = t->pool; u32 oc = t->pcap; if (!t->pn) t->pn = 1; if (oc) memcpy(q, old, oc * sizeof *q); t->pool = q; t->pcap = cap; if (oc) mem_unmap((u8 *)old - gbase, (u64)oc * sizeof *q); }
  }
  if (!t->pn) t->pn = 1;
  for (int k = 0; k < n; k++) { u32 b = pages[k] & (PH - 1); t->pool[t->pn] = (struct pnode){t->phead[b], pages[k], h}; t->phead[b] = t->pn++; }
  if (t->ht[h].fn && t->ht[h].ip != ip && t->ht[h].ip != ~0ull && t->ht[h].gen == code_gen) { t->vt[h] = t->ht[h]; t->vhits[h] = t->hits[h]; }
  t->ht[h].ip = ~0ull; t->hits[h] = 0; t->ht[h].fn = fn; t->ht[h].gen = code_gen; t->ht[h].ip = ip;
}
void region_swap(cpu *c, u32 h) {   // under the lock: thr_drop_page may be clearing both
  thr *t = THR(c); mem_lock(); hent a = t->ht[h]; u32 n = t->hits[h]; t->ht[h] = t->vt[h]; t->hits[h] = t->vhits[h]; t->vt[h] = a; t->vhits[h] = n; mem_unlock();
}
void thr_drop_page(u64 page) {   // mem_lock held. Only ip is cleared: another thread may be between its test and its jump.
  for (int k = -1; k < nall; k++) {
    thr *t = k < 0 ? &T0 : all[k]; if (!t->alive) continue; u32 *q = &t->phead[page & (PH - 1)];
    while (*q) { struct pnode *e = &t->pool[*q]; if (e->page == page) { __atomic_store_n(&t->ht[e->h].ip, ~0ull, 5); __atomic_store_n(&t->vt[e->h].ip, ~0ull, 5); *q = e->next; } else q = &e->next; }
  }
}
void thr_forget_groups(void) { for (int k = -1; k < nall; k++) { thr *t = k < 0 ? &T0 : all[k]; memset(t->grp, 0, sizeof t->grp); } }
static thr *thr_alloc(void) {   // under mem_lock; blocks live in the guest arena, inaccessible to the guest
  for (int k = 0; k < nall; k++) if (!__atomic_load_n(&all[k]->alive, 5)) { struct pnode *p = all[k]->pool; u32 n = all[k]->pcap; memset(all[k], 0, sizeof(thr)); all[k]->pool = p; all[k]->pcap = n; return all[k]; }
  if (nall == MAXTHR) return 0; i64 a = mem_map_low(0, sizeof(thr) + STACK, 0, 0); if (a < 0) return 0;
  return all[nall++] = (thr *)(gbase + a);
}
static i64 new_thread(cpu *c, u64 fl, u64 sp, u64 ptid, u64 ctid, u64 tls) {
  if (!mt) { mt = 1; jit_variant(1); }   // retranslate with ordered memory accesses
  mem_lock(); thr *t = thr_alloc(); if (t) t->alive = 1; mem_unlock(); if (!t) return -EAGAIN;
  t->c = *c; t->c.r[RAX] = 0; t->c.r[RSP] = sp; if (fl & 0x80000) t->c.fs = tls;
  t->safe = 1; t->c.shf = t->c.shn = 0; t->c.scr = ((u32)(t->scratch - gbase) + 4095) & -4096u; t->c.shrec = 0; t->c.shl = 0; t->c.sig = 0; t->c.sig_pending = 0; t->c.alt_sp = t->c.alt_size = 0; t->c.alt_flags = 2; t->c.suspended = 0; t->c.clear_tid = fl & 0x200000 ? ctid : 0;
  t->ptid = fl & 0x100000 ? ptid : 0; t->ctid = fl & 0x1000000 ? ctid : 0;
  t->stack_top = ((u32)(uintptr_t)t + sizeof(thr) + STACK) & -16u;
  memcpy(t->tp, host_tp(), sizeof t->tp); *(u32 *)t->tp = (u32)(uintptr_t)t->tp;   // musl's struct pthread: self pointer, errno
  block_signals();
  int tid = syscall(SYS_clone, thread_entry, t, 0x2D0F00, 0, &t->alive, t->tp), e = errno;
  host_mask(c); if (tid < 0) { t->alive = 0; return -e; }
  if (t->ptid) put32(c, ptid, tid); return tid;
}

// A child process for plain C code: fn runs on a copy of everything, then exits.
static struct { void (*fn)(void); u32 tls; } child; static char child_stack[65536] __attribute__((aligned(16)));
__attribute__((noinline)) static void proc_main(void) { child.fn(); _exit(0); }
static int proc_entry(void *a) { SET_SP(child_stack + sizeof child_stack); SET_TLS(child.tls); proc_main(); return 0; }
int proc_start(void (*fn)(void)) { child.fn = fn; child.tls = get_tls(); return syscall(SYS_clone, proc_entry, 0, SIGCHLD, 0, 0, 0); }
__attribute__((noinline)) static void fork_main(thr *t) {
  cpu *c = &t->c; ml = jl = 0; mt = 0; self = t; sh_child(c); cache_child();
  for (int k = 0; k < nall; k++) if (all[k] != t) all[k]->alive = 0; if (t != &T0) T0.alive = 0;
  memset(t->pend, 0, sizeof t->pend); c->sig_pending = 0; jit_reset(c); t->robust = 0; c->r[RAX] = 0; t->tid = syscall(SYS_gettid);
  host_mask(c); if (t->ctid) put32(c, t->ctid, syscall(SYS_gettid));
  sh_commit(c); t->safe = 0; run(c);
}
static int fork_entry(void *a) { thr *t = a; SET_SP(t->stack_top); SET_TLS(t->tls_base); fork_main(t); return 0; }

i64 sys_clone(cpu *c, u64 fl, u64 sp, u64 ptid, u64 ctid, u64 tls) {
  if (fl & 0x10000) { if ((fl & 0x10900) != 0x10900) return -EINVAL; return new_thread(c, fl, sp, ptid, ctid, tls); }
  if ((fl & ~0xffull) & ~(u64)(0x100 | 0x4000 | 0x200000 | 0x1000000 | 0x100000 | 0x80000)) { klog("clone flags %llx not supported\n", fl); return -ENOSYS; }
  if ((fl & 0x100) && !(fl & 0x4000)) { klog("clone: shared memory without a thread is not supported\n"); return -ENOSYS; }
  // vfork's shared memory is approximated by a copy.
  thr *t = THR(c); u64 rsp = c->r[RSP], ct = c->clear_tid, fs = c->fs;
  if (sp) c->r[RSP] = sp; c->clear_tid = fl & 0x200000 ? ctid : 0; t->ctid = fl & 0x1000000 ? ctid : 0; if (fl & 0x80000) c->fs = tls;
  t->tls_base = get_tls(); int sh = sh_nreg; if (sh) sh_prefork(); jit_lock(); mem_lock(); block_signals();
  int pid = syscall(SYS_clone, fork_entry, t, (int)(fl & 0xff), 0, 0, 0), e = errno;
  host_mask(c); mem_unlock(); jit_unlock(); if (sh) sh_postfork(pid >= 0); c->r[RSP] = rsp; c->clear_tid = ct; c->fs = fs; t->ctid = 0;
  if (pid < 0) return -e; if (fl & 0x100000) put32(c, ptid, pid); return pid;
}

static void wake1(cpu *c, u64 a) { u8 *p = mem_check(c, a, 4, P_R) ? gbase + flat(a) : 0; if (!p) return; if (sh_is(a)) sh_futex(c, a, 1, 1, 0, 0, 0, 0); else kx_futex(p, 129, 1, 0, 0, 0); }
// Mark the robust mutexes a thread still holds. mem() and sh_end as in an
// instruction, so that the mark is atomic between processes too.
#define PEEK(a, buf, n) ({ u8 *q_ = mem(c, a, n, 0); if (q_) memcpy(buf, q_, n); if (c->shl) sh_end(c, 1); q_ != 0; })
static void robust(cpu *c, thr *t) {
  u32 tid = t->tid; u64 h[3], p;
  if (t->robust && PEEK(t->robust, h, 24)) {   // struct robust_list_head, 64-bit layout
    p = h[0] & ~1ull;
    for (int n = 0; n < 2048; n++) {
      int last = p == t->robust || !p; if (last) { p = h[2] & ~1ull; if (!p) break; }
      u64 fa = p + h[1]; int mark = 0; u8 *f = fa & 3 ? 0 : mem(c, fa, 4, 1);
      if (f) { u32 v = __atomic_load_n((u32 *)f, 5); while ((v & 0x3fffffff) == tid) if (__atomic_compare_exchange_n((u32 *)f, &v, (v & 0x80000000) | 0x40000000, 0, 5, 5)) { mark = 1; break; } }
      if (c->shl) sh_end(c, 1); if (mark) wake1(c, fa);
      if (last || !PEEK(p, &p, 8)) break; p &= ~1ull;
    }
  }
  c->sig = 0; t->robust = 0;
}
void robust_all(cpu *c) { if (c->shrec) sh_commit(c); for (int k = -1; k < nall; k++) { thr *t = k < 0 ? &T0 : all[k]; if (t->alive && !t->gone && t->robust) robust(c, t); } }   // exit_group
void thread_exit(cpu *c, int code) {
  int others = 0; for (int k = -1; k < nall; k++) { thr *t = k < 0 ? &T0 : all[k]; others += t != self && t->alive && !t->gone; }
  thr *t = THR(c); u8 *q;
  if (c->shrec) sh_commit(c); robust(c, t);
  c->sig = 0; if (!mt) jit_stats();
  if (c->clear_tid && (q = mem(c, c->clear_tid, 4, 1))) { __atomic_store_n((u32 *)q, 0, 5); if (c->shl) sh_end(c, 1); wake1(c, c->clear_tid); }
  if (!others) { sh_leave(); cache_exit(); } t->gone = 1; t->safe = 1;
  block_signals(); for (;;) syscall(SYS_exit, code);   // the kernel then clears t->alive
}
