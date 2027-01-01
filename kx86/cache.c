// Where translations live: a store of regions shared by all threads of the
// process, and a file per program that carries them to the next run.
//
// A region is stored as a wasm function body plus the guest code it was made
// from: address ranges and a hash of the bytes. It is used only while those
// ranges are executable and still hash to the same value, so neither a changed
// program nor a stale file can bring back wrong code. New regions wait in a
// queue and are loaded several to a module; each thread has its own function
// table and loads a group of regions when it first needs one of them.
//
// Everything here runs under jit_lock.
#include "kx.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#define NR_LOT_WASM_LOAD 10001   // shell/linux-dist-7.1/src/kernel/worker.ts
enum { QN = 32, QBYTES = 256 << 10, GN = 64, GBYTES = 512 << 10, BODY = 1 << 20, IH = 1 << 16, MAXE = 1 << 17, MEMCAP = 64 << 20 };
#define FILECAP (128ull << 20)
enum { IN_FILE, IN_MEM, GONE };
struct range { i32 d; u32 n; };                       // relative to the region's entry
struct meta { u64 ip, hash, sum; u32 len, nr; u32 var, pad; };   // as stored; len = body bytes, sum = their hash
struct ent { struct meta m; u64 off; u32 next, g, r; u8 in, nosave; };   // off: in the file, or an arena address
struct group { u32 e, n; u32 mem, size, live; };
struct rec { u32 magic, n, nr, hints; u64 body, sum; };   // then n metas, nr ranges, the bodies. sum covers metas and ranges
struct head { char magic[8]; u64 id, gb, pad; };
#define REC 0x4b583836
extern const char kx_build[];
static struct ent *E; static struct range *R; static struct group G[MAXG]; static u32 nE, cE, nR, cR, nG, idx[IH]; static u64 inmem;
static int fd = -1, fdshared, readonly; static u64 tail; static char path[600]; static u32 hinted;
static u8 qbuf[BODY + 16], mod[BODY + (64 << 10)], io[64 << 10]; static u32 qn, qbytes, qr; static struct ent Q[QN]; static struct range qrange[QN * 64 + 1024];
static u64 st_mod, st_modb, st_hit, st_load, st_saved; static int tailcalls = -1;
static u32 filter[1 << 15];   // 1 bit per hash of a stored entry address: most lookups end here, without the lock
#define FBIT(ip) ((u32)((ip) * 0x9E3779B97F4A7C15ull >> 44))
#define IDX(ip) ((u32)((ip) ^ (ip) >> 16) & (IH - 1))
extern u64 kx_tsc(void);

