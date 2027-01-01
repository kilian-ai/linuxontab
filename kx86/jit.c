// x86-64 -> wasm translator. A region is the set of blocks reachable from a hot
// address through direct jumps. Guest registers live in wasm locals for the
// whole region and the CFG becomes structured wasm (Ramsey, "Beyond Relooper"),
// so the browser's optimizing compiler sees ordinary loops. Direct calls are
// inlined: each call site gets its own copy of the callee's blocks (a context),
// and ret compares the popped address with the expected one.
//
// Precision rule: within one x86 instruction every check that can leave the
// region happens before any guest state changes. A failed check exits with rip
// at that instruction and the interpreter redoes it, raising the exact fault.
#include "kx.h"
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <unistd.h>
enum { MAXI = 900, MAXB = 250, MAXCTX = 48, MAXDEPTH = 4 };

// ---- byte emitter ----
typedef struct { u8 *p; u32 n, cap; } buf;
static buf B; static int depth, overflow;
static void b1(int v) { if (B.n < B.cap) B.p[B.n++] = v; else overflow = 1; }
static void uleb(buf *o, u64 v) { do { u8 x = v & 127; v >>= 7; if (o->n < o->cap) o->p[o->n++] = x | (v ? 128 : 0); } while (v); }
static void ul(u64 v) { uleb(&B, v); }
static void sl(i64 v) { for (;;) { u8 x = v & 127; v >>= 7; if ((v == 0 && !(x & 64)) || (v == -1 && (x & 64))) { b1(x); return; } b1(x | 128); } }
enum { L_CPU, L_R = 1, L_CCD = 17, L_CCS, L_EA, L_T0, L_T1, L_T2, L_T3, L_SV, L_HE, L_IP, L_CCOP, L_BUD, L_SLOW, L_D, L_X, L_V = L_X + 16, L_FD, L_FS };
static void lget(int l) { b1(0x20); ul(l); } static void lset(int l) { b1(0x21); ul(l); } static void ltee(int l) { b1(0x22); ul(l); }
static void c32(i32 v) { b1(0x41); sl(v); } static void c64(i64 v) { b1(0x42); sl(v); }
static void op(int o) { b1(o); } static void simd(int o) { b1(0xFD); ul(o); }
enum { WRAP = 0xA7, EXTU = 0xAD, EXTS = 0xAC, I64ADD = 0x7C, I64SUB, I64MUL, I64DIVS, I64DIVU, I64REMS, I64REMU, I64AND, I64OR, I64XOR, I64SHL, I64SHRS, I64SHRU, I64ROTL, I64ROTR,
  I32EQZ = 0x45, I32EQ, I32NE, I32LTS = 0x48, I32LES = 0x4C, I64EQZ = 0x50, I64EQ, I64NE, I64LTS, I64LTU, I64GTS, I64GTU, I64LES, I64LEU, I64GES, I64GEU, I32SHRU = 0x76, I32AND = 0x71, I32OR = 0x72, SELECT = 0x1B };
static void iff(void) { b1(0x04); b1(0x40); depth++; } static void els(void) { b1(0x05); } static void end(void) { b1(0x0B); depth--; }
static void block(void) { b1(0x02); b1(0x40); depth++; } static void loop(void) { b1(0x03); b1(0x40); depth++; }
static void br(int label) { b1(0x0C); ul(depth - label); }   // label = depth right after opening it
enum { T_REGION, T_MEM, T_COND, T_STEP, T_MULHI, T_REP, T_CHK = 7, T_LD, T_ST, T_NEXT };
// Functions every module starts with (see jit_helpers), so their indices are fixed.
enum { H_CHK, H_LD = H_CHK + 20, H_ST = H_LD + 3, H_NEXT = H_ST + 3 };
static void callh(int f) { b1(0x10); ul(f); }
static void calli(int type, void *fn) { c32((i32)(uintptr_t)fn); b1(0x11); ul(type); ul(0); }
static void memarg(u64 off) { ul(0); ul(off); }

// ---- region state ----
typedef struct { int first, last, taken, fall, idom, rpo, nfwd, isloop, label; u64 takenip, fallip; } blk;
static insn I[MAXI]; static int nI; static blk K[MAXB]; static int nK; static int order[MAXB], nO;
static u32 used, dirty, xused, xdirty, Mu, Md, Mxu, Mxd; static int CO; static int Lexit, Lslow, need; static const insn *cur; static int curblk;
static u32 gv;   // variant being generated
static int tier; // 1 = compact: calls helpers, nothing inlined, only blocks that have run. 2 = everything inline, for regions found to be hot.
static u64 base;
static int ord;   // the current memory operand needs x86 (TSO) ordering
static u64 st_time, st_hot;
static u64 st_regions, st_insns, st_bytes, st_fail, st_fallback; static u32 fbhist[1024];

static void rget(int r) { used |= 1 << r; lget(L_R + r); } static void rset(int r) { used |= 1 << r; dirty |= 1 << r; lset(L_R + r); }
static void xget(int r) { xused |= 1 << r; lget(L_X + r); } static void xset(int r) { xused |= 1 << r; xdirty |= 1 << r; lset(L_X + r); }
static void exit_at(u64 ip) { c64(ip); lset(L_IP); br(Lexit); }
// Leave at the start of the current instruction. L_D says which one that is;
// mark() sets it, and is put in front of the instruction once this was used.
static void exit_if(void) { need = 1; b1(0x0D); ul(depth - Lslow); }
static void mark(u32 at, u64 ip) {
  i64 d = ip - base; if (d != (i32)d || B.n + 16 > B.cap) { overflow = 1; return; }
  u32 n = B.n; c32(d); lset(L_D); u32 k = B.n - n; u8 t[16]; memcpy(t, B.p + n, k); memmove(B.p + at + k, B.p + at, n - at); memcpy(B.p + at, t, k);
}
static u64 msk(int s) { return s == 8 ? ~0ull : (1ull << 8 * s) - 1; }
static void mask(int s) { if (s < 8) { c64(msk(s)); op(I64AND); } }
static void sxt(int s) { if (s == 4) op(0xC4); else if (s == 2) op(0xC3); else if (s == 1) op(0xC2); }   // i64.extendN_s
static int hi8(const insn *i, int r, int s) { return s == 1 && !i->rex && r >= 4 && r < 8; }
static void rd(const insn *i, int r, int s) { if (hi8(i, r, s)) { rget(r - 4); c64(8); op(I64SHRU); } else rget(r); mask(s); }
static void wr(const insn *i, int r, int s) {   // value on the stack, zero-extended to size s
  if (s >= 4) { rset(r); return; }
  int h = hi8(i, r, s); if (h) { c64(8); op(I64SHL); r -= 4; }
  lset(L_T3); rget(r); c64(~(msk(s) << (h ? 8 : 0))); op(I64AND); lget(L_T3); op(I64OR); rset(r);
}
// Threads share memory and x86 promises TSO. Aligned accesses become wasm
// atomics (ldar/stlr on ARM hosts) once the process has a second thread.
// rsp-based operands stay plain: a stack slot is ordered by the flag or lock
// through which another thread learned of it.
static void ea(const insn *i, int lea) {
  int any = 0; if (!lea) ord = gv & 1 && !(i->base == RSP && i->index < 0 && !i->seg);
  if (i->base >= 0) { rget(i->base); any = 1; }
  if (i->index >= 0) { rget(i->index); if (i->scale) { c64(i->scale); op(I64SHL); } if (any) op(I64ADD); any = 1; }
  if (!any) c64(i->disp); else if (i->disp) { c64(i->disp); op(I64ADD); }
  if (i->asz) { c64(0xffffffffll); op(I64AND); }
  if (i->seg && !lea) { lget(L_CPU); b1(0x29); memarg(i->seg == 4 ? offsetof(cpu, fs) : offsetof(cpu, gs)); op(I64ADD); }
}
static u32 h_mem(cpu *c, u64 a, u32 n, u32 need) {
  // arena address of the operand, or 0 to leave
  // The common case of sh_xlat, in one piece: an aligned load or store below 4 GiB.
  u32 o = a & 4095, x; if (sva && !(a >> 32) && (x = sva[a >> 12]) && n <= 8 && !(a & n - 1) && c->shf && c->scr && (need == P_W ? (pp[a >> 12] & (P_W | P_CODE)) == P_W : pp[a >> 12] & P_R) && sh_looked + 1 < sh_lookat) {
    sh_looked++; u8 *p = gbase + c->scr + o; x += o; if (need == P_W) c->shn = n, c->sha = x;
    u64 v = ((u64 (*)(u32, u32))(uintptr_t)c->shf)(x, n); if (n == 8) *(u64 *)p = v; else if (n == 4) *(u32 *)p = v; else if (n == 1) *p = v; else *(u16 *)p = v; return c->scr + o;
  }
  u32 f = mem_span(a, n); if (!f || a >> 47) return 0; u8 pr = pp[f >> 12] | pp[(f + n - 1) >> 12]; if (need == P_W && pr & P_CODE) return 0;   // self-modifying store: interpreter
  if (pr & P_COH) return sh_xlat(c, f, n, need == P_W);   // shared with another process: a copy
  int ok = mem_check(c, a, n, need); c->sig = 0; return ok ? f : 0;
}
static u32 h_put(cpu *c, u64 x) { sh_put(c); return 0; }
static int stored;   // the current instruction had a store checked
static void putback(void) { if (stored && gv & 16) { lget(L_CPU); b1(0x28); memarg(offsetof(cpu, shn)); iff(); lget(L_CPU); c64(0); calli(T_STEP, h_put); op(0x1A); end(); } stored = 0; }
static void els(void);
// L_EA must be accessible, else leave. Afterwards it is an arena address, which
// differs from the guest address for high operands (only looked up in programs
// that have any).
static void check(int n, int w) {
  int bits = n == 1 ? (w ? Q_W : Q_R) : (w ? Q_WN : Q_RN), z = n == 1 ? 0 : n == 2 ? 1 : n == 4 ? 2 : n == 8 ? 3 : n == 16 ? 4 : -1, f = H_CHK + (gv & 2 ? 10 : 0) + w * 5 + z; stored |= w;
  if (tier == 1 && z >= 0) { lget(L_CPU); lget(L_EA); callh(f); ltee(L_EA); op(I64EQZ); exit_if(); return; }
  if (gv & 2) {
    lget(L_EA); c64(0xffffffffll); op(I64GTU); iff();
    lget(L_EA); c64(13); op(I64SHRU); op(WRAP); c32((HTLB - 1) << 3); op(I32AND); b1(0x29); memarg((uintptr_t)htlb); ltee(L_HE);
    c64(20); op(I64SHRU); lget(L_EA); c64(16); op(I64SHRU); op(I64NE);
    lget(L_HE); op(WRAP); c32(0xfffff); op(I32AND); lget(L_EA); op(WRAP); c32(12); op(I32SHRU); c32(15); op(I32AND); op(I32OR); b1(0x2D); memarg((uintptr_t)pf); c32(bits << 4); op(I32AND); op(I32EQZ); op(I32OR);
    iff(); lget(L_CPU); lget(L_EA); if (z >= 0) callh(f); else { c32(n); c32(w ? P_W : P_R); calli(T_MEM, h_mem); op(EXTU); } ltee(L_EA); op(I64EQZ); exit_if();
    els(); lget(L_HE); c64(0xfffff); op(I64AND); c64(12); op(I64SHL); lget(L_EA); c64(65535); op(I64AND); op(I64ADD); lset(L_EA); end();
    els();
  }
  if (!(gv & 2)) { lget(L_EA); c64(0xffffffffll); op(I64GTU); }
  lget(L_EA); op(WRAP); c32(12); op(I32SHRU); b1(0x2D); memarg((uintptr_t)pf); c32(bits); op(I32AND); op(I32EQZ); if (!(gv & 2)) op(I32OR);
  iff(); lget(L_CPU); lget(L_EA); if (z >= 0) callh(f); else { c32(n); c32(w ? P_W : P_R); calli(T_MEM, h_mem); op(EXTU); } ltee(L_EA); op(I64EQZ); exit_if(); end();
  if (gv & 2) end();
}
static void addr(void) { lget(L_EA); op(WRAP); }
static void amemarg(int s) { ul(s == 8 ? 3 : s == 4 ? 2 : s == 2 ? 1 : 0); ul((uintptr_t)gbase); }
static void aop(int base, int s) { b1(0xFE); ul(base + (s == 8 ? 1 : s == 1 ? 4 : s == 2 ? 5 : 6)); amemarg(s); }   // i64 atomic; base = i32 form
static void aligned(int s, int ty) { addr(); c32(s - 1); op(I32AND); op(I32EQZ); b1(0x04); b1(ty); depth++; }
static void load1(int s) { addr(); b1(s == 8 ? 0x29 : s == 4 ? 0x35 : s == 2 ? 0x33 : 0x31); memarg((uintptr_t)gbase); }
static void load(int s) {
  if (!ord) { load1(s); return; } if (s == 1) { addr(); aop(0x10, 1); return; }
  if (tier == 1) { addr(); callh(H_LD + (s == 2 ? 0 : s == 4 ? 1 : 2)); return; }
  aligned(s, 0x7E); addr(); aop(0x10, s); els(); load1(s); end();
}
static void store1(int s) { b1(s == 8 ? 0x37 : s == 4 ? 0x3E : s == 2 ? 0x3D : 0x3C); memarg((uintptr_t)gbase); }
static void store(int s) {   // address and value are on the stack
  if (!ord) { store1(s); return; } if (s == 1) { aop(0x17, 1); return; }
  if (tier == 1) { callh(H_ST + (s == 2 ? 0 : s == 4 ? 1 : 2)); return; }
  lset(L_SV); op(0x1A); aligned(s, 0x40); addr(); lget(L_SV); aop(0x17, s); els(); addr(); lget(L_SV); store1(s); end();
}
static void rm(const insn *i, int s, int w) { if (i->mem) { ea(i, 0); lset(L_EA); check(s, w); load(s); } else rd(i, i->rm, s); }
static void wrm(const insn *i, int s, int l) { if (i->mem) { addr(); lget(l); store(s); } else { lget(l); wr(i, i->rm, s); } }
static int lg2(int s) { return s == 8 ? 3 : s == 4 ? 2 : s == 2 ? 1 : 0; }
static void setcc_(int kind, int s) { CO = CCOP(kind, lg2(s)); c32(CO); lset(L_CCOP); }

