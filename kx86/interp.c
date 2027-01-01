// Reference interpreter: integer instructions, flags, decode cache.
// Faults are precise: every memory check happens before any state changes.
#include "kx.h"
#include <signal.h>
#include <string.h>
#define UD() return raise_exc(c, SIGILL, 2, i->ip)
#define GP() return (c->err = 0, raise_exc(c, SIGSEGV, 128, 0))   // #GP as Linux reports it

static const int lg[9] = {0, 0, 1, 0, 2, 0, 0, 0, 3};
static inline u64 msk(int s) { return s == 8 ? ~0ull : (1ull << 8 * s) - 1; }
static inline i64 sx(u64 v, int s) { return (i64)(v << (64 - 8 * s)) >> (64 - 8 * s); }

u32 cc_flags(u32 op, u64 d, u64 s) {
  int kind = op >> 2, sz = 1 << (op & 3), sh = 8 * sz - 1; u64 m = msk(sz), r = d, cf = 0, of = 0, af = 0;
  switch (kind) {
    case CC_EFLAGS: return s;
    case CC_ADD: { u64 a = (d - s) & m; cf = d < s; of = ((a ^ d) & (s ^ d)) >> sh & 1; af = (a ^ s ^ d) & 16; break; }
    case CC_SUB: r = (d - s) & m; cf = d < s; of = ((d ^ s) & (d ^ r)) >> sh & 1; af = (d ^ s ^ r) & 16; break;
    case CC_LOGIC: break;
    case CC_INC: cf = s; of = r == 1ull << sh; af = (r & 15) == 0 ? 16 : 0; break;
    case CC_DEC: cf = s; of = r == (1ull << sh) - 1; af = (r & 15) == 15 ? 16 : 0; break;
    case CC_SHL: cf = s >> sh & 1; of = (s ^ d) >> sh & 1; break;
    case CC_SAR: cf = s & 1; of = (s ^ d) >> sh & 1; break;
    case CC_IMUL: { __int128 p = (__int128)sx(d, sz) * sx(s, sz); r = (u64)p & m; cf = of = p != sx(r, sz); break; }
  }
  u32 f = cf | af | (r == 0) << 6 | (r >> sh & 1) << 7 | of << 11;
  if (!(__builtin_popcount((u8)r) & 1)) f |= F_PF;
  return f;
}
int cc_cond(u32 op, u64 d, u64 s, int cond) {
  u32 f = cc_flags(op, d, s); int r = 0;
  switch (cond >> 1) {
    case 0: r = !!(f & F_OF); break; case 1: r = !!(f & F_CF); break;
    case 2: r = !!(f & F_ZF); break; case 3: r = !!(f & (F_CF | F_ZF)); break;
    case 4: r = !!(f & F_SF); break; case 5: r = !!(f & F_PF); break;
    case 6: r = !(f & F_SF) != !(f & F_OF); break;
    case 7: r = (f & F_ZF) || !(f & F_SF) != !(f & F_OF); break;
  }
  return r ^ (cond & 1);
}
u64 ea_of(cpu *c, const insn *i) {
  u64 a = i->disp;
  if (i->base >= 0) a += c->r[i->base];
  if (i->index >= 0) a += c->r[i->index] << i->scale;
  if (i->asz) a = (u32)a;
  if (i->seg) a += i->seg == 4 ? c->fs : c->gs;
  return a;
}
// With threads, aligned accesses are ordered atomics: x86 programs rely on TSO,
// and a plain wasm access on an ARM host is weaker.
static inline u64 ld(const void *p, int s) {
  if (mt && !((uintptr_t)p & (s - 1))) switch (s) {
    case 1: return __atomic_load_n((u8 *)p, 5); case 2: return __atomic_load_n((u16 *)p, 5);
    case 4: return __atomic_load_n((u32 *)p, 5); case 8: return __atomic_load_n((u64 *)p, 5); }
  u64 v = 0; memcpy(&v, p, s); return v;
}
static inline void st(void *p, u64 v, int s) {
  if (mt && !((uintptr_t)p & (s - 1))) switch (s) {
    case 1: __atomic_store_n((u8 *)p, v, 5); return; case 2: __atomic_store_n((u16 *)p, v, 5); return;
    case 4: __atomic_store_n((u32 *)p, v, 5); return; case 8: __atomic_store_n((u64 *)p, v, 5); return; }
  memcpy(p, &v, s);
}
// Register operand as a pointer; without REX, byte registers 4-7 are ah..bh.
static inline void *rp(cpu *c, const insn *i, int r, int s) {
  if (s == 1 && !i->rex && r >= 4 && r < 8) return (u8 *)&c->r[r - 4] + 1;
  return &c->r[r];
}
static inline void wr(cpu *c, const insn *i, int r, u64 v, int s) {
  if (s == 4) c->r[r] = (u32)v; else st(rp(c, i, r, s), v, s);
}
static inline void cc(cpu *c, int kind, int s, u64 d, u64 b) { c->ccop = CCOP(kind, lg[s]); c->ccd = d; c->ccs = b; }

