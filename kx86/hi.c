// Guest addresses above 4 GiB.
//
// The arena is flat and ends below 4 GiB, but programs reserve far more address
// space than they use. Ranges up there are bookkeeping only (a sorted list).
// When a page is first touched, its 64 KiB chunk gets 16 consecutive arena
// pages (P_HI), which then carry protection and code marks like any other page.
// htlb caches chunk -> arena page in one 64-bit word, so lookups need no lock;
// translated code reads it directly. Low addresses never come here.
//
// "flat" below means an arena offset: what a low guest address is already.
#include "kx.h"
#include <string.h>
#define CP 16                    // pages per chunk
#define TOP 0x7ffffffff000ull
struct vma { u64 a, e; u32 prot; };
int hi; u64 htlb[HTLB]; static struct vma *v; static u32 nv, cv; static u64 place = 0x7e0000000000ull;
static u32 head[65536], next[65536], vch[65536], freec, used;   // chunks by arena chunk number; vch = virtual chunk number
#define HH(c) ((u32)(c) * 2654435761u >> 16)

static u32 at(u64 a) { u32 l = 0, r = nv; while (l < r) { u32 m = (l + r) / 2; if (v[m].e > a) r = m; else l = m + 1; } return l; }   // first range ending above a
static int perm(u64 a) { u32 k = at(a); return k < nv && v[k].a <= a ? P_MAPPED | v[k].prot : 0; }
static int room(void) {
  if (nv + 2 < cv) return 0; u32 n = cv ? cv * 2 : 2048; i64 a = mem_map_low(0, (u64)n * sizeof *v, 0, 0); if (a < 0) return -12;
  if (nv) memcpy(gbase + a, v, nv * sizeof *v); struct vma *o = v; u32 oc = cv; v = (struct vma *)(gbase + a); cv = n; if (oc) mem_unmap((u8 *)o - gbase, (u64)oc * sizeof *v); return 0;
}
static void put(u32 k, u64 a, u64 e, u32 p) { memmove(v + k + 1, v + k, (nv - k) * sizeof *v); v[k] = (struct vma){a, e, p}; nv++; }
static int set(u64 a, u64 e, int prot) {   // prot < 0: unmap
  if (room() < 0) return -12; u32 k = at(a);
  if (k < nv && v[k].a < a) { if (v[k].e > e) { put(k + 1, e, v[k].e, v[k].prot); } v[k].e = a; k++; }
  u32 j = k; while (j < nv && v[j].e <= e) j++; if (j > k) { memmove(v + k, v + j, (nv - j) * sizeof *v); nv -= j - k; }
  if (k < nv && v[k].a < e) v[k].a = e;
  if (prot >= 0) {
    if (k && v[k - 1].e == a && v[k - 1].prot == prot) { v[k - 1].e = e; if (k < nv && v[k].a == e && v[k].prot == prot) { v[k - 1].e = v[k].e; memmove(v + k, v + k + 1, (nv - k - 1) * sizeof *v); nv--; } }
    else if (k < nv && v[k].a == e && v[k].prot == prot) v[k].a = a; else put(k, a, e, prot);
  }
  return 0;
}

static u32 look(u64 c) { u32 f = head[HH(c)]; while (f && vch[f] != (u32)c) f = next[f]; return f; }
static void release(u32 f) {   // the chunk's memory goes back to the pool
  u32 c = vch[f], *q = &head[HH(c)]; while (*q != f) q = &next[*q]; *q = next[f]; u64 *t = &htlb[c & (HTLB - 1)]; if (*t >> 20 == c) __atomic_store_n(t, 0, 5);
  int code = 0; for (u32 p = f * CP; p < f * CP + CP; p++) { code |= pp[p] & P_CODE; pp[p] = P_MAPPED | P_HI; } mem_refresh(f * CP, f * CP + CP);
  if (code) __atomic_add_fetch(&code_gen, 1, 5);   // another chunk may appear at this address with equal page counters
  next[f] = freec; freec = f; used--;
}
static u32 take(void) {
  if (!freec) {
    i64 a = mem_map_low(0, CP * 65536 + 61440, 0, 0); if (a < 0) { a = mem_map_low(0, 65536 + 61440, 0, 0); if (a < 0) { klog("out of memory behind high addresses (%u chunks in use); raise KX86_MEM\n", used); return 0; } }
    u64 n = a + CP * 65536 + 61440 <= glimit && mem_mapped(a, CP * 65536 + 61440) ? CP : 1, lo = (a + 65535) & -65536ull, hiend = lo + n * 65536, end = a + n * 65536 + 61440;
    if (lo > a) mem_unmap(a, lo - a); if (end > hiend) mem_unmap(hiend, end - hiend);
    for (u32 k = n; k--;) { u32 f = (lo >> 16) + k; for (u32 p = f * CP; p < f * CP + CP; p++) pp[p] = P_MAPPED | P_HI; next[f] = freec; freec = f; }
  }
  u32 f = freec; freec = next[f]; used++; memset(gbase + ((u64)f << 16), 0, 65536); return f;
}
static u32 fill(u64 a, int force) {   // mem_lock held: arena address of a, or 0
  u64 c = a >> 16; if (a >= TOP) return 0; u32 f = look(c);
  if (!f) {
    if (!force && !(perm(a) & 7)) return 0; if (!(f = take())) return 0; vch[f] = c; next[f] = head[HH(c)]; head[HH(c)] = f;
    for (u32 k = 0; k < CP; k++) pp[f * CP + k] = P_HI | perm((c << 16) + k * 4096); mem_refresh(f * CP, f * CP + CP);
  }
  __atomic_store_n(&htlb[c & (HTLB - 1)], c << 20 | f * CP, 5); return (f << 16) + (a & 65535);
}
u32 hi_miss(u64 a) { mem_lock(); u32 f = fill(a, 0); mem_unlock(); return f; }
u32 hi_force(u64 a) { return fill(a, 1); }
int hi_perm(u64 a) { return perm(a); }   // mem_lock held
u32 flat_l(u64 a) { return a >> 32 ? look(a >> 16) ? fill(a, 0) : 0 : a; }   // mem_lock held; does not add memory
int hi_state(u64 a) { mem_lock(); int p = perm(a); mem_unlock(); return p; }