static int h_cond(u32 op, u64 d, u64 s, int cc) { return cc == 16 ? (int)cc_flags(op, d, s) : cc_cond(op, d, s, cc); }
static void allflags(void) { lget(L_CCOP); lget(L_CCD); lget(L_CCS); c32(16); calli(T_COND, h_cond); }
// Push an i32 condition. Uses the statically known flag source when there is one.
static void cond(int cc) {
  int neg = cc & 1, k = CO >> 2, s = 1 << (CO & 3), done = 1; cc >>= 1;
  if (CO < 0) done = 0;
  else if (k == CC_EFLAGS) { static const int m[8] = {F_OF, F_CF, F_ZF, F_CF | F_ZF, F_SF, F_PF, 0, 0}; if (m[cc]) { lget(L_CCS); op(WRAP); c32(m[cc]); op(I32AND); c32(0); op(I32NE); } else done = 0; }
  else if (k == CC_SUB) {
    if (cc >= 1 && cc <= 3) { lget(L_CCD); lget(L_CCS); op(cc == 1 ? I64LTU : cc == 2 ? I64EQ : I64LEU); }
    else if (cc >= 6) { lget(L_CCD); sxt(s); lget(L_CCS); sxt(s); op(cc == 6 ? I64LTS : I64LES); }
    else if (cc == 4) { lget(L_CCD); lget(L_CCS); op(I64SUB); sxt(s); c64(0); op(I64LTS); }
    else done = 0;
  } else if (k == CC_LOGIC) {
    if (cc == 0 || cc == 1) c32(0); else if (cc == 2 || cc == 3) { lget(L_CCD); op(I64EQZ); }
    else if (cc != 5) { lget(L_CCD); sxt(s); c64(0); op(cc == 7 ? I64LES : I64LTS); } else done = 0;
  } else if (k == CC_IMUL) done = 0;
  else if (cc == 2) { lget(L_CCD); op(I64EQZ); }
  else if (cc == 4) { lget(L_CCD); sxt(s); c64(0); op(I64LTS); }
  else if (cc == 1 && k == CC_ADD) { lget(L_CCD); lget(L_CCS); op(I64LTU); }
  else if (cc == 1 && (k == CC_INC || k == CC_DEC)) { lget(L_CCS); op(WRAP); }
  else done = 0;
  if (!done) { lget(L_CCOP); lget(L_CCD); lget(L_CCS); c32(cc * 2); calli(T_COND, h_cond); }
  if (neg) op(I32EQZ);
}

// ---- flags liveness, within one block ----
static int flags_rw(const insn *i) {   // 1 = reads (or unknown), 2 = overwrites all without reading, 0 = neither
  int o = i->op;
  if (i->map == 0) {
    if (o < 0x40) { int k = o >> 3 & 7; return k == 2 || k == 3 ? 1 : 2; }
    if ((o >= 0x50 && o <= 0x5F) || o == 0x63 || o == 0x68 || o == 0x6A || (o >= 0x86 && o <= 0x8D) || (o >= 0x90 && o <= 0x99) || (o >= 0xB0 && o <= 0xBF) || o == 0xC6 || o == 0xC7 || o == 0xC9 || o == 0xA4 || o == 0xA5 || o == 0xAA || o == 0xAB) return 0;
    if (o == 0x80 || o == 0x81 || o == 0x83) { int k = i->reg & 7; return k == 2 || k == 3 ? 1 : 2; }
    if (o == 0x84 || o == 0x85 || o == 0xA8 || o == 0xA9 || o == 0x69 || o == 0x6B) return 2;
    if (o == 0xF6 || o == 0xF7) { int k = i->reg & 7; return k == 2 ? 0 : k < 6 ? 2 : 0; }
    if (o == 0xE8 || o == 0xC3 || o == 0xC2) return 2;   // psABI: flags are not preserved across calls (see README)
    return 1;
  }
  if (i->map == 1) { if (o == 0xAF || o == 0x2E || o == 0x2F) return 2; if (o == 0xB6 || o == 0xB7 || o == 0xBE || o == 0xBF || o == 0x1F || (o >= 0x10 && o <= 0x17) || (o >= 0x28 && o <= 0x2D) || (o >= 0x50 && o <= 0x7F) || o == 0xEF || (o >= 0xC8 && o <= 0xCF)) return 0; }
  return 1;
}
static int flags_dead(const insn *i) {
  for (const insn *j = i + 1; j <= &I[K[curblk].last]; j++) { int f = flags_rw(j); if (f == 2) return 1; if (f == 1) return 0; } return 0;
}

// What may still be read of the flags i sets: 0 nothing, 1 only CF (carry chains), 2 anything.
static int flags_need(const insn *i) {
  int cf = 0, rest = 1;
  for (const insn *j = i + 1; j <= &I[K[curblk].last]; j++) {
    int o = j->op, m = j->map, k = j->reg & 7;
    if (!m && (o == 0xFE || o == 0xFF) && k < 2) { rest = 0; continue; }   // inc and dec replace all but CF
    if (!m && ((o < 0x40 && ((o >> 3 & 6) == 2) && (o & 7) < 6) || ((o == 0x80 || o == 0x81 || o == 0x83) && (k & 6) == 2))) return 1;   // adc, sbb
    if (m == 1 && ((o & ~1) == 0x42 || (o & ~1) == 0x92)) { cf = 1; continue; }   // cmovc, setc
    int f = flags_rw(j); if (f == 2) return cf; if (f == 1) break;
  }
  return 1 + rest;
}

// ---- interpreter fallback for a single instruction, staying in the region ----
static u32 h_step(cpu *c, u64 ip) { c->rip = ip; int r; do r = step(c); while (!r && c->rip == ip); return r; }
static void spill(u32 r, u32 x) {
  for (int k = 0; k < 16; k++) if (r >> k & 1) { lget(L_CPU); lget(L_R + k); b1(0x37); memarg(offsetof(cpu, r) + 8 * k); }
  for (int k = 0; k < 16; k++) if (x >> k & 1) { lget(L_CPU); lget(L_X + k); simd(0x0B); memarg(offsetof(cpu, x) + 16 * k); }
  lget(L_CPU); lget(L_CCD); b1(0x37); memarg(offsetof(cpu, ccd)); lget(L_CPU); lget(L_CCS); b1(0x37); memarg(offsetof(cpu, ccs)); lget(L_CPU); lget(L_CCOP); b1(0x36); memarg(offsetof(cpu, ccop));
}
static void fill(u32 r, u32 x) {
  for (int k = 0; k < 16; k++) if (r >> k & 1) { lget(L_CPU); b1(0x29); memarg(offsetof(cpu, r) + 8 * k); lset(L_R + k); }
  for (int k = 0; k < 16; k++) if (x >> k & 1) { lget(L_CPU); simd(0x00); memarg(offsetof(cpu, x) + 16 * k); lset(L_X + k); }
  lget(L_CPU); b1(0x29); memarg(offsetof(cpu, ccd)); lset(L_CCD); lget(L_CPU); b1(0x29); memarg(offsetof(cpu, ccs)); lset(L_CCS); lget(L_CPU); b1(0x28); memarg(offsetof(cpu, ccop)); lset(L_CCOP);
}
static void fallback(const insn *i) {
  fbhist[(i->map & 3) << 8 | i->op]++;
  spill(Md, Mxd); lget(L_CPU); c64(i->ip); calli(T_STEP, h_step); b1(0x04); b1(0x40); depth++;
  lget(L_CPU); lget(L_BUD); b1(0x36); memarg(offsetof(cpu, budget)); b1(0x0F); end();   // exception pending: cpu state is complete
  fill(Mu, Mxu); if (flags_rw(i) != 0) CO = -1;
}