static u64 hash(u64 h, const u8 *p, u64 n) {
  u64 w; for (; n >= 8; p += 8, n -= 8) { memcpy(&w, p, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 32; }
  w = 0; memcpy(&w, p, n); h = (h ^ w ^ n << 56) * 0xD6E8FEB86659FD93ull; return h ^ h >> 32;
}
// Code written to the file must come from a file itself: what a program
// generates differs from run to run.
static struct { u64 a, e; } fx[512]; static u32 nfx;
void cache_filecode(u64 a, u64 len) { if (nfx < 512) { fx[nfx].a = a; fx[nfx++].e = a + len; } }
static int fromfile(u64 a, u64 n) { for (u32 k = nfx; k--;) if (a >= fx[k].a && a + n <= fx[k].e) return 1; return 0; }

static void *grow(void *o, u32 n, u32 *cap, u32 sz) {
  if (n < *cap) return o; u32 c = *cap ? *cap * 2 : 2048; while (c <= n) c *= 2;
  mem_lock(); i64 a = mem_map_low(0, (u64)c * sz, 0, 0); if (a >= 0 && *cap) { memcpy(gbase + a, o, (u64)*cap * sz); mem_unmap((u8 *)o - gbase, (u64)*cap * sz); } mem_unlock();
  if (a < 0) return 0; *cap = c; return gbase + a;
}
static void unref(u32 g) { if (G[g].mem && !--G[g].live) { mem_lock(); mem_unmap(G[g].mem, G[g].size); mem_unlock(); inmem -= G[g].size; G[g].mem = 0; } }
static void forget(void) {   // tables full: start over. Installed regions stay valid, only the store is emptied.
  for (u32 g = 0; g < nG; g++) if (G[g].mem) { G[g].live = 1; unref(g); } nE = nR = nG = 0; memset(idx, 0, sizeof idx); memset(filter, 0, sizeof filter); thr_forget_groups();
}
static int add(const struct ent *e, const struct range *r, u32 g) {
  struct ent *ne = grow(E, nE + 1, &cE, sizeof *E); if (!ne) return -1; E = ne; struct range *q = grow(R, nR + e->m.nr, &cR, sizeof *R); if (!q) return -1; R = q;
  if (!nE) { memset(E, 0, sizeof *E); nE = 1; }   // entry 0 means none
  for (u32 k = idx[IDX(e->m.ip)]; k; k = E[k].next) if (E[k].m.ip == e->m.ip && E[k].m.var == e->m.var && E[k].in == IN_MEM) { E[k].in = GONE; unref(E[k].g); }   // superseded
  E[nE] = *e; E[nE].g = g; E[nE].r = nR; memcpy(R + nR, r, e->m.nr * sizeof *r); nR += e->m.nr;
  E[nE].next = idx[IDX(e->m.ip)]; idx[IDX(e->m.ip)] = nE; u32 b = FBIT(e->m.ip); filter[b >> 5] |= 1u << (b & 31); return nE++;
}

// ---- modules ----
static const u8 PRE[] = {0, 'a', 's', 'm', 1, 0, 0, 0,
  1, 73, 11, 0x60, 1, 0x7F, 0, 0x60, 4, 0x7F, 0x7E, 0x7F, 0x7F, 1, 0x7F, 0x60, 4, 0x7F, 0x7E, 0x7E, 0x7F, 1, 0x7F, 0x60, 2, 0x7F, 0x7E, 1, 0x7F, 0x60, 2, 0x7E, 0x7E, 1, 0x7E, 0x60, 4, 0x7F, 0x7E, 0x7E, 0x7E, 1, 0x7F, 0x60, 5, 0x7F, 0x7E, 0x7E, 0x7E, 0x7F, 1, 0x7F,
  0x60, 2, 0x7F, 0x7E, 1, 0x7E, 0x60, 1, 0x7F, 1, 0x7E, 0x60, 2, 0x7F, 0x7E, 0, 0x60, 4, 0x7F, 0x7E, 0x7F, 0x7F, 0,
  2, 52, 2, 3, 'e', 'n', 'v', 6, 'm', 'e', 'm', 'o', 'r', 'y', 2, 3, 0, 0x80, 0x80, 4, 3, 'e', 'n', 'v', 25, '_', '_', 'i', 'n', 'd', 'i', 'r', 'e', 'c', 't', '_', 'f', 'u', 'n', 'c', 't', 'i', 'o', 'n', '_', 't', 'a', 'b', 'l', 'e', 1, 0x70, 0, 0};
static u32 lsize(u32 v) { u32 n = 1; while (v >>= 7) n++; return n; }
static u8 *leb(u8 *p, u32 v) { do { *p++ = (v & 127) | (v > 127 ? 128 : 0); v >>= 7; } while (v); return p; }
static u32 begin(u32 n, u32 bytes, int bare) {   // everything before the n function bodies
  u32 hn = 0, hb = 0; const u8 *ht = 0, *hp = bare ? 0 : jit_helpers(&hn, &hb, &ht); u32 all = n + hn;
  u8 *p = mod; memcpy(p, PRE, sizeof PRE); p += sizeof PRE; u32 ns = lsize(n), x = ns; for (u32 k = 0; k < n; k++) x += 4 + lsize(hn + k);
  *p++ = 3; p = leb(p, lsize(all) + all); p = leb(p, all); memcpy(p, ht, hn); memset(p + hn, 0, n); p += all;
  *p++ = 7; p = leb(p, x); p = leb(p, n); for (u32 k = 0; k < n; k++) { *p++ = 2; *p++ = 'A' + (k & 15); *p++ = 'A' + (k >> 4); *p++ = 0; p = leb(p, hn + k); }
  *p++ = 10; p = leb(p, lsize(all) + hb + bytes); p = leb(p, all); memcpy(p, hp, hb); return p + hb - mod;
}
static long load(u32 n) { u64 t0 = kx_log ? kx_tsc() : 0; long s = syscall(NR_LOT_WASM_LOAD, mod, n); if (kx_log) st_load += kx_tsc() - t0; st_mod++; st_modb += n; return s; }
int cache_tailcalls(void) {   // does this browser have wasm tail calls?
  if (tailcalls < 0) { static const u8 f[] = {9, 0, 0x20, 0, 0x41, 2, 0x13, 0, 0, 0x0B}; u32 n = begin(1, sizeof f, 1); memcpy(mod + n, f, sizeof f); tailcalls = load(n + sizeof f) >= 0; if (!tailcalls) klog("no wasm tail calls here\n"); } return tailcalls;
}
static u32 blen(const struct ent *e) { return e->in == GONE ? 3 : e->m.len; }
static int body(const struct ent *e, u8 *to) {
  if (e->in == GONE) { memcpy(to, "\2\0\x0b", 3); return 1; }   // keeps its place in the module
  if (e->in == IN_MEM) { if (!e->off) return 0; memcpy(to, gbase + e->off, e->m.len); return 1; }
  return e->in == IN_FILE && fd >= 0 && pread(fd, to, e->m.len, e->off) == (ssize_t)e->m.len && hash(1, to, e->m.len) == e->m.sum;
}
static u32 slot(thr *t, u32 k) {   // table slot of entry k in this thread, loading its group if need be
  struct group *g = &G[E[k].g]; u32 gi = E[k].g; if (t->grp[gi]) return t->grp[gi] + k - g->e;
  u32 bytes = 0; for (u32 j = 0; j < g->n; j++) bytes += blen(&E[g->e + j]);
  u32 n = begin(g->n, bytes, 0); int ok = bytes <= BODY + 16;
  for (u32 j = 0; ok && j < g->n; j++) { struct ent *e = &E[g->e + j]; if (!body(e, mod + n)) { ok = 0; if (e->in == IN_FILE) klog("translation cache: unreadable entry\n"); } n += blen(e); }
  long s = ok ? load(n) : -1; if (s >= 0) { t->grp[gi] = s; return s + k - g->e; }
  if (ok) klog("group of %u regions rejected, first at %llx\n", g->n, E[g->e].m.ip);
  // One bad member must not take the others with it: try this one alone, without keeping it.
  struct ent *e = &E[k]; n = begin(1, e->m.len, 0); if (e->in != GONE && body(e, mod + n) && (s = load(n + e->m.len)) >= 0) return s;
  if (e->in == IN_FILE || e->off) { if (e->in == IN_MEM) unref(e->g); e->in = GONE; } return 0;
}
static int valid(const struct ent *e, const struct range *r) {
  u64 h = 0; dep_reset();
  for (u32 k = 0; k < e->m.nr; k++) for (u64 a = e->m.ip + r[k].d, n = r[k].n, m; n; a += m, n -= m) {
    m = 4096 - (a & 4095); if (m > n) m = n; if (a >> 47 || !(mem_state(a) & P_X) || !dep(a)) return 0;
    mem_mark_code(a); u32 f = flat(a); if (!f) return 0; h = hash(h, gbase + f, m);   // marked first: a later store shows in the page's count
  }
  return h == e->m.hash;
}
int cache_maybe(u64 ip) { u32 b = FBIT(ip); return filter[b >> 5] >> (b & 31) & 1; }   // no lock needed
int cache_find(cpu *c, u64 ip, int optimized) {
  for (int v = 8; v >= (optimized ? 8 : 0); v -= 8) for (u32 k = idx[IDX(ip)]; k; k = E[k].next) {
    struct ent *e = &E[k]; if (e->m.ip != ip || e->in == GONE || e->m.var != (jv | v)) continue; u32 g0 = code_gen;
    if (!valid(e, R + e->r)) continue; u32 s = slot(THR(c), k); if (!s) continue;
    if (dep_install(c, ip, s, g0)) { st_hit++; return 1; } return 0;
  }
  return 0;
}

// ---- file ----
static void lock(int ty) { struct flock f = {0}; f.l_type = ty; f.l_len = 1; while (fcntl(fd, ty == F_UNLCK ? 37 : 38, &f) < 0 && errno == EINTR) ; }   // F_OFD_SETLK(W)
static int trusted(int d) { struct stat s; return !fstat(d, &s) && (s.st_uid == geteuid() || !s.st_uid) && !(s.st_mode & 022) && S_ISREG(s.st_mode); }   // its code runs as us
static u64 ident(void) { static const void *const where[] = {pp, pf, htlb, (void *)&code_gen, &T0}; u64 h = hash(0, (const u8 *)kx_build, strlen(kx_build)); return hash(h, (const u8 *)where, sizeof where); }
static int reopen(int fl) {
  int d = open(path, fl | O_NOFOLLOW | O_CLOEXEC, 0600); if (d < 0) return -1; if (!trusted(d)) { klog("translation cache: %s belongs to someone else or is writable by others, not used\n", path); close(d); errno = EPERM; return -1; }
  int h = fcntl(d, F_DUPFD_CLOEXEC, 880); if (h < 0) h = fcntl(d, F_DUPFD_CLOEXEC, 180); if (h < 0) return d; close(d); return h;
}
static int next(struct rec *h, u64 size) {   // is there a whole record at tail?
  return pread(fd, h, sizeof *h, tail) == sizeof *h && h->magic == REC && h->n && h->n <= 4096 && h->nr <= 1 << 20 && h->body <= 64 << 20 && tail + sizeof *h + h->n * sizeof(struct meta) + h->nr * sizeof(struct range) + h->body <= size;
}
static void scan(u64 size) {
  struct rec h; u32 g = 0, gb = 0; u8 *b = 0; u32 cb = 0; while (next(&h, size)) {
    u32 ml = h.n * sizeof(struct meta), n = ml + h.nr * sizeof(struct range); u8 *q = grow(b, n, &cb, 1); if (!q) break; b = q;
    if (pread(fd, b, n, tail + sizeof h) != (ssize_t)n || hash(0, b, n) != h.sum) { klog("translation cache: damaged record\n"); break; }
    struct meta *m = (void *)b; struct range *r = (void *)(b + ml); u32 nr = 0; u64 off = tail + sizeof h + n, sz = 0; int ok = 1;
    for (u32 k = 0; k < h.n; k++) { nr += m[k].nr; sz += m[k].len; if (m[k].len > BODY + 16 || nr > h.nr) ok = 0; } if (!ok || sz != h.body) break;
    jv |= h.hints & 19;
    for (u32 k = 0; k < h.n; off += m[k].len, r += m[k].nr, k++) {
      int dup = 0; for (u32 j = idx[IDX(m[k].ip)]; j; j = E[j].next) dup |= E[j].m.ip == m[k].ip && E[j].m.var == m[k].var && E[j].m.hash == m[k].hash; if (dup) continue;
      if (!g || G[g].n == GN || gb + m[k].len > GBYTES) { if (nG == MAXG - 64 || nE >= MAXE / 2) goto out; if (!nG) nG = 1; g = nG++; G[g] = (struct group){nE ? nE : 1}; gb = 0; }
      struct ent e = {.m = m[k], .off = off, .in = IN_FILE}; if (add(&e, r, g) < 0) goto out; G[g].n++; gb += m[k].len;
    }
    tail += sizeof h + n + h.body;
  }
out: if (cb) { mem_lock(); mem_unmap(b - gbase, cb); mem_unlock(); } hinted = jv & 19;
}
void cache_open(void) {
  const char *d = getenv("KX86_CACHE"), *s; char dir[500]; if (d && !strcmp(d, "0")) return; u64 t0 = kx_log ? kx_tsc() : 0;
  if (d) snprintf(dir, sizeof dir, "%s", d); else if ((s = getenv("XDG_CACHE_HOME")) && *s == '/') { mkdir(s, 0700); snprintf(dir, sizeof dir, "%s/kx86", s); }
  else if ((s = getenv("HOME")) && *s == '/') { snprintf(dir, sizeof dir, "%s/.cache", s); mkdir(dir, 0700); snprintf(dir, sizeof dir, "%s/.cache/kx86", s); } else return;
  mkdir(dir, 0700); struct head h = {"KX86TC1", ident(), (uintptr_t)gbase}, o; u64 nm = hash(hash(h.id, (const u8 *)&h.gb, 8), (const u8 *)guest_exe, strlen(guest_exe));
  const char *bn = strrchr(guest_exe, '/'); snprintf(path, sizeof path, "%s/%.40s-%016llx", dir, bn ? bn + 1 : guest_exe, nm);
  if ((fd = reopen(O_RDWR | O_CREAT)) < 0) { if (errno == EPERM || (fd = reopen(O_RDONLY)) < 0) return; readonly = 1; }
  struct stat st; if (!readonly) lock(F_WRLCK); if (fstat(fd, &st) < 0) st.st_size = 0;
  int good = pread(fd, &o, sizeof o, 0) == sizeof o && !memcmp(&o, &h, sizeof h) && st.st_size < FILECAP;
  if (!good) { if (readonly) { close(fd); fd = -1; return; } if (ftruncate(fd, 0) < 0 || pwrite(fd, &h, sizeof h, 0) != sizeof h) { close(fd); fd = -1; return; } st.st_size = sizeof h; }
  if (!readonly) lock(F_UNLCK); tail = sizeof h; scan(st.st_size);
  if (kx_log) klog("translation cache %s: %u regions in %u groups, %llu KiB, opened in %llu us\n", path, nE ? nE - 1 : 0, nG ? nG - 1 : 0, (u64)st.st_size >> 10, (kx_tsc() - t0) / 1000);
}
static int put(const void *p, u64 n, u64 at) { while (n) { ssize_t k = pwrite(fd, p, n, at); if (k <= 0) return -1; p = (const u8 *)p + k; n -= k; at += k; } return 0; }
static void save(void) {   // append what is in the queue
  if (fd < 0 || readonly) return; struct rec h = {REC, 0, 0, jv & 19}; for (u32 k = 0; k < qn; k++) if (!Q[k].nosave) { h.n++; h.nr += Q[k].m.nr; h.body += Q[k].m.len; } if (!h.n) return;
  if (fdshared) { int d = reopen(O_RDWR); if (d < 0) { readonly = 1; return; } close(fd); fd = d; fdshared = 0; }   // after fork: a lock of our own
  u32 ml = h.n * sizeof(struct meta), n = ml + h.nr * sizeof(struct range); if (n > sizeof io) return;
  struct meta *m = (void *)io; struct range *r = (void *)(io + ml), *s = qrange; for (u32 k = 0; k < qn; s += Q[k++].m.nr) if (!Q[k].nosave) { *m++ = Q[k].m; memcpy(r, s, Q[k].m.nr * sizeof *r); r += Q[k].m.nr; } h.sum = hash(0, io, n);
  lock(F_WRLCK); struct stat st; struct rec x; if (!fstat(fd, &st) && st.st_size + n + h.body < FILECAP) {
    u64 t0 = tail; while (next(&x, st.st_size)) tail += sizeof x + x.n * sizeof(struct meta) + x.nr * sizeof(struct range) + x.body;   // others appended
    int bad = tail < st.st_size && ftruncate(fd, tail) < 0;   // someone was killed while writing
    u64 at = tail + sizeof h + n; for (u32 k = 0, o = 0; k < qn; o += Q[k++].m.len) if (!Q[k].nosave) { bad = bad || put(qbuf + o, Q[k].m.len, at); at += Q[k].m.len; }
    bad = bad || put(io, n, tail + sizeof h) || put(&h, sizeof h, tail);   // the header last: without it the record does not exist
    if (bad) { ftruncate(fd, tail); readonly = 1; klog("translation cache: cannot write, %s\n", strerror(errno)); } else { tail = at; st_saved += h.n; }
  } else readonly = 1;
  lock(F_UNLCK);
}
void cache_exit(void) { jit_lock(); save(); qn = qbytes = qr = 0; jit_unlock(); }
void cache_child(void) { fdshared = 1; for (u32 k = 0; k < qn; k++) Q[k].nosave = 1; }   // the parent saves these
int cache_ownfd(int d) { return d >= 0 && d == fd; }

// ---- queue ----
int cache_queued(u64 ip) { for (u32 k = 0; k < qn; k++) if (Q[k].m.ip == ip && (Q[k].m.var & ~8) == jv) return 1; return 0; }
void cache_flush(void) {
  if (!qn) return; save(); if (nG >= MAXG || nE + qn >= MAXE) forget(); if (!nG) nG = 1;
  u32 g = nG++; G[g] = (struct group){nE ? nE : 1}; i64 a = -1; if (inmem + qbytes < MEMCAP) { mem_lock(); a = mem_map_low(0, qbytes, 0, 0); mem_unlock(); } if (a > 0) { memcpy(gbase + a, qbuf, qbytes); G[g].mem = a; G[g].size = qbytes; inmem += qbytes; }
  // Bodies stay in memory even when saved: the group must load with the same bytes in every thread, so that the browser can share the compiled module.
  struct range *r = qrange; u32 o = 0; G[g].live = 1; for (u32 k = 0; k < qn; k++) { Q[k].in = IN_MEM; Q[k].off = a > 0 ? a + o : 0; if (add(&Q[k], r, g) < 0) break; G[g].n++; G[g].live++; r += Q[k].m.nr; o += Q[k].m.len; }
  unref(g); qn = qbytes = qr = 0;
}
// A translated body. ranges: absolute start and length of the guest code.
int cache_add(u64 ip, int tier, const u8 *b, u32 len, const struct crange *cr, u32 nr) {
  if (len + 5 > BODY) return 0; if (qn == QN || qbytes + len + 5 > (qn ? QBYTES : BODY) || qr + nr > sizeof qrange / sizeof *qrange) cache_flush(); if (nr > sizeof qrange / sizeof *qrange) return 0;
  struct ent *e = &Q[qn]; *e = (struct ent){.m = {.ip = ip, .nr = nr, .var = jv | (tier == 2 ? 8 : 0)}}; u64 h = 0;
  for (u32 k = 0; k < nr; k++) {
    i64 d = cr[k].a - ip; if (d != (i32)d) return 0; qrange[qr + k] = (struct range){d, cr[k].n}; if (!fromfile(cr[k].a, cr[k].n)) e->nosave = 1;
    for (u64 a = cr[k].a, n = cr[k].n, m; n; a += m, n -= m) { m = 4096 - (a & 4095); if (m > n) m = n; u32 f = flat(a); if (!f) return 0; h = hash(h, gbase + f, m); }
  }
  u8 *p = leb(qbuf + qbytes, len); memcpy(p, b, len); e->m.len = p + len - (qbuf + qbytes); e->m.hash = h; e->m.sum = hash(1, qbuf + qbytes, e->m.len);
  qbytes += e->m.len; qr += nr; qn++; return 1;
}
void cache_drop(void) { qn--; qbytes -= Q[qn].m.len; qr -= Q[qn].m.nr; }   // the last one added
int cache_full(void) { return qn == QN || qbytes >= QBYTES; }
void cache_stats(void) { klog("%llu modules loaded, %llu KiB, %llu ms; %llu regions installed, %llu saved, %llu KiB kept in memory\n", st_mod, st_modb >> 10, st_load / 1000000, st_hit, st_saved, inmem >> 10); }