static u64 alu(cpu *c, int op, u64 a, u64 b, int s) {   // a, b zero-extended
  u64 m = msk(s), r; u32 cf;
  switch (op) {
    case 0: r = (a + b) & m; cc(c, CC_ADD, s, r, b); return r;
    case 1: r = a | b; break; case 4: r = a & b; break; case 6: r = a ^ b; break;
    case 2: cf = get_flags(c) & 1; r = (a + b + cf) & m;
      set_flags(c, (cc_flags(CCOP(CC_LOGIC, lg[s]), r, 0) & ~(F_CF | F_OF)) | (cf ? r <= a : r < a) |
        ((a ^ b ^ r) & 16) | (((a ^ r) & (b ^ r)) >> (8 * s - 1) & 1) << 11); return r;
    case 3: cf = get_flags(c) & 1; r = (a - b - cf) & m;
      set_flags(c, (cc_flags(CCOP(CC_LOGIC, lg[s]), r, 0) & ~(F_CF | F_OF)) | (cf ? a <= b : a < b) |
        ((a ^ b ^ r) & 16) | (((a ^ b) & (a ^ r)) >> (8 * s - 1) & 1) << 11); return r;
    default: r = (a - b) & m; cc(c, CC_SUB, s, a, b); return r;   // sub, cmp
  }
  cc(c, CC_LOGIC, s, r, 0); return r;
}
static u64 shift(cpu *c, int op, u64 a, u32 n, int s) {
  int bits = 8 * s; u64 m = msk(s), r = a; n &= s == 8 ? 63 : 31;
  if (!n) return a;
  u32 f; int k;
  switch (op) {
    case 0: k = n % bits; r = k ? ((a << k) | (a >> (bits - k))) & m : a; f = get_flags(c) & ~(F_CF | F_OF);
      set_flags(c, f | (r & 1) | ((r >> (bits - 1) ^ r) & 1) << 11); return r;
    case 1: k = n % bits; r = k ? ((a >> k) | (a << (bits - k))) & m : a; f = get_flags(c) & ~(F_CF | F_OF);
      set_flags(c, f | (r >> (bits - 1) & 1) | ((r >> (bits - 1) ^ r >> (bits - 2)) & 1) << 11); return r;
    case 2: case 3: {
      f = get_flags(c); u64 cf = f & 1; k = s < 4 ? n % (bits + 1) : n;
      for (; k; k--) if (op == 2) { u64 t = r >> (bits - 1) & 1; r = (r << 1 | cf) & m; cf = t; }
                     else { u64 t = r & 1; r = r >> 1 | cf << (bits - 1); cf = t; }
      u32 of = op == 2 ? (r >> (bits - 1) ^ cf) & 1 : (r >> (bits - 1) ^ r >> (bits - 2)) & 1;
      set_flags(c, (f & ~(F_CF | F_OF)) | cf | of << 11); return r; }
    case 4: case 6: { u64 t = n - 1 < 64 ? a << (n - 1) : 0; r = (t << 1) & m; cc(c, CC_SHL, s, r, t & m); return r; }
    case 5: { u64 t = a >> (n - 1); r = t >> 1; cc(c, CC_SAR, s, r, t); return r; }
    default: { i64 t = sx(a, s) >> (n - 1); r = (u64)(t >> 1) & m; cc(c, CC_SAR, s, r, t & m); return r; }
  }
}
static int push(cpu *c, u64 v, int s) {
  u8 *p = mem(c, c->r[RSP] - s, s, 1); if (!p) return -1; st(p, v, s); c->r[RSP] -= s; return 0;
}
static void do_cpuid(cpu *c) {   // profile: x86-64-v1 plus SSE3, which Chromium requires
  u32 a = c->r[RAX], b = 0, x = 0, d = 0, r = 0;
  if (a == 0) r = 1, b = 0x756e6547, d = 0x49656e69, x = 0x6c65746e;
  else if (a == 1) r = 0x000006F0, b = 0x00000800, x = 1, d = 1 | 1 << 4 | 1 << 8 | 1 << 15 | 1 << 19 | 1 << 23 | 1 << 24 | 1 << 25 | 1 << 26;
  else if (a == 0x80000000) r = 0x80000008;
  else if (a == 0x80000001) d = 1 << 11 | 1 << 20 | 1 << 29, x = 1;
  else if (a >= 0x80000002 && a <= 0x80000004) { static const char n[48] = "kx86 virtual CPU (LinuxOnTab)"; u32 w[4]; memcpy(w, n + (a - 0x80000002) * 16, 16); r = w[0], b = w[1], x = w[2], d = w[3]; }
  else if (a == 0x80000008) r = 0x3030;
  c->r[RAX] = r; c->r[RBX] = b; c->r[RCX] = x; c->r[RDX] = d;
}
// String instructions. Bounded work per call keeps long REPs interruptible.
static int string_op(cpu *c, const insn *i) {
  int s = i->op & 1 ? i->size : 1, op = i->op & 0xFE; i64 d = c->df ? -s : s;
  if (op >= 0x6C && op <= 0x6F) GP();
  u64 am = i->asz ? 0xffffffffull : ~0ull, n = i->rep ? c->r[RCX] & am : 1, left = 1 << 16;
  u64 seg = i->seg == 4 ? c->fs : i->seg == 5 ? c->gs : 0;
  if (!n) { c->rip = i->next; return 0; }
  // Fast forward copies and fills, whole pages at a time.
  if (i->rep && !c->df && !i->asz && (op == 0xA4 || op == 0xAA)) {
    u64 di = c->r[RDI], si = c->r[RSI] + seg, k = n;
    u64 lim = (4096 - (di & 4095)) / s; if (k > lim) k = lim;
    if (op == 0xA4) { lim = (4096 - (si & 4095)) / s; if (k > lim) k = lim; }
    if (sh_nreg && op == 0xA4 && si < di && di < si + k * s) k = (di - si) / s;   // private copies do not overlap
    if (k) {
      u8 *q = op == 0xA4 ? mem(c, si, k * s, 0) : 0; if (op == 0xA4 && !q) return -1;
      u8 *p = mem(c, di, k * s, 1); if (!p) return -1;
      if (op == 0xA4) { if (p <= q || p >= q + k * s) memmove(p, q, k * s); else for (u64 j = 0; j < k * s; j++) p[j] = q[j]; c->r[RSI] += k * s; }
      else if (s == 1) memset(p, c->r[RAX], k); else for (u64 j = 0; j < k; j++) st(p + j * s, c->r[RAX], s);
      c->r[RDI] += k * s; c->r[RCX] -= k; if (k == n) c->rip = i->next; return 0;
    }
  }
  for (; left; left--) {
    u64 si = (c->r[RSI] & am) + seg, di = c->r[RDI] & am; u8 *p, *q; int stop = 0;
    switch (op) {
      case 0xA4: if (!(q = mem(c, si, s, 0)) || !(p = mem(c, di, s, 1))) return -1; st(p, ld(q, s), s); c->r[RSI] += d; c->r[RDI] += d; break;
      case 0xAA: if (!(p = mem(c, di, s, 1))) return -1; st(p, c->r[RAX], s); c->r[RDI] += d; break;
      case 0xAC: if (!(q = mem(c, si, s, 0))) return -1; if (s == 4) c->r[RAX] = ld(q, 4); else st(&c->r[RAX], ld(q, s), s); c->r[RSI] += d; break;
      case 0xA6: if (!(q = mem(c, si, s, 0)) || !(p = mem(c, di, s, 0))) return -1; alu(c, 7, ld(q, s), ld(p, s), s); c->r[RSI] += d; c->r[RDI] += d; stop = 1; break;
      default: if (!(p = mem(c, di, s, 0))) return -1; alu(c, 7, c->r[RAX] & msk(s), ld(p, s), s); c->r[RDI] += d; stop = 1; break;
    }
    if (!i->rep) { c->rip = i->next; return 0; }
    c->r[RCX] = i->asz ? (u32)(c->r[RCX] - 1) : c->r[RCX] - 1;
    if (!--n || (stop && !!(get_flags(c) & F_ZF) != (i->rep == 0xF3))) { c->rip = i->next; return 0; }
    if (c->shl) return 0;   // shared memory: one element at a time
  }
  return 0;   // more to do: rip still points at the instruction
}
static int op_0f(cpu *c, const insn *i);