// ---- SSE ----
static void xaddr(const insn *i, int n, int w, int align) { ea(i, 0); lset(L_EA); if (align) { lget(L_EA); op(WRAP); c32(15); op(I32AND); exit_if(); } check(n, w); }
static void xrm(const insn *i, int align) { if (i->mem) { xaddr(i, 16, 0, align); addr(); simd(0); memarg((uintptr_t)gbase); } else xget(i->rm); }
static void shuf(const u8 *l) { simd(0x0D); for (int k = 0; k < 16; k++) b1(l[k]); }
static void vzero(void) { simd(0x0C); for (int k = 0; k < 16; k++) b1(0); }
static void fsrc(const insn *i, int d) {   // scalar float operand
  if (i->mem) { xaddr(i, d ? 8 : 4, 0, 0); addr(); b1(d ? 0x2B : 0x2A); memarg((uintptr_t)gbase); } else { xget(i->rm); simd(d ? 0x21 : 0x1F); b1(0); }
}
static int sse(const insn *i) {   // 1 if translated
  int o = i->op, pfx = i->rep ? i->rep : i->osz ? 0x66 : 0, d = i->reg;
  switch (o) {
    case 0x10: case 0x11: if (pfx == 0xF2 || pfx == 0xF3) {
        int q = pfx == 0xF2; if (o == 0x10) { if (i->mem) { xaddr(i, q ? 8 : 4, 0, 0); addr(); simd(q ? 0x5D : 0x5C); memarg((uintptr_t)gbase); xset(d); } else { xget(d); xget(i->rm); simd(q ? 0x1D : 0x1B); b1(0); simd(q ? 0x1E : 0x1C); b1(0); xset(d); } }
        else if (i->mem) { xaddr(i, q ? 8 : 4, 1, 0); addr(); xget(d); if (q) { simd(0x1D); b1(0); } else { simd(0x1B); b1(0); op(EXTU); } store(q ? 8 : 4); } else { xget(i->rm); xget(d); simd(q ? 0x1D : 0x1B); b1(0); simd(q ? 0x1E : 0x1C); b1(0); xset(i->rm); } return 1; }
      // fall through
    case 0x28: case 0x29: case 0x6F: case 0x7F: {
      if (o == 0x28 || o == 0x29) { if (i->rep) return 0; } if (o == 0x6F || o == 0x7F) { if (pfx != 0x66 && pfx != 0xF3) return 0; }
      int al = o == 0x28 || o == 0x29 || (o > 0x60 && pfx == 0x66), st = o == 0x11 || o == 0x29 || o == 0x7F;
      if (!st) { xrm(i, al); xset(d); } else if (i->mem) { xaddr(i, 16, 1, al); addr(); xget(d); simd(0x0B); memarg((uintptr_t)gbase); } else { xget(d); xset(i->rm); } return 1; }
    case 0xF0: if (pfx != 0xF2 || !i->mem) return 0; xrm(i, 0); xset(d); return 1;
    case 0x12: case 0x16: if (i->rep) {
        static const u8 m[3][16] = {{0, 1, 2, 3, 0, 1, 2, 3, 8, 9, 10, 11, 8, 9, 10, 11}, {4, 5, 6, 7, 4, 5, 6, 7, 12, 13, 14, 15, 12, 13, 14, 15}, {0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7}};
        if (pfx == 0xF2 && o == 0x16) return 0; if (pfx == 0xF2 && i->mem) { xaddr(i, 8, 0, 0); addr(); simd(0x5D); memarg((uintptr_t)gbase); } else xrm(i, pfx == 0xF3);
        lset(L_V); lget(L_V); lget(L_V); shuf(m[pfx == 0xF2 ? 2 : o == 0x16]); xset(d); return 1; }
      if (i->rep || (!i->mem && pfx)) return 0; if (i->mem) { xaddr(i, 8, 0, 0); xget(d); load(8); } else { xget(d); xget(i->rm); simd(0x1D); b1(o == 0x12); } simd(0x1E); b1(o == 0x16); xset(d); return 1;
    case 0x13: case 0x17: if (i->rep || !i->mem) return 0; xaddr(i, 8, 1, 0); addr(); xget(d); simd(0x1D); b1(o == 0x17); store(8); return 1;
    case 0x7E: if (pfx == 0xF3) { if (i->mem) { xaddr(i, 8, 0, 0); addr(); simd(0x5D); memarg((uintptr_t)gbase); } else { vzero(); xget(i->rm); simd(0x1D); b1(0); simd(0x1E); b1(0); } xset(d); return 1; }
      if (pfx != 0x66) return 0; { int s = i->size == 8 ? 8 : 4; if (i->mem) { xaddr(i, s, 1, 0); addr(); xget(d); simd(0x1D); b1(0); store(s); } else { xget(d); simd(0x1D); b1(0); mask(s); rset(i->rm); } return 1; }
    case 0xD6: if (pfx != 0x66) return 0; if (i->mem) { xaddr(i, 8, 1, 0); addr(); xget(d); simd(0x1D); b1(0); store(8); } else { vzero(); xget(d); simd(0x1D); b1(0); simd(0x1E); b1(0); xset(i->rm); } return 1;
    case 0x6E: if (pfx != 0x66) return 0; { int s = i->size == 8 ? 8 : 4; rm(i, s, 0); lset(L_T0); vzero(); lget(L_T0); simd(0x1E); b1(0); xset(d); return 1; }
    case 0x2A: if (!i->rep) return 0; { int s = i->size == 8 ? 8 : 4, q = pfx == 0xF2; rm(i, s, 0); sxt(s); lset(L_T0); xget(d); lget(L_T0); b1(q ? 0xB9 : 0xB4); simd(q ? 0x22 : 0x20); b1(0); xset(d); return 1; }
    case 0x2C: if (!i->rep) return 0; { int q = pfx == 0xF2; fsrc(i, q); if (!q) b1(0xBB); ltee(L_FD); b1(0x9D); ltee(L_FD);   // f64.trunc
        double lo = i->size == 8 ? -0x1p63 : -0x1p31, hi = -lo; b1(0x44); for (int k = 0; k < 8; k++) b1(((u8 *)&lo)[k]); b1(0x66); lget(L_FD); b1(0x44); for (int k = 0; k < 8; k++) b1(((u8 *)&hi)[k]); b1(0x63); op(I32AND); op(I32EQZ); exit_if();
        lget(L_FD); b1(0xB0); mask(i->size); rset(d); return 1; }
    case 0x2E: case 0x2F: if (i->rep) return 0; { int q = pfx == 0x66; fsrc(i, q); if (!q) b1(0xBB); lset(L_FD); xget(d); simd(q ? 0x21 : 0x1F); b1(0); if (!q) b1(0xBB); lset(L_FS);
        c64(F_ZF | F_PF | F_CF); c64(F_ZF); c64(F_CF); c64(0); lget(L_FS); lget(L_FD); b1(0x63); op(SELECT); lget(L_FS); lget(L_FD); b1(0x61); op(SELECT);
        lget(L_FS); lget(L_FS); b1(0x62); lget(L_FD); lget(L_FD); b1(0x62); op(I32OR); op(SELECT); lset(L_CCS); CO = CC_EFLAGS; c32(0); lset(L_CCOP); return 1; }
    case 0x51: case 0x58: case 0x59: case 0x5C: case 0x5E: {
      int n = o == 0x51 ? 0 : o == 0x58 ? 1 : o == 0x59 ? 3 : o == 0x5C ? 2 : 4;
      if (i->rep) { int q = pfx == 0xF2; fsrc(i, q); if (!q) b1(0xBB); lset(L_FD); static const u8 f8[5] = {0x9F, 0xA0, 0xA1, 0xA2, 0xA3}, f4[5] = {0x91, 0x92, 0x93, 0x94, 0x95};
        if (n) { xget(d); simd(q ? 0x21 : 0x1F); b1(0); } lget(L_FD); if (!q) b1(0xB6); b1(q ? f8[n] : f4[n]); if (!q) b1(0xBB); ltee(L_FD); lget(L_FD); b1(0x62); exit_if();   // NaN: the interpreter knows x86's rules
        xget(d); lget(L_FD); if (!q) b1(0xB6); simd(q ? 0x22 : 0x20); b1(0); xset(d); return 1; }
      static const u16 v8[5] = {0xEF, 0xF0, 0xF1, 0xF2, 0xF3}, v4[5] = {0xE3, 0xE4, 0xE5, 0xE6, 0xE7}; xrm(i, 1); lset(L_V); if (n) xget(d); lget(L_V); simd(pfx ? v8[n] : v4[n]); ltee(L_V); lget(L_V); simd(pfx ? 0x48 : 0x42); simd(0x53); exit_if(); lget(L_V); xset(d); return 1; }
    case 0x5D: case 0x5F: if (!i->rep) return 0; { int q = pfx == 0xF2; fsrc(i, q); if (!q) b1(0xBB); lset(L_FD); xget(d); simd(q ? 0x21 : 0x1F); b1(0); if (!q) b1(0xBB); lset(L_FS); lget(L_FS); lget(L_FD); lget(L_FS); lget(L_FD); b1(o == 0x5D ? 0x63 : 0x64); op(SELECT); lset(L_FD); lget(L_FD); lget(L_FD); b1(0x62); exit_if(); xget(d); lget(L_FD); if (!q) b1(0xB6); simd(q ? 0x22 : 0x20); b1(0); xset(d); return 1; }
    case 0x5A: if (!i->rep) return 0; { int q = pfx == 0xF2; fsrc(i, q); if (!q) b1(0xBB); ltee(L_FD); lget(L_FD); b1(0x62); exit_if(); xget(d); lget(L_FD); if (q) b1(0xB6); simd(q ? 0x20 : 0x22); b1(0); xset(d); return 1; }
    case 0x54 ... 0x57: if (i->rep) return 0; xrm(i, 1); lset(L_V); if (o == 0x55) { lget(L_V); xget(d); simd(0x4F); } else { xget(d); lget(L_V); simd(o == 0x54 ? 0x4E : o == 0x56 ? 0x50 : 0x51); } xset(d); return 1;
    case 0x14: case 0x15: case 0xC6: { if (i->rep) return 0; u8 l[16]; int m = i->imm, e[4];
      if (pfx) { e[0] = o == 0x14 ? 0 : o == 0x15 ? 1 : m & 1; e[1] = 2 + (o == 0x14 ? 0 : o == 0x15 ? 1 : m >> 1 & 1); for (int k = 0; k < 16; k++) l[k] = e[k / 8] * 8 + k % 8; }
      else { if (o == 0xC6) e[0] = m & 3, e[1] = m >> 2 & 3, e[2] = 4 + (m >> 4 & 3), e[3] = 4 + (m >> 6 & 3); else { int h = o == 0x15 ? 2 : 0; e[0] = h, e[1] = 4 + h, e[2] = h + 1, e[3] = 5 + h; } for (int k = 0; k < 16; k++) l[k] = e[k / 4] * 4 + k % 4; }
      xrm(i, 1); lset(L_V); xget(d); lget(L_V); shuf(l); xset(d); return 1; }
  }
  if (pfx != 0x66) return 0;
  static const struct { u8 o; u16 s; } t[] = {{0xDB, 0x4E}, {0xEB, 0x50}, {0xEF, 0x51}, {0xFC, 0x6E}, {0xF8, 0x71}, {0xFD, 0x8E}, {0xF9, 0x91}, {0xFE, 0xAE}, {0xFA, 0xB1}, {0xD4, 0xCE}, {0xFB, 0xD1},
    {0x74, 0x23}, {0x75, 0x2D}, {0x76, 0x37}, {0x64, 0x27}, {0x65, 0x31}, {0x66, 0x3B}, {0xDA, 0x77}, {0xDE, 0x79}, {0xD5, 0x95}, {0xEA, 0x96}, {0xEE, 0x98}, {0xDC, 0x70}, {0xD8, 0x73}, {0xEC, 0x6F}, {0xE8, 0x72},
    {0xED, 0x8F}, {0xDD, 0x90}, {0xE9, 0x92}, {0xD9, 0x93}, {0xE0, 0x7B}, {0xE3, 0x9B}, {0xF5, 0xBA}, {0x63, 0x65}, {0x67, 0x66}, {0x6B, 0x85}};
  for (u32 k = 0; k < sizeof t / sizeof *t; k++) if (t[k].o == o) { xrm(i, 1); lset(L_V); xget(d); lget(L_V); simd(t[k].s); xset(d); return 1; }
  if (o == 0xDF) { xrm(i, 1); xget(d); simd(0x4F); xset(d); return 1; }
  if (o == 0xF4) { xrm(i, 1); lset(L_V); xget(d); c64(0xffffffffll); simd(0x12); simd(0x4E); lget(L_V); c64(0xffffffffll); simd(0x12); simd(0x4E); simd(0xD5); xset(d); return 1; }
  if (o == 0xD7 && !i->mem) { xget(i->rm); simd(0x64); op(EXTU); rset(d); return 1; }
  if ((o >= 0x60 && o <= 0x62) || (o >= 0x68 && o <= 0x6A) || o == 0x6C || o == 0x6D) {
    int w = o >= 0x6C ? 8 : 1 << (o & 7 & 3), h = (o >= 0x68 && o <= 0x6A) || o == 0x6D; u8 l[16];
    for (int k = 0; k < 16; k++) { int e = k / w; l[k] = (e & 1 ? 16 : 0) + (h ? 8 : 0) + e / 2 * w + k % w; } xrm(i, 1); lset(L_V); xget(d); lget(L_V); shuf(l); xset(d); return 1; }
  if (o == 0x70) { u8 l[16]; for (int k = 0; k < 16; k++) l[k] = (i->imm >> k / 4 * 2 & 3) * 4 + k % 4; xrm(i, 1); ltee(L_V); lget(L_V); shuf(l); xset(d); return 1; }
  if (o >= 0x71 && o <= 0x73 && !i->mem) {
    int r = i->reg & 7, n = i->imm & 255, x = i->rm, w = o == 0x71 ? 16 : o == 0x72 ? 32 : 64;
    if (o == 0x73 && (r == 3 || r == 7)) { u8 l[16]; for (int k = 0; k < 16; k++) { int q = r == 3 ? k + n : k - n; l[k] = q >= 0 && q < 16 ? q : 16; } xget(x); vzero(); shuf(l); xset(x); return 1; }
    int s = r == 2 ? (w == 16 ? 0x8D : w == 32 ? 0xAD : 0xCD) : r == 6 ? (w == 16 ? 0x8B : w == 32 ? 0xAB : 0xCB) : r == 4 && w < 64 ? (w == 16 ? 0x8C : 0xAC) : 0; if (!s) return 0;
    if (n >= w) { if (r != 4) { vzero(); xset(x); return 1; } n = w - 1; } xget(x); c32(n); simd(s); xset(x); return 1;
  }
  return 0;
}

