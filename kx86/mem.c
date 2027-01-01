// Flat guest memory: one contiguous host region, a protection byte per page.
#include "kx.h"
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
u8 pp[NPAGES], pf[NPAGES]; u8 *gbase; u64 glimit; volatile u32 code_gen = 1, code_sum, pgen[NPAGES];
static u64 hint, mbase, backed; u32 lot_fork_map[3];   // mmap search start, bottom of the mmap area, bytes of the arena that exist

void code_stale(u64 p) { __atomic_add_fetch(&pgen[p], 1, 5); __atomic_add_fetch(&code_sum, 1, 5); thr_drop_page(p); }
#define refresh mem_refresh
void mem_refresh(u64 lo, u64 hi) {   // recompute fast bits for pages [lo, hi)
  if (lo) lo--;
  for (u64 p = lo; p < hi && p < NPAGES; p++) {
    u8 a = pp[p], n = p + 1 < NPAGES ? pp[p + 1] : 0, q = 0;
    if ((a ^ n) & P_HI) n = 0; if (a & P_COH) a = 0; if (n & P_COH) n = 0;   // shm.c handles every access
    int w = (a & P_W) && !(a & P_CODE), nw = (n & P_W) && !(n & P_CODE);
    if (a & P_R) q |= Q_R; if (w) q |= Q_W;
    if ((a & P_R) && (n & P_R)) q |= Q_RN; if (w && nw) q |= Q_WN;
    if (a & P_HI) q = (p & 15) == 15 ? (q & 3) << 4 : q << 4;   // the next chunk is elsewhere
    pf[p] = q;
  }
}
void mem_init(u64 limit) {
  uintptr_t p = (uintptr_t)sbrk(0);
  if (sbrk((-p) & 65535) == (void *)-1) { klog("no guest memory\n"); _exit(127); }
  u64 room = 0xffff0000u - ((p + 65535) & -65536ul); gbase = (u8 *)((p + 65535) & -65536ul); glimit = limit < room ? limit : room & -65536ull;
}
// The arena grows with the highest mapping. lot_fork_map tells the runtime which of
// its pages fork has to copy: all with a state in pp (mem_map clears what it maps).
static int back(u64 end) {
  if (end <= backed) return 0; u64 to = (end + 0xfffff) & -0x100000ull; if (to > glimit) to = glimit;
  u64 have = (uintptr_t)sbrk(0) - (uintptr_t)gbase;
  if (have > backed) {   // the host allocator took memory past the arena: those pages can never be the guest's
    for (u64 p = backed >> 12; p < (have + 4095) >> 12 && p < NPAGES; p++) pp[p] = P_MAPPED;
    klog("host heap grew into the arena\n"); u64 old = backed; backed = (have + 4095) & -4096ull; if (sbrk(backed - have) == (void *)-1) return -1; if (end > old) return -2;
  }
  if (sbrk(to - backed) == (void *)-1) return -1; backed = to; lot_fork_map[0] = (uintptr_t)gbase; lot_fork_map[2] = (uintptr_t)pp; lot_fork_map[1] = backed; return 0;
}
void mem_layout(u64 mmap_base) { hint = mbase = (mmap_base + 0xfffff) & -0x100000ull; }
int raise_exc(cpu *c, int sig, int code, u64 addr) { c->sig = sig; c->code = code; c->addr = addr; return -1; }