static int exec1(cpu *c, const insn *i);
// A locked instruction runs on a private copy of its memory operand, which is
// then swapped in if the memory has not changed meanwhile.
static int locked(cpu *c, const insn *i) {
  int s = i->size, op = i->op; u64 ea = ea_of(c, i), old, buf;
  if (i->map == 0 ? !(op & 1) : op == 0xB0 || op == 0xC0) s = 1;
  if (i->map == 1 && op == 0xC7) s = 8;
  if (i->map == 1 && (op == 0xAB || op == 0xB3 || op == 0xBB)) ea += (sx(c->r[i->reg], s) >> (3 + lg[s])) * s;
  u32 sa = 0; if (sh_nreg) { if (!mem_check(c, ea, s, P_W)) return -1; sa = sh_lockaddr(ea, s); }
  if (sa) for (;;) { cpu was = *c; buf = old = sh_ld(sa, s); c->shadow = (u8 *)&buf; int r = exec1(c, i); c->shadow = 0; if (r < 0 || sh_cas(sa, old, buf & msk(s), s)) return r; was.sig_pending |= c->sig_pending; *c = was; }
  u8 *p = mem(c, ea, s, 1); if (!p) return -1;
  if ((uintptr_t)p & (s - 1)) {   // split lock: atomic only against other split locks
    static volatile int l; while (__atomic_exchange_n(&l, 1, 5)) ; int r = exec1(c, i); __atomic_store_n(&l, 0, 5); return r;
  }
  for (;;) {
    cpu was = *c; buf = old = ld(p, s); c->shadow = (u8 *)&buf; int r = exec1(c, i), ok; c->shadow = 0; if (r < 0) return r;
    switch (s) {
      case 1: { u8 e = old; ok = __atomic_compare_exchange_n((u8 *)p, &e, (u8)buf, 0, 5, 5); break; } case 2: { u16 e = old; ok = __atomic_compare_exchange_n((u16 *)p, &e, (u16)buf, 0, 5, 5); break; }
      case 4: { u32 e = old; ok = __atomic_compare_exchange_n((u32 *)p, &e, (u32)buf, 0, 5, 5); break; } default: ok = __atomic_compare_exchange_n((u64 *)p, &old, buf, 0, 5, 5);
    }
    if (ok) return r; was.sig_pending |= c->sig_pending; *c = was;
  }
}
int exec_insn(cpu *c, const insn *i) {
  if ((mt || sh_nreg) && i->mem && (i->lock || (i->map == 0 && (i->op & 0xFE) == 0x86))) return locked(c, i);
  return exec1(c, i);
}
static int exec1(cpu *c, const insn *i) {
  int op = i->op, s = i->size, r = i->reg; u64 a, b, v; u8 *p;
#define RM(sz, w) (c->shadow ? c->shadow : i->mem ? mem(c, ea_of(c, i), sz, w) : (u8 *)rp(c, i, i->rm, sz))
#define WRM(v, sz) (i->mem ? st(p, v, sz) : wr(c, i, i->rm, v, sz))
#define NEED(x) if (!(p = (x))) return -1
#define DONE() do { c->rip = i->next; return 0; } while (0)
  if (i->map == 1) return op_0f(c, i);
  if (i->map > 1) UD();
  if (op < 0x40) {
    int k = op >> 3 & 7, f = op & 7; if (!(f & 1)) s = 1;
    if (f < 2) { NEED(RM(s, k != 7)); v = alu(c, k, ld(p, s), ld(rp(c, i, r, s), s), s); if (k != 7) WRM(v, s); }
    else if (f < 4) { NEED(RM(s, 0)); v = alu(c, k, ld(rp(c, i, r, s), s), ld(p, s), s); if (k != 7) wr(c, i, r, v, s); }
    else { v = alu(c, k, c->r[RAX] & msk(s), i->imm & msk(s), s); if (k != 7) wr(c, i, RAX, v, s); }
    DONE();
  }
  switch (op) {
    case 0x50 ... 0x57: if (push(c, c->r[(op & 7) | (i->rex & 1) << 3], i->osz ? 2 : 8)) return -1; DONE();
    case 0x58 ... 0x5F: { int z = i->osz ? 2 : 8; NEED(mem(c, c->r[RSP], z, 0)); v = ld(p, z); c->r[RSP] += z; st(&c->r[(op & 7) | (i->rex & 1) << 3], v, z); DONE(); }
    case 0x63: NEED(RM(4, 0)); v = s == 8 ? (u64)(i64)(i32)ld(p, 4) : ld(p, 4); wr(c, i, r, v, s); DONE();
    case 0x68: case 0x6A: if (push(c, i->imm, i->osz ? 2 : 8)) return -1; DONE();
    case 0x69: case 0x6B: NEED(RM(s, 0)); a = ld(p, s); b = i->imm & msk(s); wr(c, i, r, (a * b) & msk(s), s); cc(c, CC_IMUL, s, a, b); DONE();
    case 0x6C ... 0x6F: case 0xA4 ... 0xA7: case 0xAA ... 0xAF: return string_op(c, i);
    case 0x70 ... 0x7F: c->rip = cc_cond(c->ccop, c->ccd, c->ccs, op & 15) ? i->next + i->imm : i->next; return 0;
    case 0x80: case 0x81: case 0x83: { if (op == 0x80) s = 1; int k = r & 7; NEED(RM(s, k != 7)); v = alu(c, k, ld(p, s), i->imm & msk(s), s); if (k != 7) WRM(v, s); DONE(); }
    case 0x84: case 0x85: if (op == 0x84) s = 1; NEED(RM(s, 0)); cc(c, CC_LOGIC, s, ld(p, s) & ld(rp(c, i, r, s), s), 0); DONE();
    case 0x86: case 0x87: if (op == 0x86) s = 1; NEED(RM(s, 1)); a = ld(p, s); b = ld(rp(c, i, r, s), s); WRM(b, s); wr(c, i, r, a, s); DONE();
    case 0x88: case 0x89: if (op == 0x88) s = 1; NEED(RM(s, 1)); v = ld(rp(c, i, r, s), s); WRM(v, s); DONE();
    case 0x8A: case 0x8B: if (op == 0x8A) s = 1; NEED(RM(s, 0)); wr(c, i, r, ld(p, s), s); DONE();
    case 0x8C: v = (r & 7) == 1 ? 0x33 : (r & 7) == 2 ? 0x2B : 0; if ((r & 7) > 5) UD(); if (i->mem) s = 2; NEED(RM(s, 1)); WRM(v, s); DONE();
    case 0x8D: { if (!i->mem) UD(); insn t = *i; t.seg = 0; wr(c, i, r, ea_of(c, &t) & msk(s), s); DONE(); }
    case 0x8F: { if (r & 7) UD(); int z = i->osz ? 2 : 8; u8 *q = mem(c, c->r[RSP], z, 0); if (!q) return -1; v = ld(q, z);
      c->r[RSP] += z; if (!(p = RM(z, 1))) { c->r[RSP] -= z; return -1; } st(p, v, z); DONE(); }   // address uses the new RSP
    case 0x90 ... 0x97: { int q = (op & 7) | (i->rex & 1) << 3; if (!q && i->rep == 0xF3) c->budget -= 8192;   // PAUSE: give up the CPU soon
      if (q) { a = c->r[RAX] & msk(s); b = c->r[q] & msk(s); wr(c, i, RAX, b, s); wr(c, i, q, a, s); } DONE(); }
    case 0x98: wr(c, i, RAX, sx(c->r[RAX], s / 2) & msk(s), s); DONE();
    case 0x99: wr(c, i, RDX, (u64)(sx(c->r[RAX], s) >> 63) & msk(s), s); DONE();
    case 0x9B: DONE();
    case 0x9C: if (push(c, get_flags(c) | 0x202 | c->df << 10, i->osz ? 2 : 8)) return -1; DONE();
    case 0x9D: { int z = i->osz ? 2 : 8; NEED(mem(c, c->r[RSP], z, 0)); v = ld(p, z); c->r[RSP] += z; set_flags(c, v); c->df = v >> 10 & 1; DONE(); }
    case 0x9E: { u32 f = (get_flags(c) & F_OF) | ((c->r[RAX] >> 8) & (F_CF | F_PF | F_AF | F_ZF | F_SF)); set_flags(c, f); DONE(); }
    case 0x9F: ((u8 *)&c->r[RAX])[1] = (get_flags(c) & 0xD5) | 2; DONE();
    case 0xA0: case 0xA1: if (op == 0xA0) s = 1; a = i->imm; if (i->asz) a = (u32)a; a += i->seg == 4 ? c->fs : i->seg ? c->gs : 0; NEED(mem(c, a, s, 0)); wr(c, i, RAX, ld(p, s), s); DONE();
    case 0xA2: case 0xA3: if (op == 0xA2) s = 1; a = i->imm; if (i->asz) a = (u32)a; a += i->seg == 4 ? c->fs : i->seg ? c->gs : 0; NEED(mem(c, a, s, 1)); st(p, c->r[RAX], s); DONE();
    case 0xA8: case 0xA9: if (op == 0xA8) s = 1; cc(c, CC_LOGIC, s, c->r[RAX] & i->imm & msk(s), 0); DONE();
    case 0xB0 ... 0xB7: wr(c, i, (op & 7) | (i->rex & 1) << 3, i->imm, 1); DONE();
    case 0xB8 ... 0xBF: wr(c, i, (op & 7) | (i->rex & 1) << 3, i->imm, s); DONE();
    case 0xC0: case 0xC1: case 0xD0 ... 0xD3: { if (!(op & 1)) s = 1; NEED(RM(s, 1)); u32 n = op < 0xD0 ? (u32)i->imm : op < 0xD2 ? 1 : (u32)c->r[RCX]; v = shift(c, r & 7, ld(p, s), n & 255, s); WRM(v, s); DONE(); }
    case 0xC2: case 0xC3: NEED(mem(c, c->r[RSP], 8, 0)); c->rip = ld(p, 8); c->r[RSP] += 8 + (op == 0xC2 ? (u16)i->imm : 0); return 0;
    case 0xC6: case 0xC7: if (r & 7) UD(); if (op == 0xC6) s = 1; NEED(RM(s, 1)); WRM(i->imm & msk(s), s); DONE();
    case 0xC8: { if (i->imm >> 16 & 31) UD(); if (i->osz && !(i->rex & 8)) { if (push(c, c->r[RBP], 2)) return -1; u64 sp = c->r[RSP]; c->r[RBP] = (c->r[RBP] & ~0xffffull) | (u16)sp; c->r[RSP] = sp - (u16)i->imm; DONE(); }
      u64 bp = c->r[RBP]; if (push(c, bp, 8)) return -1; c->r[RBP] = c->r[RSP]; c->r[RSP] -= (u16)i->imm; DONE(); }
    case 0xC9: if (i->osz && !(i->rex & 8)) { NEED(mem(c, c->r[RBP], 2, 0)); v = ld(p, 2); c->r[RSP] = c->r[RBP] + 2; c->r[RBP] = (c->r[RBP] & ~0xffffull) | v; DONE(); }
      NEED(mem(c, c->r[RBP], 8, 0)); v = ld(p, 8); c->r[RSP] = c->r[RBP] + 8; c->r[RBP] = v; DONE();
    case 0xCC: c->rip = i->next; return raise_exc(c, SIGTRAP, 128, 0);
    case 0xCD: if ((u8)i->imm == 3) { c->rip = i->next; return raise_exc(c, SIGTRAP, 128, 0); } GP();
    case 0xD8 ... 0xDF: return exec_x87(c, i);
    case 0xE0 ... 0xE2: { u64 n = i->asz ? (c->r[RCX] = (u32)(c->r[RCX] - 1)) : --c->r[RCX]; int z = !!(get_flags(c) & F_ZF); c->rip = n && (op == 0xE2 || z == (op == 0xE1)) ? i->next + i->imm : i->next; return 0; }
    case 0xE3: c->rip = (i->asz ? (u32)c->r[RCX] : c->r[RCX]) ? i->next : i->next + i->imm; return 0;
    case 0xE8: if (push(c, i->next, 8)) return -1; c->rip = i->next + i->imm; return 0;
    case 0xE9: case 0xEB: c->rip = i->next + i->imm; return 0;
    case 0xF4: case 0xFA: case 0xFB: case 0xE4 ... 0xE7: case 0xEC ... 0xEF: case 0x8E: case 0xCF: case 0xCA: case 0xCB: GP();
    case 0xF5: set_flags(c, get_flags(c) ^ F_CF); DONE();
    case 0xF8: set_flags(c, get_flags(c) & ~F_CF); DONE();
    case 0xF9: set_flags(c, get_flags(c) | F_CF); DONE();
    case 0xFC: c->df = 0; DONE();
    case 0xFD: c->df = 1; DONE();
    case 0xF6: case 0xF7: {
      if (op == 0xF6) s = 1; int k = r & 7; u64 m = msk(s); NEED(RM(s, k == 2 || k == 3)); a = ld(p, s);
      switch (k) {
        case 0: case 1: cc(c, CC_LOGIC, s, a & i->imm & m, 0); DONE();
        case 2: WRM(~a & m, s); DONE();
        case 3: v = -a & m; WRM(v, s); cc(c, CC_SUB, s, 0, a); DONE();
        case 4: case 5: {
          unsigned __int128 x = k == 4 ? (unsigned __int128)a * (c->r[RAX] & m) : (unsigned __int128)((__int128)sx(a, s) * sx(c->r[RAX], s));
          u64 lo = (u64)x & m, hi = (u64)(x >> 8 * s) & m;
          if (s == 1) st(&c->r[RAX], (u64)x, 2); else wr(c, i, RAX, lo, s), wr(c, i, RDX, hi, s);
          int o = k == 4 ? hi != 0 : hi != ((u64)(sx(lo, s) >> 63) & m);
          set_flags(c, (cc_flags(CCOP(CC_LOGIC, lg[s]), lo, 0) & ~(F_CF | F_OF)) | (o ? F_CF | F_OF : 0)); DONE(); }
        default: {
          if (!a) return raise_exc(c, SIGFPE, 1, i->ip);
          u64 l = c->r[RAX] & m, h = s == 1 ? c->r[RAX] >> 8 & 255 : c->r[RDX] & m, q, rem;
          unsigned __int128 n = (unsigned __int128)h << 8 * s | l;
          if (k == 6) { if (h >= a) return raise_exc(c, SIGFPE, 1, i->ip); if (h) q = n / a, rem = n % a; else q = l / a, rem = l % a; }
          else {
            __int128 sn = s == 8 ? (__int128)n : (__int128)(i64)((i64)((u64)n << (64 - 16 * s)) >> (64 - 16 * s)); i64 sd = sx(a, s);
            if (s == 8 && sd == -1 && sn == (__int128)1 << 127) return raise_exc(c, SIGFPE, 1, i->ip);
            __int128 sq = sn / sd; if (sq != sx((u64)sq & m, s)) return raise_exc(c, SIGFPE, 1, i->ip);
            q = (u64)sq & m; rem = (u64)(sn % sd) & m;
          }
          if (s == 1) st(&c->r[RAX], q | rem << 8, 2); else wr(c, i, RAX, q, s), wr(c, i, RDX, rem, s); DONE(); }
      } }
    case 0xFE: case 0xFF: {
      if (op == 0xFE) s = 1; int k = r & 7; if (k == 7 || (s == 1 && k > 1)) UD();
      if (k < 2) { NEED(RM(s, 1)); u32 cf = get_flags(c) & 1; v = (ld(p, s) + (k ? -1 : 1)) & msk(s); WRM(v, s); cc(c, k ? CC_DEC : CC_INC, s, v, cf); DONE(); }
      if (k == 3 || k == 5) GP();
      int z = k == 6 && i->osz ? 2 : 8; NEED(RM(z, 0)); v = ld(p, z);
      if (k == 6) { if (push(c, v, z)) return -1; DONE(); }
      if (k == 2 && push(c, i->next, 8)) return -1; c->rip = v; return 0; }
  }
  UD();
}