// Forward rep movs/stos on plain memory, without spilling registers. n is in
// bytes; the caller checked nothing, so 0 means "let the interpreter do it".
static u32 plain(u64 a, u64 n, int bit) { u32 f = a; if (a >> 32) { if (a >> 47 || !hi || !(f = mem_span(a, n))) return 0; bit <<= 4; } else if (a + n > glimit) return 0; for (u32 p = f >> 12; p <= (u32)(f + n - 1) >> 12; p++) if (!(pf[p] & bit)) return 0; return f; }   // arena address
static u32 h_movs(cpu *c, u64 d, u64 s, u64 n) {
  u32 x, y; if (!n) return 1; if (c->df || n > 1 << 24 || (d > s && d < s + n) || !(x = plain(d, n, Q_W)) || !(y = plain(s, n, Q_R))) return 0;
  memmove(gbase + x, gbase + y, n); return 1;
}
static u32 h_stos(cpu *c, u64 d, u64 v, u64 n, int s) {
  u32 x; if (!n) return 1; if (c->df || n > 1 << 24 || !(x = plain(d, n, Q_W))) return 0;
  u8 *p = gbase + x; if (s == 1) memset(p, (u8)v, n); else for (u64 k = 0; k < n; k += s) memcpy(p + k, &v, s); return 1;
}
static void rep(const insn *i) {   // cur->op is A4/A5/AA/AB with F3, no overrides
  int s = i->op & 1 ? i->size : 1, mv = i->op < 0xA8;
  rget(RCX); if (s > 1) { c64(lg2(s)); op(I64SHL); } lset(L_T0); rget(RCX); c64(1 << 24); op(I64GTU); exit_if();
  lget(L_CPU); rget(RDI); rget(mv ? RSI : RAX); lget(L_T0); if (mv) calli(T_REP, h_movs); else { c32(s); calli(T_REP + 1, h_stos); } op(I32EQZ); exit_if();
  rget(RDI); lget(L_T0); op(I64ADD); rset(RDI); if (mv) { rget(RSI); lget(L_T0); op(I64ADD); rset(RSI); } c64(0); rset(RCX);
}
static u64 h_smulhi(u64 a, u64 b) { return (__int128)(i64)a * (i64)b >> 64; }
// T0 op T1 -> T2, flags recorded
static void alu(int k, int s) {
  if (k == 0) { lget(L_T0); lget(L_T1); op(I64ADD); mask(s); ltee(L_T2); lset(L_CCD); lget(L_T1); lset(L_CCS); setcc_(CC_ADD, s); }
  else if (k == 5 || k == 7) { if (k == 5) { lget(L_T0); lget(L_T1); op(I64SUB); mask(s); lset(L_T2); } lget(L_T0); lset(L_CCD); lget(L_T1); lset(L_CCS); setcc_(CC_SUB, s); }
  else { lget(L_T0); lget(L_T1); op(k == 1 ? I64OR : k == 4 ? I64AND : I64XOR); ltee(L_T2); lset(L_CCD); setcc_(CC_LOGIC, s); }
}
// T0 +- T1 +- CF -> T2. Lazy flags have no room for the carry that came in, so
// if somebody may read the flags they are computed right away.
static void adc(int k, int s, const insn *i) {
  int sh = 8 * s - 1, sub = k == 3; lget(L_T0); lget(L_T1); cond(2); op(EXTU); op(I64ADD); op(sub ? I64SUB : I64ADD); mask(s); lset(L_T2); int need = flags_need(i); if (!need) return;
  // carry out of the top bit: add (a & b) | ((a | b) & ~r), subtract (~a & b) | ((~a | b) & r)
  for (int q = 0; q < 2; q++) { lget(L_T0); if (sub) { c64(-1); op(I64XOR); } lget(L_T1); op(q ? I64OR : I64AND); } lget(L_T2); if (!sub) { c64(-1); op(I64XOR); } op(I64AND); op(I64OR); c64(sh); op(I64SHRU); c64(1); op(I64AND); if (need == 1) goto set;
  lget(L_T0); lget(sub ? L_T1 : L_T2); op(I64XOR); lget(sub ? L_T0 : L_T1); lget(L_T2); op(I64XOR); op(I64AND); c64(sh); op(I64SHRU); c64(1); op(I64AND); c64(11); op(I64SHL); op(I64OR);
  lget(L_T0); lget(L_T1); op(I64XOR); lget(L_T2); op(I64XOR); c64(F_AF); op(I64AND); op(I64OR);
  lget(L_T2); op(I64EQZ); op(EXTU); c64(6); op(I64SHL); op(I64OR); lget(L_T2); c64(sh); op(I64SHRU); c64(7); op(I64SHL); op(I64OR);
  lget(L_T2); c64(255); op(I64AND); op(0x7B); c64(1); op(I64AND); c64(1); op(I64XOR); c64(2); op(I64SHL); op(I64OR);   // parity
  set: lset(L_CCS); c64(0); lset(L_CCD); CO = CC_EFLAGS; c32(0); lset(L_CCOP);
}
static void half(int l, int hi) { lget(l); c64(hi ? 32 : 0xffffffffll); op(hi ? I64SHRU : I64AND); }
static void mulhi(void) {   // high half of T0 * T1, unsigned, left on the stack; uses T2 and T3
  half(L_T0, 1); half(L_T1, 0); op(I64MUL); half(L_T0, 0); half(L_T1, 0); op(I64MUL); c64(32); op(I64SHRU); op(I64ADD); lset(L_T2);
  half(L_T0, 0); half(L_T1, 1); op(I64MUL); half(L_T2, 0); op(I64ADD); lset(L_T3);
  half(L_T0, 1); half(L_T1, 1); op(I64MUL); half(L_T2, 1); op(I64ADD); half(L_T3, 1); op(I64ADD);
}
static void push_(int l) { ord = 0; rget(RSP); c64(8); op(I64SUB); lset(L_EA); check(8, 1); addr(); lget(l); store(8); putback(); rget(RSP); c64(8); op(I64SUB); rset(RSP); }

