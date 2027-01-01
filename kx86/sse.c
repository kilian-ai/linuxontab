// SSE, SSE2 and SSE3. Alignment and #UD rules follow the SDM; nothing later.
#include "kx.h"
#include <math.h>
#include <signal.h>
#include <string.h>
#define UD() return raise_exc(c, SIGILL, 2, i->ip)
#define DONE() do { c->rip = i->next; return 0; } while (0)
static int src(cpu *c, const insn *i, xmm_t *o, int n, int align) {
  if (!i->mem) { *o = c->x[i->rm]; return 0; }
  u64 a = ea_of(c, i);
  if (align && (a & 15)) { c->err = 0; return raise_exc(c, SIGSEGV, 128, 0); }
  u8 *p = mem(c, a, n, 0); if (!p) return -1; memset(o, 0, 16); memcpy(o, p, n); return 0;
}
static int dst(cpu *c, const insn *i, const void *v, int n, int align) {
  u64 a = ea_of(c, i);
  if (align && (a & 15)) { c->err = 0; return raise_exc(c, SIGSEGV, 128, 0); }
  u8 *p = mem(c, a, n, 1); if (!p) return -1; memcpy(p, v, n); return 0;
}
// x86 returns the first NaN operand, quieted; invalid operations give -qNaN.
static double nan2(double a, double b, double r) {
  u64 u; if (r == r) return r;
  if (a != a) memcpy(&u, &a, 8); else if (b != b) memcpy(&u, &b, 8); else u = 0xFFF0000000000000ull;
  u |= 1ull << 51; memcpy(&r, &u, 8); return r;
}
static float nan2f(float a, float b, float r) {
  u32 u; if (r == r) return r;
  if (a != a) memcpy(&u, &a, 4); else if (b != b) memcpy(&u, &b, 4); else u = 0xFF800000u;
  u |= 1u << 22; memcpy(&r, &u, 4); return r;
}
static double ar(int op, double a, double b) {
  switch (op) {
    case 0x51: return nan2(b, b, sqrt(b)); case 0x58: return nan2(a, b, a + b); case 0x59: return nan2(a, b, a * b);
    case 0x5C: return nan2(a, b, a - b); case 0x5E: return nan2(a, b, a / b);
    case 0x5D: return a < b ? a : b; default: return a > b ? a : b;   // min/max: second operand on NaN or equal
  }
}
static float arf(int op, float a, float b) {
  switch (op) {
    case 0x51: return nan2f(b, b, sqrtf(b)); case 0x58: return nan2f(a, b, a + b); case 0x59: return nan2f(a, b, a * b);
    case 0x5C: return nan2f(a, b, a - b); case 0x5E: return nan2f(a, b, a / b);
    case 0x5D: return a < b ? a : b; default: return a > b ? a : b;
  }
}
static double rnd(cpu *c, double v, int trunc_) {
  if (trunc_) return trunc(v);
  switch (c->mxcsr >> 13 & 3) { case 0: return rint(v); case 1: return floor(v); case 2: return ceil(v); default: return trunc(v); }
}
static i32 toi32(cpu *c, double v, int t) { v = rnd(c, v, t); return v >= -2147483648.0 && v < 2147483648.0 ? (i32)v : (i32)0x80000000; }
static i64 toi64(cpu *c, double v, int t) { v = rnd(c, v, t); return v >= -0x1p63 && v < 0x1p63 ? (i64)v : (i64)(1ull << 63); }
static int cmpd(int p, double a, double b) {
  int r = 0; switch (p & 3) { case 0: r = a == b; break; case 1: r = a < b; break; case 2: r = a <= b; break; case 3: r = a != a || b != b; } return r ^ (p >> 2 & 1);
}
static inline i32 clamp(i32 v, i32 lo, i32 hi) { return v < lo ? lo : v > hi ? hi : v; }

