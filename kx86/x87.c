// x87: 80-bit registers held as binary128, rounded to a 64-bit mantissa after
// every operation (or 53/24 bits when the control word says so).
#include "kx.h"
#include <signal.h>
#include <string.h>
#define UD() return raise_exc(c, SIGILL, 2, i->ip)
#define DONE() do { c->rip = i->next; return 0; } while (0)
typedef long double ld_t;
typedef union { ld_t f; unsigned __int128 u; } q128;
_Static_assert(sizeof(ld_t) == 16 && __LDBL_MANT_DIG__ == 113, "needs binary128 long double");
void x87_reset(cpu *c) { c->fcw = 0x37F; c->fsw = 0; c->ftop = 0; c->ftag = 0; }

static ld_t rmant(ld_t v, int keep, int mode) {   // keep = explicit fraction bits
  q128 q = {v}; int drop = 112 - keep; unsigned __int128 low = q.u & (((unsigned __int128)1 << drop) - 1), half = (unsigned __int128)1 << (drop - 1);
  int neg = q.u >> 127; if (!low || (q.u >> 112 & 0x7FFF) == 0x7FFF) return v;
  q.u -= low;
  int up = mode == 0 ? low > half || (low == half && (q.u >> drop & 1)) : mode == 1 ? neg : mode == 2 ? !neg : 0;
  if (up) q.u += (unsigned __int128)1 << drop; return q.f;
}
static ld_t rn(cpu *c, ld_t v) { int pc = c->fcw >> 8 & 3; return rmant(v, pc == 0 ? 23 : pc == 2 ? 52 : 63, c->fcw >> 10 & 3); }
static ld_t from80(const u8 *p) {
  u64 m; u16 se; memcpy(&m, p, 8); memcpy(&se, p + 8, 2); q128 q; int e = se & 0x7FFF;
  if (!m) e = 0; else if (e && !(m >> 63)) return __builtin_nanl("");
  else if (!e) { ld_t v = (ld_t)m; q.u = (unsigned __int128)(16383 - 16382 - 63 + 16383 - 1) << 112; v *= 0x1p-8191L; v *= 0x1p-8191L; v *= 0x1p-63L; return se >> 15 ? -v : v; }
  q.u = (unsigned __int128)(se >> 15) << 127 | (unsigned __int128)e << 112 | (unsigned __int128)(m << 1) << 48; return q.f;
}
static void to80(ld_t v, u8 *p) {
  q128 q = {rmant(v, 63, 0)}; int e = q.u >> 112 & 0x7FFF; u64 m = (u64)(q.u >> 49) & ~(1ull << 63); if (e) m |= 1ull << 63;
  u16 se = e | (u16)(q.u >> 127) << 15; memcpy(p, &m, 8); memcpy(p + 8, &se, 2);
}
// The x87 part of the fxsave area, for the sixteen SSE registers see sse.c.
void x87_fx(cpu *c, u8 *p, int load) {
  if (load) { memcpy(&c->fcw, p, 2); u16 s; memcpy(&s, p + 2, 2); c->fsw = s & ~0x3800; c->ftop = s >> 11 & 7; c->ftag = p[4]; for (int k = 0; k < 8; k++) c->st[(c->ftop + k) & 7] = from80(p + 32 + 16 * k); return; }
  u16 w = c->fcw, s = (c->fsw & ~0x3800) | c->ftop << 11; memset(p, 0, 24); memcpy(p, &w, 2); memcpy(p + 2, &s, 2); p[4] = c->ftag;
  for (int k = 0; k < 8; k++) { to80(c->st[(c->ftop + k) & 7], p + 32 + 16 * k); memset(p + 42 + 16 * k, 0, 6); }
}
#define ST(n) c->st[(c->ftop + (n)) & 7]
static void fpush(cpu *c, ld_t v) { c->ftop = (c->ftop - 1) & 7; c->ftag |= 1 << c->ftop; c->st[c->ftop] = v; }
static void fpop(cpu *c) { c->ftag &= ~(1 << c->ftop); c->ftop = (c->ftop + 1) & 7; }
static ld_t rint_m(ld_t v, int mode) {   // round to integer
  q128 q = {v}; int e = (int)(q.u >> 112 & 0x7FFF) - 16383; if (e >= 112) return v;
  if (e < 0) { ld_t a = v < 0 ? -v : v, r = mode == 0 ? (a > 0.5L ? 1 : 0) : mode == 1 ? (v < 0 ? 1 : 0) : mode == 2 ? (v > 0 ? 1 : 0) : 0; return q.u >> 127 ? -r : r; }
  if (e == 0 && mode == 0) { ld_t a = v < 0 ? -v : v, r = a >= 1.5L ? 2 : 1; return v < 0 ? -r : r; }
  if (e == 0) { ld_t a = v < 0 ? -v : v, r = a > 1 && ((mode == 1 && v < 0) || (mode == 2 && v > 0)) ? 2 : 1; return v < 0 ? -r : r; }
  return rmant(v, e, mode);
}
static void fcmp(cpu *c, ld_t b, int eflags) {
  ld_t a = ST(0); int un = a != a || b != b, lt = a < b, eq = a == b;
  if (eflags) set_flags(c, un ? F_ZF | F_PF | F_CF : eq ? F_ZF : lt ? F_CF : 0);
  else c->fsw = (c->fsw & ~0x4700) | (un ? 0x4500 : eq ? 0x4000 : lt ? 0x100 : 0);
}
static ld_t arith(cpu *c, int op, ld_t a, ld_t b) {
  switch (op) { case 0: a = a + b; break; case 1: a = a * b; break; case 4: a = a - b; break; case 5: a = b - a; break; case 6: a = a / b; break; case 7: a = b / a; break; }
  return rn(c, a);
}
static ld_t fsqrt(ld_t v) {
  if (v != v || v == 0) return v; if (v < 0) return -__builtin_nanl("");
  q128 q = {v}; int e = (int)(q.u >> 112 & 0x7FFF) - 16383; if (e == 16384) return v;
  int h = e >> 1; q128 k = {0}; k.u = (unsigned __int128)(16383 - 2 * h) << 112; ld_t m = v * k.f;
  ld_t x = __builtin_sqrt((double)m); x = (x + m / x) / 2; x = (x + m / x) / 2; k.u = (unsigned __int128)(16383 + h) << 112; return x * k.f;
}
static int storei(cpu *c, u8 *p, int n, int mode) {
  ld_t v = rint_m(ST(0), mode), lim = n == 2 ? 0x1p15L : n == 4 ? 0x1p31L : 0x1p63L; i64 r = v >= -lim && v < lim ? (i64)v : (i64)(-1ull << (8 * n - 1)); memcpy(p, &r, n); return 0;
}
int exec_x87(cpu *c, const insn *i) {
  int g = i->op & 7, r = i->reg & 7, n = i->rm & 7; u8 *p; ld_t v; int rm = c->fcw >> 10 & 3;
#define M(sz, w) if (!(p = mem(c, ea_of(c, i), sz, w))) return -1
  if (i->mem) {
    if (g == 0 || g == 2 || g == 4 || g == 6) {   // arithmetic with m32, i32, m64, i16
      if (g == 0) { float f; M(4, 0); memcpy(&f, p, 4); v = f; } else if (g == 2) { i32 w; M(4, 0); memcpy(&w, p, 4); v = w; }
      else if (g == 4) { double f; M(8, 0); memcpy(&f, p, 8); v = f; } else { i16 w; M(2, 0); memcpy(&w, p, 2); v = w; }
      if (r == 2 || r == 3) { fcmp(c, v, 0); if (r == 3) fpop(c); } else ST(0) = arith(c, r, ST(0), v); DONE();
    }
    switch (g * 8 + r) {
      case 010: { float f; M(4, 0); memcpy(&f, p, 4); fpush(c, f); DONE(); }
      case 012: case 013: { M(4, 1); float f = ST(0); memcpy(p, &f, 4); if (r == 3) fpop(c); DONE(); }
      case 015: M(2, 0); memcpy(&c->fcw, p, 2); DONE();
      case 017: M(2, 1); memcpy(p, &c->fcw, 2); DONE();
      case 030: { i32 w; M(4, 0); memcpy(&w, p, 4); fpush(c, w); DONE(); }
      case 031: M(4, 1); storei(c, p, 4, 3); fpop(c); DONE();   // fisttp (SSE3)
      case 051: M(8, 1); storei(c, p, 8, 3); fpop(c); DONE();
      case 071: M(2, 1); storei(c, p, 2, 3); fpop(c); DONE();
      case 032: case 033: M(4, 1); storei(c, p, 4, rm); if (r == 3) fpop(c); DONE();
      case 035: M(10, 0); fpush(c, from80(p)); DONE();
      case 037: M(10, 1); to80(ST(0), p); fpop(c); DONE();
      case 050: { double f; M(8, 0); memcpy(&f, p, 8); fpush(c, f); DONE(); }
      case 052: case 053: { M(8, 1); double f = ST(0); memcpy(p, &f, 8); if (r == 3) fpop(c); DONE(); }
      case 057: { M(2, 1); u16 w = (c->fsw & ~0x3800) | c->ftop << 11; memcpy(p, &w, 2); DONE(); }
      case 070: { i16 w; M(2, 0); memcpy(&w, p, 2); fpush(c, w); DONE(); }
      case 072: case 073: M(2, 1); storei(c, p, 2, rm); if (r == 3) fpop(c); DONE();
      case 075: { i64 w; M(8, 0); memcpy(&w, p, 8); fpush(c, w); DONE(); }
      case 077: M(8, 1); storei(c, p, 8, rm); fpop(c); DONE();
      case 016: case 014: { u32 w[7]; M(28, r == 6); if (r == 6) { w[0] = c->fcw | 0xFFFF0000; w[1] = (c->fsw & ~0x3800) | c->ftop << 11 | 0xFFFF0000; w[2] = 0xFFFF0000; for (int k = 0; k < 8; k++) if (!(c->ftag >> k & 1)) w[2] |= 3 << 2 * k; w[3] = w[4] = w[5] = 0; w[6] = 0; memcpy(p, w, 28); c->fcw |= 0x3F; } else { memcpy(w, p, 28); c->fcw = w[0]; c->fsw = w[1]; c->ftop = w[1] >> 11 & 7; c->ftag = 0; for (int k = 0; k < 8; k++) if ((w[2] >> 2 * k & 3) != 3) c->ftag |= 1 << k; } DONE(); }
    }
    UD();
  }
  if (g == 0) { if (r == 2 || r == 3) { fcmp(c, ST(n), 0); if (r == 3) fpop(c); } else ST(0) = arith(c, r, ST(0), ST(n)); DONE(); }
  if (g == 4 || g == 6) {   // DC/DE encode sub/subr and div/divr swapped
    if (g == 6 && r == 3) { if (n != 1) UD(); fcmp(c, ST(1), 0); fpop(c); fpop(c); DONE(); }
    if (r == 2 || r == 3) UD(); ST(n) = arith(c, r >= 4 ? r ^ 1 : r, ST(n), ST(0)); if (g == 6) fpop(c); DONE();
  }
  switch (g * 8 + r) {
    case 010: fpush(c, ST(n)); DONE();
    case 011: v = ST(0); ST(0) = ST(n); ST(n) = v; DONE();
    case 012: if (n) UD(); DONE();
    case 014: if (n == 0) ST(0) = -ST(0); else if (n == 1) { q128 q = {ST(0)}; q.u = q.u << 1 >> 1; ST(0) = q.f; } else if (n == 4) fcmp(c, 0, 0); else if (n == 5) { q128 q = {ST(0)}; int e = q.u >> 112 & 0x7FFF; int cl = !(c->ftag >> c->ftop & 1) ? 0x4100 : e == 0x7FFF ? (ST(0) != ST(0) ? 0x100 : 0x500) : ST(0) == 0 ? 0x4000 : 0x400; c->fsw = (c->fsw & ~0x4700) | cl | (q.u >> 127 ? 0x200 : 0); } else UD(); DONE();
    case 015: { static const ld_t k[7] = {1.0L, 3.32192809488736234787031942948939L, 1.44269504088896340735992468100189L, 3.14159265358979323846264338327950L, 0.301029995663981195213738894724493L, 0.693147180559945309417232121458177L, 0.0L}; if (n > 6) UD(); fpush(c, rmant(k[n], 63, 0)); DONE(); }
    case 017: { if (n == 2) { ST(0) = rn(c, fsqrt(ST(0))); DONE(); } if (n == 4) { ST(0) = rint_m(ST(0), rm); DONE(); }
      if (n == 0) { ld_t a = ST(0), b = ST(1); ld_t x = a < 0 ? -a : a, y = b < 0 ? -b : b; if (!(y > 0) || x - x != 0) { ST(0) = b != b || x == x ? (y - y != 0 && x - x == 0 ? a : -__builtin_nanl("")) : a; c->fsw &= ~0x4700; DONE(); }
        int q = 0; while (x >= y) { ld_t t = y; while (x / 2 >= t) t *= 2; if (t == y) q++; else if (t == 2 * y) q += 2; else if (t == 4 * y) q += 4; x -= t; } ST(0) = a < 0 ? -x : x; c->fsw = (c->fsw & ~0x4700) | (q & 1) << 9 | (q >> 1 & 1) << 14 | (q >> 2 & 1) << 8; DONE(); }
      if (n == 5) { int e = ST(1) > 40000 ? 40000 : ST(1) < -40000 ? -40000 : (int)ST(1); v = ST(0); for (; e > 0 && v - v == 0; e--) v *= 2; for (; e < 0 && v != 0; e++) v /= 2; ST(0) = rn(c, v); DONE(); } UD(); }
    case 016: if (n == 6) { c->ftop = (c->ftop - 1) & 7; DONE(); } if (n == 7) { c->ftop = (c->ftop + 1) & 7; DONE(); } UD();
    case 020 ... 023: case 030 ... 033: { static const u8 k[4] = {2, 4, 6, 10}; if (cc_cond(c->ccop, c->ccd, c->ccs, k[r & 3] ^ (g == 3))) ST(0) = ST(n); DONE(); }
    case 025: if (n != 1) UD(); fcmp(c, ST(1), 0); fpop(c); fpop(c); DONE();
    case 034: if (n == 3) x87_reset(c); else if (n == 2) c->fsw &= 0x7F00; else UD(); DONE();
    case 035: case 036: fcmp(c, ST(n), 1); DONE();
    case 050: c->ftag &= ~(1 << ((c->ftop + n) & 7)); DONE();
    case 052: case 053: ST(n) = ST(0); if (r == 3) fpop(c); DONE();
    case 054: case 055: fcmp(c, ST(n), 0); if (r == 5) fpop(c); DONE();
    case 074: { if (n) UD(); u16 w = (c->fsw & ~0x3800) | c->ftop << 11; memcpy(&c->r[RAX], &w, 2); DONE(); }
    case 075: case 076: fcmp(c, ST(n), 1); fpop(c); DONE();
  }
  UD();
}