// Locked read-modify-write with other threads around. Misaligned operands
// (split locks) leave for the interpreter.
static void lea_rmw(const insn *i, int s) { ea(i, 0); lset(L_EA); check(s, 1); stored = 0; if (gv & 16) { lget(L_CPU); b1(0x28); memarg(offsetof(cpu, shn)); exit_if(); } if (s > 1) { addr(); c32(s - 1); op(I32AND); exit_if(); } }
static void cmpxchg_tail(const insn *i, int s) {   // T0 = accumulator, T1 = memory
  lget(L_T0); lget(L_T1); op(I64NE); iff(); lget(L_T1); wr(i, RAX, s); end(); lget(L_T0); lset(L_CCD); lget(L_T1); lset(L_CCS); setcc_(CC_SUB, s);
}
static int lockop(const insn *i) {
  static const u8 rmw[8] = {0x1E, 0x33, 0, 0, 0x2C, 0x25, 0x3A, 0}; int o = i->op, r = i->reg, s = i->size, k, imm = 0;
  if (i->map == 0) {
    if (!(o & 1)) s = 1;
    if (o < 0x40) k = o >> 3 & 7; else if (o == 0x80 || o == 0x81 || o == 0x83) k = r & 7, imm = 1;
    else if (o == 0x86 || o == 0x87) { lea_rmw(i, s); addr(); rd(i, r, s); aop(0x41, s); wr(i, r, s); return 1; }
    else if (o == 0xFE || o == 0xFF) {
      k = r & 7; lea_rmw(i, s); cond(2); op(EXTU); lset(L_CCS); addr(); c64(k ? msk(s) : 1); aop(0x1E, s); c64(k ? -1 : 1); op(I64ADD); mask(s); lset(L_CCD); setcc_(k ? CC_DEC : CC_INC, s); return 1;
    } else return 0;
    if (k == 2 || k == 3) return 0;
    lea_rmw(i, s); if (imm) c64(i->imm & msk(s)); else rd(i, r, s); lset(L_T1);
    addr(); lget(L_T1); aop(rmw[k], s); lset(L_T0); alu(k, s); return 1;
  }
  if (i->map != 1) return 0;
  if (o == 0xC0 || o == 0xC1) { if (o == 0xC0) s = 1; lea_rmw(i, s); rd(i, r, s); lset(L_T1); addr(); lget(L_T1); aop(0x1E, s); lset(L_T0); alu(0, s); lget(L_T0); wr(i, r, s); return 1; }
  if (o == 0xB0 || o == 0xB1) { if (o == 0xB0) s = 1; lea_rmw(i, s); rget(RAX); mask(s); lset(L_T0); addr(); lget(L_T0); rd(i, r, s); aop(0x48, s); lset(L_T1); cmpxchg_tail(i, s); return 1; }
  if (o == 0xBA && s >= 4) {
    k = r & 7; u64 bit = 1ull << (i->imm & (8 * s - 1)); lea_rmw(i, s); allflags(); c32(~1); op(I32AND); op(EXTU); lset(L_T1);
    addr(); c64(k == 6 ? ~bit & msk(s) : bit); aop(k == 5 ? 0x33 : k == 6 ? 0x2C : 0x3A, s); c64(i->imm & (8 * s - 1)); op(I64SHRU); c64(1); op(I64AND); lget(L_T1); op(I64OR); lset(L_CCS); c64(0); lset(L_CCD); CO = CC_EFLAGS; c32(0); lset(L_CCOP); return 1;
  }
  return 0;
}