int exec_sse(cpu *c, const insn *i) {
  int op = i->op, pfx = i->rep ? i->rep : i->osz ? 0x66 : 0; xmm_t s, *d = &c->x[i->reg], t = *d; int k; u8 *p;
  if (i->map != 1) UD();
  switch (op) {
    case 0x10: case 0x11: {
      int n = pfx == 0xF3 ? 4 : pfx == 0xF2 ? 8 : 16;
      if (op == 0x10) { if (src(c, i, &s, n, 0)) return -1; if (n < 16 && !i->mem) memcpy(d, &s, n); else *d = s; }
      else if (i->mem) { if (dst(c, i, d, n, 0)) return -1; } else memcpy(&c->x[i->rm], d, n);
      DONE(); }
    case 0x12: case 0x16: if (i->rep) {   // movsldup, movshdup, movddup
        if (pfx == 0xF2) { if (op == 0x16) UD(); if (src(c, i, &s, 8, 0)) return -1; d->q[0] = d->q[1] = s.q[0]; DONE(); }
        if (src(c, i, &s, 16, 1)) return -1; for (k = 0; k < 4; k++) d->d[k] = s.d[op == 0x16 ? k | 1 : k & ~1]; DONE(); }
      { int h = op == 0x16; if (i->mem) { if (src(c, i, &s, 8, 0)) return -1; d->q[h] = s.q[0]; } else { if (pfx) UD(); d->q[h] = c->x[i->rm].q[!h]; } DONE(); }
    case 0x7C: case 0x7D: case 0xD0: {   // haddps/pd, hsubps/pd, addsubps/pd
      if (pfx != 0x66 && pfx != 0xF2) UD(); if (src(c, i, &s, 16, 1)) return -1; int o = op == 0x7D ? 0x5C : 0x58;
      if (op == 0xD0) { if (pfx == 0x66) for (k = 0; k < 2; k++) d->lf[k] = ar(k ? 0x58 : 0x5C, t.lf[k], s.lf[k]); else for (k = 0; k < 4; k++) d->f[k] = arf(k & 1 ? 0x58 : 0x5C, t.f[k], s.f[k]); }
      else if (pfx == 0x66) { d->lf[0] = ar(o, t.lf[0], t.lf[1]); d->lf[1] = ar(o, s.lf[0], s.lf[1]); }
      else for (k = 0; k < 2; k++) { d->f[k] = arf(o, t.f[2 * k], t.f[2 * k + 1]); d->f[2 + k] = arf(o, s.f[2 * k], s.f[2 * k + 1]); } DONE(); }
    case 0xF0: if (pfx != 0xF2 || !i->mem) UD(); if (src(c, i, &s, 16, 0)) return -1; *d = s; DONE();   // lddqu
    case 0x13: case 0x17: if (i->rep || !i->mem) UD(); if (dst(c, i, &d->q[op == 0x17], 8, 0)) return -1; DONE();
    case 0x14: if (i->rep) UD(); if (src(c, i, &s, 16, 1)) return -1; if (pfx) d->q[1] = s.q[0]; else { d->d[0] = t.d[0]; d->d[1] = s.d[0]; d->d[2] = t.d[1]; d->d[3] = s.d[1]; } DONE();
    case 0x15: if (i->rep) UD(); if (src(c, i, &s, 16, 1)) return -1; if (pfx) { d->q[0] = t.q[1]; d->q[1] = s.q[1]; } else { d->d[0] = t.d[2]; d->d[1] = s.d[2]; d->d[2] = t.d[3]; d->d[3] = s.d[3]; } DONE();
    case 0x28: if (i->rep) UD(); if (src(c, i, d == 0 ? &s : &s, 16, 1)) return -1; *d = s; DONE();
    case 0x29: if (i->rep) UD(); if (i->mem) { if (dst(c, i, d, 16, 1)) return -1; } else c->x[i->rm] = *d; DONE();
    case 0x2B: case 0xE7: if (!i->mem || i->rep || (op == 0xE7 && !pfx)) UD(); if (dst(c, i, d, 16, 1)) return -1; DONE();
    case 0x2A: { if (!i->rep) UD(); i64 v; if (i->mem) { if (!(p = mem(c, ea_of(c, i), i->size == 8 ? 8 : 4, 0))) return -1; v = 0; if (i->size == 8) memcpy(&v, p, 8); else { i32 w; memcpy(&w, p, 4); v = w; } } else v = i->size == 8 ? (i64)c->r[i->rm] : (i32)c->r[i->rm]; if (pfx == 0xF2) d->lf[0] = v; else d->f[0] = v; DONE(); }
    case 0x2C: case 0x2D: { if (!i->rep) UD(); if (src(c, i, &s, pfx == 0xF2 ? 8 : 4, 0)) return -1; double v = pfx == 0xF2 ? s.lf[0] : s.f[0]; if (i->size == 8) c->r[i->reg] = toi64(c, v, op == 0x2C); else c->r[i->reg] = (u32)toi32(c, v, op == 0x2C); DONE(); }
    case 0x2E: case 0x2F: { if (i->rep) UD(); if (src(c, i, &s, pfx ? 8 : 4, 0)) return -1; double a = pfx ? d->lf[0] : d->f[0], b = pfx ? s.lf[0] : s.f[0]; set_flags(c, a != a || b != b ? F_ZF | F_PF | F_CF : a == b ? F_ZF : a < b ? F_CF : 0); DONE(); }
    case 0x50: if (i->mem || i->rep) UD(); s = c->x[i->rm]; c->r[i->reg] = pfx ? s.q[0] >> 63 | s.q[1] >> 63 << 1 : s.d[0] >> 31 | s.d[1] >> 31 << 1 | s.d[2] >> 31 << 2 | s.d[3] >> 31 << 3; DONE();
    case 0x51: case 0x58: case 0x59: case 0x5C: case 0x5D: case 0x5E: case 0x5F: {
      int n = pfx == 0xF3 ? 4 : pfx == 0xF2 ? 8 : 16; if (src(c, i, &s, n, n == 16)) return -1;
      if (pfx == 0xF2) d->lf[0] = ar(op, t.lf[0], s.lf[0]); else if (pfx == 0xF3) d->f[0] = arf(op, t.f[0], s.f[0]);
      else if (pfx) for (k = 0; k < 2; k++) d->lf[k] = ar(op, t.lf[k], s.lf[k]); else for (k = 0; k < 4; k++) d->f[k] = arf(op, t.f[k], s.f[k]); DONE(); }
    case 0x54 ... 0x57: if (i->rep) UD(); if (src(c, i, &s, 16, 1)) return -1; for (k = 0; k < 2; k++) d->q[k] = op == 0x54 ? t.q[k] & s.q[k] : op == 0x55 ? ~t.q[k] & s.q[k] : op == 0x56 ? t.q[k] | s.q[k] : t.q[k] ^ s.q[k]; DONE();
    case 0x5A: { int n = pfx == 0xF2 || !pfx ? 8 : pfx == 0xF3 ? 4 : 16; if (src(c, i, &s, n, n == 16)) return -1; if (pfx == 0xF2) d->f[0] = s.lf[0]; else if (pfx == 0xF3) d->lf[0] = s.f[0]; else if (pfx) { float a = s.lf[0], b = s.lf[1]; d->f[0] = a; d->f[1] = b; d->q[1] = 0; } else { double a = s.f[0], b = s.f[1]; d->lf[0] = a; d->lf[1] = b; } DONE(); }
    case 0x5B: if (pfx == 0xF2) UD(); if (src(c, i, &s, 16, 1)) return -1; for (k = 0; k < 4; k++) if (!pfx) d->f[k] = s.sd[k]; else d->sd[k] = toi32(c, s.f[k], pfx == 0xF3); DONE();
    case 0xE6: { if (!pfx) UD(); if (src(c, i, &s, pfx == 0xF3 ? 8 : 16, pfx != 0xF3)) return -1; if (pfx == 0xF3) { d->lf[0] = s.sd[0]; d->lf[1] = s.sd[1]; } else { d->sd[0] = toi32(c, s.lf[0], pfx == 0x66); d->sd[1] = toi32(c, s.lf[1], pfx == 0x66); d->q[1] = 0; } DONE(); }
    case 0xC2: { int n = pfx == 0xF3 ? 4 : pfx == 0xF2 ? 8 : 16, q = i->imm & 7; if (src(c, i, &s, n, n == 16)) return -1; if (pfx == 0xF2) d->q[0] = -(u64)cmpd(q, t.lf[0], s.lf[0]); else if (pfx == 0xF3) d->d[0] = -cmpd(q, t.f[0], s.f[0]); else if (pfx) for (k = 0; k < 2; k++) d->q[k] = -(u64)cmpd(q, t.lf[k], s.lf[k]); else for (k = 0; k < 4; k++) d->d[k] = -cmpd(q, t.f[k], s.f[k]); DONE(); }
    case 0xC6: { if (i->rep) UD(); if (src(c, i, &s, 16, 1)) return -1; int m = i->imm; if (pfx) { d->q[0] = t.q[m & 1]; d->q[1] = s.q[m >> 1 & 1]; } else { d->d[0] = t.d[m & 3]; d->d[1] = t.d[m >> 2 & 3]; d->d[2] = s.d[m >> 4 & 3]; d->d[3] = s.d[m >> 6 & 3]; } DONE(); }
    case 0xAE: {
      int r = i->reg & 7;
      if (!i->mem) { if (r >= 5 && !pfx) { __atomic_thread_fence(5); DONE(); } UD(); }   // lfence, mfence, sfence
      if (r == 2) { if (!(p = mem(c, ea_of(c, i), 4, 0))) return -1; memcpy(&c->mxcsr, p, 4); DONE(); }
      if (r == 3) { if (!(p = mem(c, ea_of(c, i), 4, 1))) return -1; memcpy(p, &c->mxcsr, 4); DONE(); }
      if (r == 7) DONE();   // clflush
      if (r < 2) {   // fxsave, fxrstor
        u64 a = ea_of(c, i); if (a & 15) return raise_exc(c, SIGSEGV, 128, 0); if (!(p = mem(c, a, 512, !r))) return -1;
        if (r) { u32 m; memcpy(&m, p + 24, 4); if (m >> 16) return raise_exc(c, SIGSEGV, 128, 0); c->mxcsr = m; memcpy(c->x, p + 160, 256); }
        else { u32 m = 0xFFFF; memcpy(p + 24, &c->mxcsr, 4); memcpy(p + 28, &m, 4); memcpy(p + 160, c->x, 256); }
        x87_fx(c, p, r); DONE(); }
      UD(); }
    case 0x6E: { if (pfx != 0x66) UD(); u64 v = 0; int n = i->size == 8 ? 8 : 4; if (i->mem) { if (!(p = mem(c, ea_of(c, i), n, 0))) return -1; memcpy(&v, p, n); } else memcpy(&v, &c->r[i->rm], n); d->q[0] = v; d->q[1] = 0; DONE(); }
    case 0x7E: if (pfx == 0xF3) { if (src(c, i, &s, 8, 0)) return -1; d->q[0] = s.q[0]; d->q[1] = 0; DONE(); }
      if (pfx != 0x66) UD(); if (i->mem) { if (dst(c, i, d, i->size == 8 ? 8 : 4, 0)) return -1; } else c->r[i->rm] = i->size == 8 ? d->q[0] : d->d[0]; DONE();
    case 0xD6: if (pfx != 0x66) UD(); if (i->mem) { if (dst(c, i, d, 8, 0)) return -1; } else { c->x[i->rm].q[0] = d->q[0]; c->x[i->rm].q[1] = 0; } DONE();
    case 0x6F: if (!pfx || pfx == 0xF2) UD(); if (src(c, i, &s, 16, pfx == 0x66)) return -1; *d = s; DONE();
    case 0x7F: if (!pfx || pfx == 0xF2) UD(); if (i->mem) { if (dst(c, i, d, 16, pfx == 0x66)) return -1; } else c->x[i->rm] = *d; DONE();
    case 0x70: { if (!pfx) UD(); if (src(c, i, &s, 16, 1)) return -1; int m = i->imm; if (pfx == 0x66) for (k = 0; k < 4; k++) d->d[k] = s.d[m >> 2 * k & 3]; else { int h = pfx == 0xF3 ? 4 : 0; *d = s; for (k = 0; k < 4; k++) d->w[h + k] = s.w[h + (m >> 2 * k & 3)]; } DONE(); }
    case 0x71: case 0x72: case 0x73: {
      if (pfx != 0x66 || i->mem) UD(); d = &c->x[i->rm]; int r = i->reg & 7, n = i->imm & 255;
      if (op == 0x71 && r == 2) for (k = 0; k < 8; k++) d->w[k] = n > 15 ? 0 : d->w[k] >> n;
      else if (op == 0x71 && r == 4) for (k = 0; k < 8; k++) d->sw[k] >>= n > 15 ? 15 : n;
      else if (op == 0x71 && r == 6) for (k = 0; k < 8; k++) d->w[k] = n > 15 ? 0 : d->w[k] << n;
      else if (op == 0x72 && r == 2) for (k = 0; k < 4; k++) d->d[k] = n > 31 ? 0 : d->d[k] >> n;
      else if (op == 0x72 && r == 4) for (k = 0; k < 4; k++) d->sd[k] >>= n > 31 ? 31 : n;
      else if (op == 0x72 && r == 6) for (k = 0; k < 4; k++) d->d[k] = n > 31 ? 0 : d->d[k] << n;
      else if (op == 0x73 && r == 2) for (k = 0; k < 2; k++) d->q[k] = n > 63 ? 0 : d->q[k] >> n;
      else if (op == 0x73 && r == 6) for (k = 0; k < 2; k++) d->q[k] = n > 63 ? 0 : d->q[k] << n;
      else if (op == 0x73 && (r == 3 || r == 7)) { xmm_t o; if (n > 16) n = 16; for (k = 0; k < 16; k++) { int q = r == 3 ? k + n : k - n; o.b[k] = q >= 0 && q < 16 ? d->b[q] : 0; } *d = o; }
      else UD(); DONE(); }
    case 0xC4: if (pfx != 0x66) UD(); if (i->mem) { if (!(p = mem(c, ea_of(c, i), 2, 0))) return -1; memcpy(&d->w[i->imm & 7], p, 2); } else d->w[i->imm & 7] = c->r[i->rm]; DONE();
    case 0xC5: if (pfx != 0x66 || i->mem) UD(); c->r[i->reg] = c->x[i->rm].w[i->imm & 7]; DONE();
    case 0xD7: { if (pfx != 0x66 || i->mem) UD(); u32 m = 0; for (k = 0; k < 16; k++) m |= (u32)(c->x[i->rm].b[k] >> 7) << k; c->r[i->reg] = m; DONE(); }
  }
  // Packed integer operations: 66-prefixed, aligned 128-bit source.
  if (pfx != 0x66) UD();
#define EACH(n, e) do { if (src(c, i, &s, 16, 1)) return -1; for (k = 0; k < n; k++) { e; } DONE(); } while (0)
  switch (op) {
    case 0x60: EACH(16, d->b[k] = k & 1 ? s.b[k / 2] : t.b[k / 2]); case 0x61: EACH(8, d->w[k] = k & 1 ? s.w[k / 2] : t.w[k / 2]);
    case 0x62: EACH(4, d->d[k] = k & 1 ? s.d[k / 2] : t.d[k / 2]); case 0x6C: EACH(2, d->q[k] = k ? s.q[0] : t.q[0]);
    case 0x68: EACH(16, d->b[k] = k & 1 ? s.b[8 + k / 2] : t.b[8 + k / 2]); case 0x69: EACH(8, d->w[k] = k & 1 ? s.w[4 + k / 2] : t.w[4 + k / 2]);
    case 0x6A: EACH(4, d->d[k] = k & 1 ? s.d[2 + k / 2] : t.d[2 + k / 2]); case 0x6D: EACH(2, d->q[k] = k ? s.q[1] : t.q[1]);
    case 0x63: EACH(16, d->sb[k] = clamp(k < 8 ? t.sw[k] : s.sw[k - 8], -128, 127)); case 0x67: EACH(16, d->b[k] = clamp(k < 8 ? t.sw[k] : s.sw[k - 8], 0, 255));
    case 0x6B: EACH(8, d->sw[k] = clamp(k < 4 ? t.sd[k] : s.sd[k - 4], -32768, 32767));
    case 0x64: EACH(16, d->b[k] = -(t.sb[k] > s.sb[k])); case 0x65: EACH(8, d->w[k] = -(t.sw[k] > s.sw[k])); case 0x66: EACH(4, d->d[k] = -(t.sd[k] > s.sd[k]));
    case 0x74: EACH(16, d->b[k] = -(t.b[k] == s.b[k])); case 0x75: EACH(8, d->w[k] = -(t.w[k] == s.w[k])); case 0x76: EACH(4, d->d[k] = -(t.d[k] == s.d[k]));
    case 0xDB: EACH(2, d->q[k] = t.q[k] & s.q[k]); case 0xDF: EACH(2, d->q[k] = ~t.q[k] & s.q[k]); case 0xEB: EACH(2, d->q[k] = t.q[k] | s.q[k]); case 0xEF: EACH(2, d->q[k] = t.q[k] ^ s.q[k]);
    case 0xFC: EACH(16, d->b[k] = t.b[k] + s.b[k]); case 0xFD: EACH(8, d->w[k] = t.w[k] + s.w[k]); case 0xFE: EACH(4, d->d[k] = t.d[k] + s.d[k]); case 0xD4: EACH(2, d->q[k] = t.q[k] + s.q[k]);
    case 0xF8: EACH(16, d->b[k] = t.b[k] - s.b[k]); case 0xF9: EACH(8, d->w[k] = t.w[k] - s.w[k]); case 0xFA: EACH(4, d->d[k] = t.d[k] - s.d[k]); case 0xFB: EACH(2, d->q[k] = t.q[k] - s.q[k]);
    case 0xDC: EACH(16, d->b[k] = clamp(t.b[k] + s.b[k], 0, 255)); case 0xDD: EACH(8, d->w[k] = clamp(t.w[k] + s.w[k], 0, 65535)); case 0xD8: EACH(16, d->b[k] = clamp(t.b[k] - s.b[k], 0, 255)); case 0xD9: EACH(8, d->w[k] = clamp(t.w[k] - s.w[k], 0, 65535));
    case 0xEC: EACH(16, d->sb[k] = clamp(t.sb[k] + s.sb[k], -128, 127)); case 0xED: EACH(8, d->sw[k] = clamp(t.sw[k] + s.sw[k], -32768, 32767)); case 0xE8: EACH(16, d->sb[k] = clamp(t.sb[k] - s.sb[k], -128, 127)); case 0xE9: EACH(8, d->sw[k] = clamp(t.sw[k] - s.sw[k], -32768, 32767));
    case 0xDA: EACH(16, d->b[k] = t.b[k] < s.b[k] ? t.b[k] : s.b[k]); case 0xDE: EACH(16, d->b[k] = t.b[k] > s.b[k] ? t.b[k] : s.b[k]); case 0xEA: EACH(8, d->sw[k] = t.sw[k] < s.sw[k] ? t.sw[k] : s.sw[k]); case 0xEE: EACH(8, d->sw[k] = t.sw[k] > s.sw[k] ? t.sw[k] : s.sw[k]);
    case 0xE0: EACH(16, d->b[k] = (t.b[k] + s.b[k] + 1) >> 1); case 0xE3: EACH(8, d->w[k] = (t.w[k] + s.w[k] + 1) >> 1);
    case 0xD5: EACH(8, d->w[k] = (u32)t.w[k] * s.w[k]); case 0xE4: EACH(8, d->w[k] = (u32)t.w[k] * s.w[k] >> 16); case 0xE5: EACH(8, d->w[k] = t.sw[k] * s.sw[k] >> 16); case 0xF4: EACH(2, d->q[k] = (u64)t.d[2 * k] * s.d[2 * k]);
    case 0xF5: EACH(4, d->d[k] = (u32)(t.sw[2 * k] * s.sw[2 * k]) + (u32)(t.sw[2 * k + 1] * s.sw[2 * k + 1]));
    case 0xF6: if (src(c, i, &s, 16, 1)) return -1; for (k = 0; k < 2; k++) { u32 n = 0; for (int j = 0; j < 8; j++) { int e = t.b[8 * k + j] - s.b[8 * k + j]; n += e < 0 ? -e : e; } d->q[k] = n; } DONE();
    case 0xD1: EACH(8, d->w[k] = s.q[0] > 15 ? 0 : t.w[k] >> s.q[0]); case 0xD2: EACH(4, d->d[k] = s.q[0] > 31 ? 0 : t.d[k] >> s.q[0]); case 0xD3: EACH(2, d->q[k] = s.q[0] > 63 ? 0 : t.q[k] >> s.q[0]);
    case 0xF1: EACH(8, d->w[k] = s.q[0] > 15 ? 0 : t.w[k] << s.q[0]); case 0xF2: EACH(4, d->d[k] = s.q[0] > 31 ? 0 : t.d[k] << s.q[0]); case 0xF3: EACH(2, d->q[k] = s.q[0] > 63 ? 0 : t.q[k] << s.q[0]);
    case 0xE1: EACH(8, d->sw[k] = t.sw[k] >> (s.q[0] > 15 ? 15 : s.q[0])); case 0xE2: EACH(4, d->sd[k] = t.sd[k] >> (s.q[0] > 31 ? 31 : s.q[0]));
  }
  UD();
}