static int op_0f(cpu *c, const insn *i) {
  int op = i->op, s = i->size, r = i->reg; u64 a, b, v; u8 *p;
  switch (op) {
    case 0x05: return S_SYSCALL;
    case 0x0B: UD();
    case 0x00 ... 0x03: case 0x06: case 0x08: case 0x09: case 0x20 ... 0x23: case 0x30: case 0x32: case 0x33: case 0x35: GP();
    case 0x0D: case 0x18 ... 0x1F: if (op == 0x0D && !i->mem) UD(); DONE();   // prefetch and multi-byte NOP
    case 0x31: { extern u64 kx_tsc(void); v = kx_tsc(); c->r[RAX] = (u32)v; c->r[RDX] = v >> 32; DONE(); }
    case 0x40 ... 0x4F: NEED(RM(s, 0)); v = ld(p, s); if (cc_cond(c->ccop, c->ccd, c->ccs, op & 15)) wr(c, i, r, v, s); else if (s == 4) c->r[r] = (u32)c->r[r]; DONE();
    case 0x80 ... 0x8F: c->rip = cc_cond(c->ccop, c->ccd, c->ccs, op & 15) ? i->next + i->imm : i->next; return 0;
    case 0x90 ... 0x9F: NEED(RM(1, 1)); v = cc_cond(c->ccop, c->ccd, c->ccs, op & 15); WRM(v, 1); DONE();
    case 0xA2: do_cpuid(c); DONE();
    case 0xA3: case 0xAB: case 0xB3: case 0xBB: case 0xBA: {
      int k = op == 0xBA ? r & 7 : 4 + (op >> 3 & 3); if (k < 4) UD(); i64 n = op == 0xBA ? i->imm & (8 * s - 1) : sx(c->r[r], s);
      if (i->mem) { u64 ea = ea_of(c, i) + (op == 0xBA ? 0 : (n >> (3 + lg[s])) * s); NEED(c->shadow ? c->shadow : mem(c, ea, s, k != 4)); } else p = rp(c, i, i->rm, s);
      n &= 8 * s - 1; a = ld(p, s); u64 bit = 1ull << n; set_flags(c, (get_flags(c) & ~F_CF) | (a >> n & 1));
      if (k == 4) DONE(); v = k == 5 ? a | bit : k == 6 ? a & ~bit : a ^ bit; WRM(v, s); DONE(); }
    case 0xA4: case 0xA5: case 0xAC: case 0xAD: {
      NEED(RM(s, 1)); a = ld(p, s); b = ld(rp(c, i, r, s), s); u32 n = (op & 1 ? (u32)c->r[RCX] : (u32)i->imm) & (s == 8 ? 63 : 31); int bits = 8 * s;
      if (!n) { WRM(a, s); DONE(); } if (n > bits) DONE();
      if (op < 0xA8) { v = ((a << n) | (n == bits ? b : b >> (bits - n))) & msk(s); if (n == 64) v = b; cc(c, CC_SHL, s, v, ((a << (n - 1)) | (n > 1 ? b >> (bits - n + 1) : 0)) & msk(s)); }
      else { v = ((a >> n) | (b << (bits - n))) & msk(s); cc(c, CC_SAR, s, v, ((a >> (n - 1)) | (n > 1 ? b << (bits - n + 1) : 0)) & msk(s)); }
      WRM(v, s); DONE(); }
    case 0xAF: NEED(RM(s, 0)); a = c->r[r] & msk(s); b = ld(p, s); wr(c, i, r, (a * b) & msk(s), s); cc(c, CC_IMUL, s, a, b); DONE();
    case 0xB0: case 0xB1: if (op == 0xB0) s = 1; NEED(RM(s, 1)); a = c->r[RAX] & msk(s); b = ld(p, s); v = ld(rp(c, i, r, s), s);
      cc(c, CC_SUB, s, a, b); if (a == b) WRM(v, s); else wr(c, i, RAX, b, s); DONE();
    case 0xB6: case 0xB7: { int z = op == 0xB6 ? 1 : 2; NEED(RM(z, 0)); wr(c, i, r, ld(p, z), s); DONE(); }
    case 0xBE: case 0xBF: { int z = op == 0xBE ? 1 : 2; NEED(RM(z, 0)); wr(c, i, r, (u64)sx(ld(p, z), z) & msk(s), s); DONE(); }
    case 0xBC: case 0xBD: NEED(RM(s, 0)); a = ld(p, s); cc(c, CC_LOGIC, s, a, 0);   // the profile has no BMI/LZCNT: REP is ignored
      if (a) wr(c, i, r, op == 0xBC ? __builtin_ctzll(a) : 63 - __builtin_clzll(a), s); DONE();
    case 0xC0: case 0xC1: if (op == 0xC0) s = 1; NEED(RM(s, 1)); a = ld(p, s); b = ld(rp(c, i, r, s), s); v = alu(c, 0, a, b, s); wr(c, i, r, a, s); if (i->mem || i->rm != r || s == 1) WRM(v, s); else wr(c, i, r, v, s); DONE();
    case 0xC3: if (i->osz || i->rep || !i->mem) UD(); NEED(RM(s, 1)); st(p, c->r[r], s); DONE();
    case 0xC7: { if ((r & 7) != 1 || !i->mem || s == 8) UD(); NEED(RM(8, 1)); a = ld(p, 8); v = (u32)c->r[RAX] | c->r[RDX] << 32; u32 f = get_flags(c) & ~F_ZF;
      if (a == v) { st(p, (u32)c->r[RBX] | c->r[RCX] << 32, 8); f |= F_ZF; } else { st(p, a, 8); c->r[RAX] = (u32)a; c->r[RDX] = a >> 32; } set_flags(c, f); DONE(); }
    case 0xC8 ... 0xCF: { int q = (op & 7) | (i->rex & 1) << 3; c->r[q] = s == 8 ? __builtin_bswap64(c->r[q]) : __builtin_bswap32(c->r[q]); DONE(); }
  }
  return exec_sse(c, i);
}

int decode_marked(cpu *c, u64 ip, insn *i) {
  mem_mark_code(ip); int r = decode(c, ip, i); if (!r && (i->next - 1) >> 12 != ip >> 12) { mem_mark_code(i->next - 1); r = decode(c, ip, i); } return r;
}
// Decode cache, valid while its pages are unchanged.
int step(cpu *c) {
  c->shn = 0;   // translated code left between its check and its store
  dcent *dc = THR(c)->dc; u32 h = (c->rip ^ c->rip >> 13) & (DC - 1); insn *i = &dc[h].i;
  if (i->ip != c->rip || dc[h].gen != igen(i->ip, i->next) || !i->len) {
    i->len = 0; if (decode_marked(c, c->rip, i)) { i->len = 0; return -1; } dc[h].gen = igen(i->ip, i->next);
    if (mt) { u32 g = dc[h].gen; if (decode_marked(c, c->rip, i)) { i->len = 0; return -1; } if (g != igen(i->ip, i->next)) dc[h].gen = g - 1; }   // changed while being read: do not keep
  }
  int r = exec_insn(c, i); if (c->shl) sh_end(c, r >= 0); return r;
}