static void one1(const insn *i) {
  int o = i->op, s = i->size, r = i->reg; cur = i;
  if (gv & 17 && i->mem && (i->lock || (i->map == 0 && (o & 0xFE) == 0x86))) { if (lockop(i)) return; goto fb; }
  if (i->map == 0) {
    if (o < 0x40 && (o & 7) < 6) {
      int k = o >> 3 & 7, f = o & 7; if (!(f & 1)) s = 1;
      if (k == 6 && f < 4 && !i->mem && i->rm == r && s >= 4) { c64(0); rset(r); c64(0); lset(L_CCD); setcc_(CC_LOGIC, s); return; }
      if (f < 2) { rm(i, s, k != 7); lset(L_T0); rd(i, r, s); lset(L_T1); } else if (f < 4) { rm(i, s, 0); lset(L_T1); rd(i, r, s); lset(L_T0); } else { rget(RAX); mask(s); lset(L_T0); c64(i->imm & msk(s)); lset(L_T1); }
      if (k == 2 || k == 3) adc(k, s, i); else alu(k, s);
      if (k != 7) { if (f < 2) wrm(i, s, L_T2); else { lget(L_T2); wr(i, f < 4 ? r : RAX, s); } } return;
    }
    switch (o) {
      case 0x50 ... 0x57: if (i->osz) goto fb; rget((o & 7) | (i->rex & 1) << 3); lset(L_T0); push_(L_T0); return;
      case 0x68: case 0x6A: if (i->osz) goto fb; c64(i->imm); lset(L_T0); push_(L_T0); return;
      case 0x58 ... 0x5F: if (i->osz) goto fb; ord = 0; rget(RSP); lset(L_EA); check(8, 0); load(8); lset(L_T0); rget(RSP); c64(8); op(I64ADD); rset(RSP); lget(L_T0); rset((o & 7) | (i->rex & 1) << 3); return;
      case 0xC9: if (i->osz) goto fb; ord = 0; rget(RBP); lset(L_EA); check(8, 0); load(8); rget(RBP); c64(8); op(I64ADD); rset(RSP); rset(RBP); return;
      case 0x63: rm(i, 4, 0); if (s == 8) sxt(4); if (s == 2) goto bad; rset(r); return;
      case 0x69: case 0x6B: rm(i, s, 0); lset(L_T0); c64(i->imm & msk(s)); lset(L_T1); goto imul;
      case 0x80: case 0x81: case 0x83: { if (o == 0x80) s = 1; int k = r & 7; rm(i, s, k != 7); lset(L_T0); c64(i->imm & msk(s)); lset(L_T1); if (k == 2 || k == 3) adc(k, s, i); else alu(k, s); if (k != 7) wrm(i, s, L_T2); return; }
      case 0x84: case 0x85: if (o == 0x84) s = 1; rm(i, s, 0); if (i->mem || i->rm != r) { rd(i, r, s); op(I64AND); } lset(L_CCD); setcc_(CC_LOGIC, s); return;
      case 0xA8: case 0xA9: if (o == 0xA8) s = 1; rget(RAX); c64(i->imm & msk(s)); op(I64AND); lset(L_CCD); setcc_(CC_LOGIC, s); return;
      case 0x86: case 0x87: if (o == 0x86) s = 1; rm(i, s, 1); lset(L_T0); rd(i, r, s); lset(L_T2); wrm(i, s, L_T2); lget(L_T0); wr(i, r, s); return;
      case 0x88: case 0x89: if (o == 0x88) s = 1; if (i->mem) { ea(i, 0); lset(L_EA); check(s, 1); addr(); rget(hi8(i, r, s) ? r - 4 : r); if (hi8(i, r, s)) { c64(8); op(I64SHRU); } store(s); } else { rd(i, r, s); wr(i, i->rm, s); } return;
      case 0x8A: case 0x8B: if (o == 0x8A) s = 1; rm(i, s, 0); wr(i, r, s); return;
      case 0x8D: if (!i->mem) goto fb; ea(i, 1); mask(s); wr(i, r, s); return;
      case 0x90: if (i->rex & 1) goto fb; if (i->rep == 0xF3) { lget(L_BUD); c32(8192); b1(0x6B); lset(L_BUD); } return;   // PAUSE: leave the loop soon
      case 0xA4: case 0xA5: case 0xAA: case 0xAB: if (i->asz || i->seg || i->rep == 0xF2) goto fb; if (i->rep) { rep(i); return; }
        { int z = o & 1 ? s : 1, mv = o < 0xA8; lget(L_CPU); b1(0x28); memarg(offsetof(cpu, df)); exit_if();
          ord = gv & 1; if (mv) { rget(RSI); lset(L_EA); check(z, 0); load(z); lset(L_T0); } rget(RDI); lset(L_EA); check(z, 1); addr(); if (mv) lget(L_T0); else rget(RAX); store(z);
          if (mv) { rget(RSI); c64(z); op(I64ADD); rset(RSI); } rget(RDI); c64(z); op(I64ADD); rset(RDI); return; }
      case 0x98: rget(RAX); sxt(s / 2); mask(s); wr(i, RAX, s); return;
      case 0x99: rget(RAX); sxt(s); c64(63); op(I64SHRS); mask(s); wr(i, RDX, s); return;
      case 0xB0 ... 0xB7: c64(i->imm & 255); wr(i, (o & 7) | (i->rex & 1) << 3, 1); return;
      case 0xB8 ... 0xBF: c64(i->imm & msk(s)); wr(i, (o & 7) | (i->rex & 1) << 3, s); return;
      case 0xC6: case 0xC7: if (r & 7) goto fb; if (o == 0xC6) s = 1; if (i->mem) { ea(i, 0); lset(L_EA); check(s, 1); addr(); c64(i->imm & msk(s)); store(s); } else { c64(i->imm & msk(s)); wr(i, i->rm, s); } return;
      case 0xC0: case 0xC1: case 0xD0 ... 0xD3: {
        if (!(o & 1)) s = 1; int k = r & 7, cl = o >= 0xD2, n = o < 0xD0 ? i->imm & (s == 8 ? 63 : 31) : 1, dead = flags_dead(i); if (k == 6) k = 4;
        if (k == 2 || k == 3 || (k < 2 && (!dead || s < 4)) ) goto fb;
        if (!cl && !n) { if (s == 4 && !i->mem) { rd(i, i->rm, 4); rset(i->rm); } else if (i->mem) goto fb; return; }
        rm(i, s, 1); lset(L_T0);
        if (cl) { rget(RCX); c64(s == 8 ? 63 : 31); op(I64AND); lset(L_T1); } else { c64(n); lset(L_T1); }
        if (k < 2) { lget(L_T0); if (s == 4) { op(WRAP); lget(L_T1); op(WRAP); b1(k ? 0x78 : 0x77); op(EXTU); } else { lget(L_T1); op(k ? I64ROTR : I64ROTL); } lset(L_T2); }
        else if (cl) { lget(L_T0); if (k == 7) sxt(s); lget(L_T1); op(k == 4 ? I64SHL : k == 5 ? I64SHRU : I64SHRS); mask(s); lset(L_T2); }
        else { lget(L_T0); if (k == 7) sxt(s); if (n > 1) { c64(n - 1); op(k == 4 ? I64SHL : k == 5 ? I64SHRU : I64SHRS); } mask(s); ltee(L_CCS); if (k == 7) sxt(s); c64(1); op(k == 4 ? I64SHL : k == 5 ? I64SHRU : I64SHRS); mask(s); ltee(L_T2); lset(L_CCD); setcc_(k == 4 ? CC_SHL : CC_SAR, s); }
        if (cl && !dead && k >= 4) {   // a zero count leaves the flags alone
          lget(L_T1); op(I64EQZ); op(I32EQZ); iff(); lget(L_T0); if (k == 7) sxt(s); lget(L_T1); c64(1); op(I64SUB); op(k == 4 ? I64SHL : k == 5 ? I64SHRU : I64SHRS); mask(s); lset(L_CCS); lget(L_T2); lset(L_CCD); c32(CCOP(k == 4 ? CC_SHL : CC_SAR, lg2(s))); lset(L_CCOP); end(); CO = -1; }
        wrm(i, s, L_T2); return; }
      case 0xF6: case 0xF7: {
        if (o == 0xF6) s = 1; int k = r & 7;
        if (k < 2) { rm(i, s, 0); c64(i->imm & msk(s)); op(I64AND); lset(L_CCD); setcc_(CC_LOGIC, s); return; }
        if (k == 2) { rm(i, s, 1); c64(msk(s)); op(I64XOR); lset(L_T2); wrm(i, s, L_T2); return; }
        if (k == 3) { rm(i, s, 1); lset(L_T1); c64(0); lset(L_T0); alu(5, s); wrm(i, s, L_T2); return; }
        if (s < 4) goto fb;
        if (k < 6) { if (!flags_dead(i)) goto fb; rm(i, s, 0); lset(L_T0); rd(i, RAX, s); lset(L_T1);
          if (s == 4) { lget(L_T0); if (k == 5) sxt(4); lget(L_T1); if (k == 5) sxt(4); op(I64MUL); ltee(L_T2); mask(4); rset(RAX); lget(L_T2); c64(32); op(I64SHRU); rset(RDX); }
          else { lget(L_T0); lget(L_T1); op(I64MUL); rset(RAX); if (k == 4) mulhi(); else { lget(L_T0); lget(L_T1); calli(T_MULHI, h_smulhi); } rset(RDX); } return; }
        rm(i, s, 0); if (k == 7) sxt(s); lset(L_T1);   // unusual quotients leave for the interpreter
        if (s == 8) { rget(RAX); lset(L_T0); rget(RDX); if (k == 7) { lget(L_T0); c64(63); op(I64SHRS); } else c64(0); op(I64NE); }
        else { rd(i, RAX, 4); rget(RDX); c64(32); op(I64SHL); op(I64OR); lset(L_T0); if (k == 6) { rd(i, RDX, 4); lget(L_T1); op(I64GEU); } else c32(0); }
        lget(L_T1); op(I64EQZ); op(I32OR); if (k == 7) { lget(L_T1); c64(-1); op(I64EQ); op(I32OR); } exit_if();
        lget(L_T0); lget(L_T1); op(k == 7 ? I64DIVS : I64DIVU); lset(L_T2);
        if (s == 4 && k == 7) { lget(L_T2); sxt(4); lget(L_T2); op(I64NE); exit_if(); }
        lget(L_T0); lget(L_T2); lget(L_T1); op(I64MUL); op(I64SUB); mask(s); rset(RDX); lget(L_T2); mask(s); rset(RAX); return; }
      case 0xFE: case 0xFF: { if (o == 0xFE) s = 1; int k = r & 7; if (k > 1) { if (k != 6 || i->osz) goto fb; rm(i, 8, 0); lset(L_T0); push_(L_T0); return; }
        int dead = flags_dead(i); rm(i, s, 1); lset(L_T0); if (!dead) { cond(2); op(EXTU); lset(L_CCS); } lget(L_T0); c64(k ? -1 : 1); op(I64ADD); mask(s); lset(L_T2); if (!dead) { lget(L_T2); lset(L_CCD); setcc_(k ? CC_DEC : CC_INC, s); } wrm(i, s, L_T2); return; }
    }
    goto fb;
  }
  if (i->map == 1) switch (o) {
    case 0xAE: if (i->mem || (r & 7) < 5 || i->rep || i->osz) goto fb; if (gv & 17) { b1(0xFE); ul(3); b1(0); } return;   // lfence, mfence, sfence
    case 0x0D: if (!i->mem) goto fb; return; case 0x18 ... 0x1F: return;
    case 0x40 ... 0x4F: rm(i, s, 0); lset(L_T1); lget(L_T1); rd(i, r, s); cond(o & 15); op(SELECT); wr(i, r, s); return;
    case 0x90 ... 0x9F: if (i->mem) { ea(i, 0); lset(L_EA); check(1, 1); } cond(o & 15); op(EXTU); lset(L_T2); wrm(i, 1, L_T2); return;
    case 0xAF: rm(i, s, 0); lset(L_T1); rd(i, r, s); lset(L_T0);
    imul: lget(L_T0); lget(L_T1); op(I64MUL); mask(s); lset(L_T2); lget(L_T0); lset(L_CCD); lget(L_T1); lset(L_CCS); setcc_(CC_IMUL, s); lget(L_T2); wr(i, r, s); return;
    case 0xC0: case 0xC1: if (o == 0xC0) s = 1; rm(i, s, 1); lset(L_T0); rd(i, r, s); lset(L_T1); alu(0, s); if (i->mem) { addr(); lget(L_T2); store(s); lget(L_T0); wr(i, r, s); } else { lget(L_T0); wr(i, r, s); lget(L_T2); wr(i, i->rm, s); } return;
    case 0xB0: case 0xB1: if (o == 0xB0) s = 1; if (!i->mem) goto fb; rm(i, s, 1); lset(L_T1); rget(RAX); mask(s); lset(L_T0);
      addr(); rd(i, r, s); lget(L_T1); lget(L_T0); lget(L_T1); op(I64EQ); op(SELECT); store(s); cmpxchg_tail(i, s); return;
    case 0xB6: case 0xB7: rm(i, o == 0xB6 ? 1 : 2, 0); wr(i, r, s); return;
    case 0xBE: case 0xBF: { int z = o == 0xBE ? 1 : 2; rm(i, z, 0); sxt(z); mask(s); wr(i, r, s); return; }
    case 0xA3: case 0xAB: case 0xB3: case 0xBB: case 0xBA: {
      int k = o == 0xBA ? r & 7 : 4 + (o >> 3 & 3); if (k < 4 || s < 4 || (i->mem && o != 0xBA)) goto fb;
      int fl = !flags_dead(i); rm(i, s, k != 4); lset(L_T0); if (o == 0xBA) c64(i->imm & (8 * s - 1)); else { rget(r); c64(8 * s - 1); op(I64AND); } lset(L_T1);
      if (fl) { allflags(); c32(~1); op(I32AND); op(EXTU); lget(L_T0); lget(L_T1); op(I64SHRU); c64(1); op(I64AND); op(I64OR); lset(L_CCS); c64(0); lset(L_CCD); CO = CC_EFLAGS; c32(0); lset(L_CCOP); }
      if (k == 4) return; lget(L_T0); c64(1); lget(L_T1); op(I64SHL); if (k == 6) { c64(-1); op(I64XOR); } op(k == 5 ? I64OR : k == 6 ? I64AND : I64XOR); lset(L_T2); wrm(i, s, L_T2); return; }
    case 0xBC: case 0xBD: rm(i, s, 0); lset(L_T0); if (o == 0xBC) { lget(L_T0); op(0x7A); } else { c64(63); lget(L_T0); op(0x79); op(I64SUB); } rd(i, r, s); lget(L_T0); op(I64EQZ); op(I32EQZ); op(SELECT); wr(i, r, s);
      lget(L_T0); lset(L_CCD); setcc_(CC_LOGIC, s); return;
    case 0xC8 ... 0xCF: { int q = (o & 7) | (i->rex & 1) << 3; if (s < 4) goto fb; static const u8 b8[16] = {7, 6, 5, 4, 3, 2, 1, 0}, b4[16] = {3, 2, 1, 0, 16, 16, 16, 16}; rget(q); simd(0x12); vzero(); shuf(s == 8 ? b8 : b4); simd(0x1D); b1(0); rset(q); return; }
    default: if (sse(i)) return;
  }
fb: fallback(i); return;
bad: overflow = 1;
}
static void one(const insn *i) { stored = 0; one1(i); putback(); }   // non-terminator