// Call f(arena address, length, arg) for every materialized piece of a range.
void hi_each(u64 a, u64 len, void (*f)(u64, u64, u64), u64 arg) {
  u64 e = a + len;
  if (len >> 16 < 4096) { for (u64 c = a >> 16; c <= (e - 1) >> 16; c++) { u32 k = look(c); if (!k) continue; u64 s = c << 16, x = s < a ? a : s, y = s + 65536 > e ? e : s + 65536; f(((u64)k << 16) + x - s, y - x, arg); } return; }
  for (u32 b = 0; b < 65536; b++) for (u32 k = head[b], n; k; k = n) { n = next[k]; u64 s = (u64)vch[k] << 16, x = s < a ? a : s, y = s + 65536 > e ? e : s + 65536; if (x < y) f(((u64)k << 16) + x - s, y - x, arg); }
}
static void prot1(u64 f, u64 len, u64 v) {
  for (u64 p = f >> 12; p < (f + len) >> 12; p++) { u8 o = pp[p]; int keep = o & P_CODE && v & P_X; if (o & P_CODE && !keep) code_stale(p); pp[p] = v | P_HI | (o & (P_SH | P_COH)) | (keep ? P_CODE : 0); } mem_refresh(f >> 12, (f + len) >> 12);
}
static void unmap1(u64 f, u64 len, u64 x) {
  int any = 0; for (u64 p = f >> 12; p < (f + len) >> 12; p++) { if (pp[p] & P_CODE) code_stale(p); pp[p] = P_HI; } mem_refresh(f >> 12, (f + len) >> 12); memset(gbase + f, 0, len);
  u32 k = f >> 16; for (u32 p = k * CP; p < k * CP + CP; p++) any |= pp[p] & P_MAPPED; if (!any) release(k);
}
static void zero1(u64 f, u64 len, u64 x) {
  int sh = 0; for (u64 p = f >> 12; p < (f + len) >> 12; p++) { if (pp[p] & P_CODE) { code_stale(p); pp[p] &= ~P_CODE; } sh |= pp[p] & P_SH; } if (sh) return; mem_refresh(f >> 12, (f + len) >> 12);
  if (len == 65536) release(f >> 16); else memset(gbase + f, 0, len);
}
// The mem_* operations for high ranges; page aligned, mem_lock held.
int hi_any(u64 a, u64 len) { u32 k = at(a); return k < nv && v[k].a < a + len; }
int hi_mapped(u64 a, u64 len) { u64 e = a + len; for (u32 k = at(a); k < nv && v[k].a <= a; k++) { a = v[k].e; if (a >= e) return 1; } return 0; }
i64 hi_unmap(u64 a, u64 len) { if (a >= TOP) return 0; if (len > TOP - a) len = TOP - a; hi_each(a, len, unmap1, 0); return set(a, a + len, -1); }
i64 hi_map(u64 a, u64 len, int prot) {
  if (a >= TOP || len > TOP - a) return -12; if (!hi) { hi = 1; jit_variant(2); }   // translated code now needs the lookup
  i64 r = hi_any(a, len) ? hi_unmap(a, len) : 0; if (r < 0) return r; if (set(a, a + len, prot) < 0) return -12; hi_each(a, len, prot1, P_MAPPED | prot); return a;
}
i64 hi_place(u64 want, u64 len) {
  want &= -4096ull; if (want >> 32 && want < TOP && len <= TOP - want && !hi_any(want, len)) return want; u64 n = (len + 65535) & -65536ull;
  for (u64 a = place - n; a >> 32 && a < place; a -= n) if (!hi_any(a, n)) return place = a; return -12;
}
i64 hi_protect(u64 a, u64 len, int prot) { if (!hi_mapped(a, len)) return -12; if (set(a, a + len, prot) < 0) return -12; hi_each(a, len, prot1, P_MAPPED | prot); return 0; }
void hi_zero(u64 a, u64 len) { hi_each(a, len, zero1, 0); }