int mem_check(cpu *c, u64 a, u32 n, int need) {
  // Non-canonical addresses raise #GP: SIGSEGV, SI_KERNEL, address 0.
  if ((u64)((i64)(a << 16) >> 16) != a) { c->err = 0; raise_exc(c, SIGSEGV, 128, 0); return 0; }
  for (u64 p = a >> 12; p <= (a + n - 1) >> 12; p++) {
    int v = mem_state(p << 12);
    if (!(v & need)) {
      c->err = 4 | (need == P_W ? 2 : 0) | !!(v & P_MAPPED);
      raise_exc(c, SIGSEGV, v & P_MAPPED ? 2 : 1, p << 12 > a ? p << 12 : a); return 0;
    }
  }
  if (need == P_W)   // a store into a page with decoded/translated code
    for (u64 q = a >> 12; q <= (a + n - 1) >> 12; q++) {
      u32 p = flat(q << 12) >> 12; if (pp[p] & P_CODE) { mem_lock(); if (pp[p] & P_CODE) { code_stale(p); pp[p] &= ~P_CODE; refresh(p, p + 1); } mem_unlock(); } }
  return 1;
}
int mem_state(u64 a) {
  if (a >> 32) { u32 f = hi ? hi_flat(a) : 0; return f ? pp[f >> 12] : hi ? hi_state(a) & ~7 : 0; }   // mapped but without memory: no access, or none left
  int v = pp[a >> 12]; return v & P_HI ? 0 : v;
}
u32 mem_span(u64 a, u64 n) {
  u32 f = flat(a); if (!(a >> 32)) return f; if (!f) return 0; for (u64 k = 4096 - (a & 4095); k < n; k += 4096) if (flat(a + k) != f + k) return 0; return f;
}
u8 *mem_slow(cpu *c, u64 a, u32 n, int need) {
  if (a >> 32 && n <= 4096) { u64 e = __atomic_load_n(&htlb[a >> 16 & (HTLB - 1)], 5); if (e && e >> 20 == a >> 16) { u32 f = ((u32)e << 12) + (u32)(a & 65535); if (pf[f >> 12] & (need == P_W ? Q_WN : Q_RN) << 4) return gbase + f; } }
  if (!mem_check(c, a, n, need)) return 0; u32 f = mem_span(a, n); if (!f) return sh_access(c, a, n, need == P_W);
  if (sh_nreg) for (u32 p = f >> 12; p <= (f + n - 1) >> 12; p++) if (pp[p] & P_COH) return sh_access(c, a, n, need == P_W);
  return gbase + f;
}
void mem_flag(u64 a, u64 len, int set, int clear) { for (u64 p = a >> 12; p < (a + len) >> 12; p++) pp[p] = (pp[p] & ~clear) | set; refresh(a >> 12, (a + len) >> 12); }   // arena addresses
// Called before the bytes are read, so that a later store cannot go unnoticed.
void mem_mark_code(u64 a) { u64 p = flat(a) >> 12; if (p && (pp[p] & (P_CODE | P_X)) == P_X) { mem_lock(); if (pp[p] & P_X) { pp[p] |= P_CODE; refresh(p, p + 1); } mem_unlock(); } }
int mem_any(u64 a, u64 len) { if (a >> 32) return hi_any(a, len); for (u64 p = a >> 12; p < (a + len + 4095) >> 12 && p < NPAGES; p++) if (pp[p]) return 1; return 0; }
void mem_zero(u64 a, u64 len) {   // madvise(MADV_DONTNEED)
  if (a >> 32) { hi_zero(a, len); return; } for (u64 p = a >> 12; p < (a + len) >> 12; p++) if (pp[p] & P_CODE) { code_stale(p); pp[p] &= ~P_CODE; } refresh(a >> 12, (a + len) >> 12); memset(gbase + a, 0, len);
}
int mem_mapped(u64 a, u64 len) {
  if (a >> 32) return a + len >= a && hi_mapped(a, len);
  if (a + len < a || a + len > glimit) return 0;
  for (u64 p = a >> 12; p < (a + len + 4095) >> 12; p++) if ((pp[p] & (P_MAPPED | P_HI)) != P_MAPPED) return 0;
  return 1;
}
static void setp(u64 a, u64 len, int v) {
  u64 lo = a >> 12, hi = (a + len) >> 12;
  for (u64 p = lo; p < hi; p++) { if (pp[p] & P_CODE) code_stale(p); pp[p] = v; }
  refresh(lo, hi);
}
i64 mem_map(u64 want, u64 len, int prot, int fixed) {
  int p = (prot & 7) | (prot & 6 ? P_R : 0); len = (len + 4095) & -4096ull; if (!len) return -22;
  if (fixed && want >> 32) return want & 4095 ? -22 : hi_map(want, len, p);
  if (fixed) { for (u64 q = want >> 12; q < (want + len) >> 12 && q < NPAGES; q++) if (pp[q] & P_HI) { klog("address %llx is in use behind a high address\n", q << 12); return -12; } return mem_map_low(want, len, prot, 1); }
  // Huge mappings go up there. Any high mapping makes all translated code carry
  // the lookup (npm -v: 12 s instead of 8.5), so programs that fit stay low. Once
  // that price is paid, large reservations go up too, where they cost no memory.
  i64 r = len < (p || !hi ? 1ull << 30 : 32ull << 20) ? mem_map_low(want >> 32 ? 0 : want, len, prot, 0) : -12; if (r >= 0) return r;
  r = hi_place(want, len); return r < 0 ? r : hi_map(r, len, p);
}
i64 mem_map_low(u64 want, u64 len, int prot, int fixed) {
  len = (len + 4095) & -4096ull;
  if (!len) return -22; if (len > glimit) return -12;
  if (want & 4095) { if (fixed) return -22; want &= -4096ull; }
  if (fixed) { if (want + len > glimit || want + len < want) return -12; }
  else {
    int bad = !want || want + len > glimit;
    for (u64 p = want >> 12; !bad && p < (want + len) >> 12; p++) bad = pp[p] & (P_MAPPED | P_HI);
    if (bad) {
      u64 need = len >> 12, run = 0, p; int pass = 0;
    again:
      for (run = 0, p = pass ? mbase >> 12 : hint >> 12; p < glimit >> 12; p++) {
        run = pp[p] & (P_MAPPED | P_HI) ? 0 : run + 1; if (run == need) break;
      }
      if (run != need) { if (!pass++) goto again; return -12; }
      want = (p + 1 - need) << 12; hint = want + len;
    }
  }
  u64 fresh = backed; int e = back(want + len);   // new memory is already zero
  if (e) return e == -2 && !fixed ? mem_map_low(0, len, prot, 0) : -12;
  if (want < fresh) memset(gbase + want, 0, want + len < fresh ? len : fresh - want);
  setp(want, len, P_MAPPED | (prot & 7) | (prot & 6 ? P_R : 0));   // x86: W or X implies R
  return want;
}
i64 mem_protect(u64 a, u64 len, int prot) {
  len = (len + 4095) & -4096ull;
  if (a & 4095) return -22; if (len && !mem_mapped(a, len)) return -12;
  int v = P_MAPPED | (prot & 7) | (prot & 6 ? P_R : 0); if (a >> 32) return len ? hi_protect(a, len, v & 7) : 0;
  for (u64 p = a >> 12; p < (a + len) >> 12; p++) {   // code that stays executable and unchanged stays translated
    u8 o = pp[p]; int keep = o & P_CODE && v & P_X; if (o & P_CODE && !keep) code_stale(p); pp[p] = v | (o & (P_SH | P_COH)) | (keep ? P_CODE : 0);
  }
  refresh(a >> 12, (a + len) >> 12);
  return 0;
}
i64 mem_unmap(u64 a, u64 len) {
  if (a & 4095 || !len) return -22; len = (len + 4095) & -4096ull;
  if (a >> 32) return hi_unmap(a, len); if (a >= glimit) return 0; if (a + len > glimit) len = glimit - a;
  if (hi) { for (u64 p = a; p < a + len; p += 4096) if (!(pp[p >> 12] & P_HI)) setp(p, 4096, 0); } else setp(a, len, 0); if (a < hint && a >= mbase) hint = a; return 0;
}