// ---- region discovery and control flow ----
static int is_term(const insn *i) {   // 1 jcc, 2 jmp, 3 call, 4 ret, 5 indirect jmp, 6 indirect call, 7 leave the region before it
  int o = i->op;
  if (i->map == 0) { if (o >= 0x70 && o <= 0x7F) return 1; if (o == 0xE9 || o == 0xEB) return 2; if (o == 0xE8) return 3; if (o == 0xC3) return 4;
    if (o == 0xFF && ((i->reg & 7) == 4)) return 5; if (o == 0xFF && ((i->reg & 7) == 2)) return 6; if (o == 0xC2 || (o >= 0xE0 && o <= 0xE3) || o == 0xCC || o == 0xCD || o == 0xF4) return 7; }
  if (i->map == 1) { if (o >= 0x80 && o <= 0x8F) return 1; if (o == 0x05 || o == 0x0B) return 7; }
  return 0;
}
static struct { u64 ret, entry; int parent, depth; } X[MAXCTX]; static int nX;
static int find(u64 ip, int x) { int a = 0, b = nI; while (a < b) { int m = (a + b) / 2; if (I[m].ctx < x || (I[m].ctx == x && I[m].ip < ip)) a = m + 1; else b = m; } return a < nI && I[a].ctx == x && I[a].ip == ip ? a : -1; }
static int byip(const void *a, const void *b) { const insn *p = a, *q = b; return p->ctx != q->ctx ? p->ctx - q->ctx : p->ip < q->ip ? -1 : p->ip > q->ip; }
enum { SMALL = 90 };   // instructions; larger callees keep their own region
static int callee_small(cpu *c, u64 to) {   // memoized scan of the callee's own blocks
  static struct { u64 ip; u32 gen, small; } memo[1024]; u32 h = (u32)(to ^ to >> 12) & 1023;
  if (memo[h].ip == to && memo[h].gen == code_gen + code_sum) return memo[h].small;
  u64 at[SMALL], todo[SMALL]; int n = 0, nt = 1, ok = 1; todo[0] = to; insn i;
  while (nt && ok) for (u64 ip = todo[--nt];;) {
    int dup = 0; for (int k = 0; k < n; k++) dup |= at[k] == ip; if (dup) break;
    if (n == SMALL) { ok = 0; break; } if (decode(c, ip, &i)) { c->sig = 0; ok = 0; break; } at[n++] = ip; int t = is_term(&i);
    if (t == 7) { ok = 0; break; } if (t == 1 || t == 2) { if (nt < SMALL) todo[nt++] = i.next + i.imm; else ok = 0; } if (t >= 2 && t != 3) break; ip = i.next;
  }
  memo[h].ip = to; memo[h].gen = code_gen + code_sum; memo[h].small = ok; return ok;
}
static int maxdepth = MAXDEPTH;
static u32 rpage[256], rgen[256]; static int nrp;   // pages this region depends on, with their state before they were read
int dep(u64 a) { u32 p = cpage(a); if (!p) return 0; if (nrp && rpage[nrp - 1] == p) return 1; for (int k = 0; k < nrp; k++) if (rpage[k] == p) return 1; if (nrp == 256) return 0; rgen[nrp] = pgen[p]; rpage[nrp++] = p; return 1; }
void dep_reset(void) { nrp = 0; }
int dep_install(cpu *c, u64 ip, u32 slot, u32 g0) {   // unless the code was written to meanwhile
  mem_lock(); int same = g0 == code_gen; for (int k = 0; k < nrp; k++) same &= pgen[rpage[k]] == rgen[k]; if (same) region_install(c, ip, slot, rpage, nrp); mem_unlock(); return same;
}
static int ran(cpu *c, u64 ip) { return tier == 2 || THR(c)->dc[(ip ^ ip >> 13) & (DC - 1)].i.ip == ip; }   // still in the decode cache
static int discover(cpu *c, u64 entry) {
  nrp = 0;
  static struct { u64 ip; int x; } work[MAXB * 2]; static u64 seen[4096]; static u8 isl[MAXI], callx[MAXI]; int nw = 0; memset(seen, 0, sizeof seen); nI = nK = 0;
  nX = 1; X[0].parent = -1; X[0].depth = 0; X[0].entry = entry;
#define SEEN(k) ({ u64 k_ = (k); u32 h_ = (u32)(k_ ^ k_ >> 32) * 2654435761u >> 20; int f_ = 0; while (seen[h_]) { if (seen[h_] == k_) { f_ = 1; break; } h_ = (h_ + 1) & 4095; } if (!f_) seen[h_] = k_; f_; })
#define WORK(a, n) do { if (nw < MAXB * 2) { work[nw].ip = (a); work[nw++].x = (n); } } while (0)
  WORK(entry, 0);
  for (int w = 0; w < nw; w++) {
    int x = work[w].x;
    for (u64 ip = work[w].ip; nI < MAXI && !SEEN(ip | (u64)(x + 1) << 48);) {
      insn *i = &I[nI]; if (!dep(ip) || ((ip & 4095) > 4081 && mem_state(ip + 14) & P_X && !dep(ip + 14))) break; if (decode_marked(c, ip, i)) { c->sig = 0; break; } int t = is_term(i); if (t == 7) break; i->ctx = x; callx[nI] = 0; nI++;
      if (t == 1) { if (ran(c, i->next)) WORK(i->next, x); if (ran(c, i->next + i->imm)) WORK(i->next + i->imm, x); } else if (t == 2 && ran(c, i->next + i->imm)) WORK(i->next + i->imm, x);
      else if (t == 3 && nX < MAXCTX && X[x].depth < maxdepth && nI < MAXI / 2) {
        u64 to = i->next + i->imm; int rec = 0; for (int y = x; y >= 0; y = X[y].parent) rec |= X[y].entry == to;
        if (!rec && callee_small(c, to)) { X[nX].ret = i->next; X[nX].entry = to; X[nX].parent = x; X[nX].depth = X[x].depth + 1; i->scale = nX; WORK(to, nX); WORK(i->next, x); nX++; }   // scale: unused by call rel32
      }
      if (t) break; ip = i->next;
    }
  }
  if (!nI) return 0; qsort(I, nI, sizeof *I, byip); memset(isl, 0, sizeof isl);
  for (int k = 0; k < nw; k++) { int f = find(work[k].ip, work[k].x); if (f >= 0) isl[f] = 1; }
  for (int k = 0; k + 1 < nI; k++) if (is_term(&I[k])) isl[k + 1] = 1; else if (I[k].next != I[k + 1].ip || I[k].ctx != I[k + 1].ctx) { int f = find(I[k].next, I[k].ctx); if (f >= 0) isl[f] = 1; isl[k + 1] = 1; }
  static int bl[MAXI];
  for (int k = 0; k < nI; k++) { if (!k || isl[k]) { if (nK == MAXB) return 0; K[nK++] = (blk){.first = k}; } K[nK - 1].last = k; bl[k] = nK - 1; }
#define BLK(f) ((f) >= 0 && K[bl[f]].first == (f) ? bl[f] : -1)
  for (int k = 0; k < nK; k++) {
    insn *l = &I[K[k].last]; int t = is_term(l), x = l->ctx, f; K[k].taken = K[k].fall = -1; K[k].takenip = l->next + l->imm; K[k].fallip = l->next;
    if (t == 1 || t == 2) { f = find(K[k].takenip, x); K[k].taken = BLK(f); }
    if (t == 3 && l->scale) { f = find(K[k].takenip, l->scale); K[k].taken = BLK(f); }
    if (t == 4 && x) { K[k].takenip = X[x].ret; f = find(X[x].ret, X[x].parent); K[k].taken = BLK(f); }
    if (t <= 1) { f = find(K[k].fallip, x); K[k].fall = BLK(f); }
  }
  return bl[find(entry, 0)] + 1;
}
static int post[MAXB], np; static u8 vis[MAXB];
static void dfs(int b) { vis[b] = 1; int t = is_term(&I[K[b].last]); if (t <= 1 && K[b].fall >= 0 && !vis[K[b].fall]) dfs(K[b].fall); if (t >= 1 && t <= 4 && K[b].taken >= 0 && !vis[K[b].taken]) dfs(K[b].taken); post[np++] = b; }
static int isect(int a, int b) { while (a != b) { while (K[a].rpo > K[b].rpo) a = K[a].idom; while (K[b].rpo > K[a].rpo) b = K[b].idom; } return a; }
static int doms(int a, int b) { while (K[b].rpo > K[a].rpo) b = K[b].idom; return a == b; }
static int succ(int b, int k) { int t = is_term(&I[K[b].last]); return k ? (t >= 1 && t <= 4 ? K[b].taken : -1) : (t <= 1 ? K[b].fall : -1); }
static void analyze(int e) {
  np = 0; memset(vis, 0, sizeof vis); dfs(e); nO = np; for (int k = 0; k < np; k++) { order[k] = post[np - 1 - k]; K[order[k]].rpo = k; K[order[k]].idom = -1; } K[e].idom = e;
  for (int ch = 1; ch;) { ch = 0; for (int k = 0; k < nO; k++) for (int j = 0; j < 2; j++) { int s = succ(order[k], j); if (s < 0 || s == e) continue; int n = K[s].idom < 0 ? order[k] : isect(order[k], K[s].idom); if (n != K[s].idom) K[s].idom = n, ch = 1; } }
  for (int k = 0; k < nO; k++) for (int j = 0; j < 2; j++) { int b = order[k], s = succ(b, j); if (s < 0) continue; if (K[s].rpo <= k) { if (doms(s, b)) K[s].isloop = 1; } else K[s].nfwd++; }
}
static void tree(int b);
static void go(int from, int to, u64 ip) {
  if (to < 0) { exit_at(ip); return; }
  if (K[to].rpo <= K[from].rpo) {   // back edge
    if (!doms(to, from)) { exit_at(ip); return; }   // irreducible entry: through the dispatcher
    lget(L_BUD); c32(1); b1(0x6B); ltee(L_BUD); c32(0); op(I32LES); iff(); exit_at(ip); end(); br(K[to].label);
  } else if (K[to].nfwd > 1) br(K[to].label); else tree(to);
}
static void body(int b) {
  curblk = b; insn *l = &I[K[b].last]; int t = is_term(l);
  for (int k = K[b].first; k <= K[b].last - (t != 0); k++) { u32 at = B.n; need = 0; one(&I[k]); if (need) mark(at, I[k].ip); }
  cur = l; if (t >= 3) mark(B.n, l->ip);
  if (t == 0) go(b, K[b].fall, K[b].fallip);
  else if (t == 1) { cond(l->op & 15); int s = CO; iff(); go(b, K[b].taken, K[b].takenip); els(); CO = s; go(b, K[b].fall, K[b].fallip); end(); CO = s; }
  else if (t == 2) go(b, K[b].taken, K[b].takenip);
  else if (t == 3) { c64(l->next); lset(L_T0); push_(L_T0); go(b, K[b].taken, K[b].takenip); }
  else if (t == 4) { ord = 0; rget(RSP); lset(L_EA); check(8, 0); load(8); lset(L_IP); rget(RSP); c64(8); op(I64ADD); rset(RSP);
    if (K[b].taken >= 0) { lget(L_IP); c64(K[b].takenip); op(I64NE); iff(); br(Lexit); end(); go(b, K[b].taken, K[b].takenip); } else br(Lexit); }
  else { rm(l, 8, 0); lset(L_T1); if (t == 6) { c64(l->next); lset(L_T0); push_(L_T0); } lget(L_T1); lset(L_IP); br(Lexit); }
}
static void within(int b, int *m, int n) {   // m: merge children, ascending rpo
  if (!n) { body(b); return; }
  int y = m[n - 1]; block(); K[y].label = depth; within(b, m, n - 1); end(); CO = -1; tree(y);
}
static void tree(int b) {
  int m[MAXB], n = 0; for (int k = K[b].rpo + 1; k < nO; k++) if (K[order[k]].idom == b && K[order[k]].nfwd > 1) m[n++] = order[k];
  if (K[b].isloop) { loop(); K[b].label = depth; CO = -1; within(b, m, n); end(); } else { if (K[b].nfwd > 1) CO = -1; within(b, m, n); }
}

static u8 mem1[1 << 20]; volatile u32 jv;
void jit_init(void) { cache_open(); }
void jit_variant(u32 bit) { if (jv & bit) return; __atomic_or_fetch(&jv, bit, 5); __atomic_add_fetch(&code_gen, 1, 5); }
static void gen(int e) {
  B.n = 0; depth = 0; CO = -1; used = dirty = xused = xdirty = 0;
  static const u8 loc[] = {6, 26, 0x7E, 4, 0x7F, 17, 0x7B, 2, 0x7C}; b1(4); for (u32 k = 1; k < sizeof loc; k++) b1(loc[k]);
  fill(Mu, Mxu); lget(L_CPU); b1(0x28); memarg(offsetof(cpu, budget)); lset(L_BUD);
  block(); Lexit = depth; block(); Lslow = depth; tree(e); end();
  c32(1); lset(L_SLOW); c64(base); lget(L_D); op(EXTS); op(I64ADD); lset(L_IP); end();
  spill(Md, Mxd); lget(L_CPU); c32(HASH(base) | (tier - 1) << 16); b1(0x36); memarg(offsetof(cpu, from));
  if (tier == 1) { lget(L_CPU); lget(L_IP); lget(L_BUD); lget(L_SLOW); if (gv & 4) callh(H_NEXT); else { b1(0x12); ul(H_NEXT); } b1(0x0B); return; }   // a tail call: regions chain without end
  lget(L_CPU); lget(L_IP); b1(0x37); memarg(offsetof(cpu, rip)); lget(L_CPU); lget(L_BUD); b1(0x36); memarg(offsetof(cpu, budget));
  lget(L_CPU); lget(L_SLOW); b1(0x36); memarg(offsetof(cpu, slow));
  const u32 ht = offsetof(thr, ht);   // the cpu is the first member, so this works in every thread
  if (!(gv & 4)) {   // straight to the next region if there is one and nobody wants the dispatcher
    lget(L_IP); lget(L_IP); c64(16); op(I64SHRU); op(I64XOR); op(WRAP); c32(HN - 1); op(I32AND); c32(4); b1(0x74); lget(L_CPU); b1(0x6A); lset(L_CCOP);
    lget(L_CPU); lget(L_BUD); c32(1); b1(0x6B); b1(0x36); memarg(offsetof(cpu, budget));
    lget(L_CCOP); b1(0x29); memarg(ht); lget(L_IP); op(I64EQ);
    lget(L_CCOP); b1(0x28); memarg(ht + 12); c32(0); b1(0x28); memarg((uintptr_t)&code_gen); op(I32EQ); op(I32AND);
    lget(L_CCOP); b1(0x28); memarg(ht + 8); c32(0); op(I32NE); op(I32AND);
    lget(L_CPU); b1(0x28); memarg(offsetof(cpu, sig_pending)); lget(L_SLOW); op(I32OR); op(I32EQZ); op(I32AND); lget(L_BUD); c32(0); b1(0x4A); op(I32AND);
    iff(); lget(L_CPU); lget(L_CCOP); b1(0x28); memarg(ht + 8); b1(0x13); ul(T_REGION); ul(0); end();
  }
  b1(0x0B);
}
static int compile(cpu *c, u64 ip, int tr) {   // into the queue
  u32 g0 = code_gen; gv = jv; tier = tr; maxdepth = tr == 2 ? MAXDEPTH : 0; base = ip;
  int e = discover(c, ip); if (!e) { maxdepth = 0; e = discover(c, ip); } if (!e--) { st_fail++; return 0; }
  analyze(e); B.p = mem1; B.cap = 1 << 20; overflow = 0;
  Mu = Md = Mxu = Mxd = 0; blk save[MAXB]; memcpy(save, K, sizeof(blk) * nK); gen(e); Mu = used; Md = dirty; Mxu = xused; Mxd = xdirty; memcpy(K, save, sizeof(blk) * nK); gen(e);
  if (overflow) { st_fail++; return 0; }
  static struct crange cr[MAXI]; u32 nr = 0;
  for (int k = 0; k < nI; k++) {   // sorted by context and address
    if (nr && cr[nr - 1].a + cr[nr - 1].n == I[k].ip) { cr[nr - 1].n += I[k].len; continue; }
    cr[nr++] = (struct crange){I[k].ip, I[k].len};
  }
  u32 m = 0; for (u32 k = 0; k < nr; k++) { u32 q = 0; while (q < m && (cr[q].a != cr[k].a || cr[q].n != cr[k].n)) q++; if (q == m) cr[m++] = cr[k]; }   // a callee inlined twice
  if (!cache_add(ip, tier, B.p, B.n, cr, m)) { st_fail++; return 0; }
  int same = g0 == code_gen && gv == jv; for (int k = 0; k < nrp; k++) same &= pgen[rpage[k]] == rgen[k];
  if (!same) { cache_drop(); return 0; }   // written to meanwhile: the hash may not belong to what was translated
  st_regions++; st_insns += nI; st_bytes += B.n; return 1;
}
int jit_want(cpu *c, u64 ip, int why) {   // translator state is global
  extern u64 kx_tsc(void); u64 t0 = kx_log ? kx_tsc() : 0; jit_lock();
  static int once; if (!once) { once = 1; if (!cache_tailcalls()) jit_variant(4); }
  int r = cache_find(c, ip, why == W_HEAT);
  if (why == W_HEAT) { if (!r && compile(c, ip, 2)) { cache_flush(); r = cache_find(c, ip, 1); if (r) st_hot++; } }
  else if (!r && why != W_LOOK) {
    if (cache_queued(ip)) { if (why == W_AGAIN) { cache_flush(); r = cache_find(c, ip, 0); } }   // it kept running: no more waiting
    else if (why == W_HOT && compile(c, ip, 1) && cache_full()) { cache_flush(); r = cache_find(c, ip, 0); }
  }
  jit_unlock(); if (kx_log) st_time += kx_tsc() - t0; return r;
}
// The functions at the start of every module. Emitted once.
static void hfun(int lo32, int lo64) { b1(2); b1(lo32); b1(0x7F); b1(lo64); b1(0x7E); }   // locals
const u8 *jit_helpers(u32 *n, u32 *bytes, const u8 **types) {
  static u8 out[4096], ty[32]; static u32 on, nf; *types = ty;
  if (!nf) {
    buf sv = B; int d = depth; u8 t[512];
#define FUN(type, ...) do { B = (buf){t, 0, sizeof t}; depth = 0; __VA_ARGS__; b1(0x0B); buf o = {out, on, sizeof out}; uleb(&o, B.n); memcpy(out + o.n, t, B.n); on = o.n + B.n; ty[nf++] = type; } while (0)
    for (int h = 0; h < 2; h++) for (int w = 0; w < 2; w++) for (int z = 0; z < 5; z++) {   // chk(cpu, address) -> arena address, 0 = leave
      int n = 1 << z, bits = n == 1 ? (w ? Q_W : Q_R) : (w ? Q_WN : Q_RN), need_ = w ? P_W : P_R;
#define LOOKUP lget(1); op(WRAP); c32(12); op(I32SHRU)
      FUN(T_CHK, hfun(0, 1);
        lget(1); c64(0xffffffffll); op(I64GTU); iff();
        if (h) {
          lget(1); c64(13); op(I64SHRU); op(WRAP); c32((HTLB - 1) << 3); op(I32AND); b1(0x29); memarg((uintptr_t)htlb); ltee(2); c64(20); op(I64SHRU); lget(1); c64(16); op(I64SHRU); op(I64EQ);
          lget(2); op(WRAP); c32(0xfffff); op(I32AND); LOOKUP; c32(15); op(I32AND); op(I32OR); b1(0x2D); memarg((uintptr_t)pf); c32(bits << 4); op(I32AND); c32(0); op(I32NE); op(I32AND);
          iff(); lget(2); c64(0xfffff); op(I64AND); c64(12); op(I64SHL); lget(1); c64(65535); op(I64AND); op(I64ADD); b1(0x0F); end();
          lget(0); lget(1); c32(n); c32(need_); calli(T_MEM, h_mem); op(EXTU); b1(0x0F);
        } else { c64(0); b1(0x0F); } end();
        LOOKUP; b1(0x2D); memarg((uintptr_t)pf); c32(bits); op(I32AND); iff(); lget(1); b1(0x0F); end();
        lget(0); lget(1); c32(n); c32(need_); calli(T_MEM, h_mem); op(EXTU));
    }
    for (int s = 2; s <= 8; s *= 2) FUN(T_LD, b1(0); lget(0); c32(s - 1); op(I32AND); op(I32EQZ); iff(); lget(0); aop(0x10, s); b1(0x0F); end(); lget(0); b1(s == 8 ? 0x29 : s == 4 ? 0x35 : 0x33); memarg((uintptr_t)gbase));
    for (int s = 2; s <= 8; s *= 2) FUN(T_ST, b1(0); lget(0); c32(s - 1); op(I32AND); op(I32EQZ); iff(); lget(0); lget(1); aop(0x17, s); b1(0x0F); end(); lget(0); lget(1); store1(s));
    const u32 ht = offsetof(thr, ht);
    FUN(T_NEXT, hfun(1, 0);   // (cpu, rip, budget, slow): store them, then on to the next region
      lget(0); lget(1); b1(0x37); memarg(offsetof(cpu, rip)); lget(0); lget(2); c32(1); b1(0x6B); ltee(2); b1(0x36); memarg(offsetof(cpu, budget)); lget(0); lget(3); b1(0x36); memarg(offsetof(cpu, slow));
      if (!(jv & 4)) {
        lget(1); lget(1); c64(16); op(I64SHRU); op(I64XOR); op(WRAP); c32(HN - 1); op(I32AND); c32(4); b1(0x74); lget(0); b1(0x6A); ltee(4); b1(0x29); memarg(ht); lget(1); op(I64EQ);
        lget(4); b1(0x28); memarg(ht + 12); c32(0); b1(0x28); memarg((uintptr_t)&code_gen); op(I32EQ); op(I32AND); lget(4); b1(0x28); memarg(ht + 8); c32(0); op(I32NE); op(I32AND);
        lget(0); b1(0x28); memarg(offsetof(cpu, sig_pending)); lget(3); op(I32OR); op(I32EQZ); op(I32AND); lget(2); c32(0); b1(0x4A); op(I32AND);
        iff(); lget(0); lget(4); b1(0x28); memarg(ht + 8); b1(0x13); ul(T_REGION); ul(0); end();
      });
    B = sv; depth = d;
  }
  *n = nf; *bytes = on; return out;
}
void jit_stats(void) {
  extern void stats_main(void); if (!kx_log) return; stats_main();
  klog("%llu regions (%llu optimized), %llu instructions, %llu wasm bytes, %llu failed; %llu ms in the translator and cache\n", st_regions, st_hot, st_insns, st_bytes, st_fail, st_time / 1000000); cache_stats();
  for (int n = 0; n < 8; n++) { int b = 0; for (int k = 1; k < 1024; k++) if (fbhist[k] > fbhist[b]) b = k; if (!fbhist[b]) break; klog("  fallback map %d op %02x: %u sites\n", b >> 8, b & 255, fbhist[b] / 2); fbhist[b] = 0; }
}
