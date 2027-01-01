// Instruction boundaries, prefixes, REX, ModRM/SIB, displacement, immediates.
#include "kx.h"
#include <signal.h>

// ModRM presence, one bit per opcode (SDM vol. 2, appendix A).
static int has_modrm(int map, int op) {
  if (map >= 2) return 1;
  if (map == 0) {
    if (op < 0x40) return (op & 7) < 4;
    return op == 0x63 || op == 0x69 || op == 0x6B || (op >= 0x80 && op <= 0x8F) ||
           op == 0xC0 || op == 0xC1 || op == 0xC6 || op == 0xC7 ||
           (op >= 0xD0 && op <= 0xD3) || (op >= 0xD8 && op <= 0xDF) ||
           op == 0xF6 || op == 0xF7 || op == 0xFE || op == 0xFF;
  }
  if (op == 0x05 || op == 0x0B || op == 0x31 || op == 0x77 || op == 0xA0 || op == 0xA1 ||
      op == 0xA2 || op == 0xA8 || op == 0xA9 || (op >= 0x80 && op <= 0x8F) ||
      (op >= 0xC8 && op <= 0xCF) || (op >= 0x06 && op <= 0x0A) || (op >= 0x30 && op <= 0x37))
    return 0;
  return 1;
}
static int invalid64(int op) {   // one-byte opcodes that #UD in 64-bit mode
  switch (op) {
    case 0x06: case 0x07: case 0x0E: case 0x16: case 0x17: case 0x1E: case 0x1F: case 0x27:
    case 0x2F: case 0x37: case 0x3F: case 0x60: case 0x61: case 0x62: case 0x82: case 0x9A:
    case 0xC4: case 0xC5: case 0xCE: case 0xD4: case 0xD5: case 0xD6: case 0xEA: return 1;
  }  // 62/C4/C5 are EVEX/VEX: the CPU profile has no AVX, so they #UD as well
  return 0;
}

int decode(cpu *c, u64 ip, insn *i) {
  u64 p = ip; int b; const u8 *q = 0;
  if (ip >> 47) return raise_exc(c, SIGSEGV, 128, 0);
  // Fetch checks X per page; a fetch fault reports the exact byte's address.
#define NEXT() ({ if (!q || !(p & 4095)) { u32 f_ = flat(p); int s_ = f_ ? pp[f_ >> 12] : mem_state(p); \
    if (!f_ || !(s_ & P_X)) { c->err = 0x14 | !!(s_ & P_MAPPED); return raise_exc(c, SIGSEGV, s_ & P_MAPPED ? 2 : 1, p); } q = gbase + f_; } \
    if (p - ip >= 15) return raise_exc(c, SIGSEGV, 128, 0); p++; *q++; })
  *i = (insn){.ip = ip, .base = -1, .index = -1};
  for (;;) {
    b = NEXT();
    if (b == 0x66) i->osz = 1; else if (b == 0x67) i->asz = 1;
    else if (b == 0xF2 || b == 0xF3) i->rep = b; else if (b == 0xF0) i->lock = 1;
    else if (b == 0x64) i->seg = 4; else if (b == 0x65) i->seg = 5;
    else if (b == 0x26 || b == 0x2E || b == 0x36 || b == 0x3E) ;
    else if ((b & 0xF0) == 0x40) {     // REX counts only right before the opcode
      int n = NEXT();
      if (n == 0x66 || n == 0x67 || (n >= 0xF0 && n <= 0xF3 && n != 0xF1) || n == 0x64 || n == 0x65 ||
          n == 0x26 || n == 0x2E || n == 0x36 || n == 0x3E || (n & 0xF0) == 0x40) { p--; q--; continue; }
      i->rex = b; b = n; break;
    } else break;
  }
  if (b == 0x0F) {
    i->map = 1; b = NEXT();
    if (b == 0x38) i->map = 2, b = NEXT(); else if (b == 0x3A) i->map = 3, b = NEXT();
  } else if (invalid64(b)) return raise_exc(c, SIGILL, 2, ip);
  i->op = b;
  i->size = i->rex & 8 ? 8 : i->osz ? 2 : 4;
  if ((i->hasmodrm = has_modrm(i->map, b))) {
    int m = NEXT(), mod = m >> 6;
    i->reg = (m >> 3 & 7) | (i->rex & 4) << 1;
    i->rm = (m & 7) | (i->rex & 1) << 3;
    if (mod != 3) {
      i->mem = 1;
      if ((m & 7) == 4) {
        int s = NEXT();
        i->scale = s >> 6;
        i->index = (s >> 3 & 7) | (i->rex & 2) << 2;
        if (i->index == 4) i->index = -1;
        i->base = (s & 7) | (i->rex & 1) << 3;
        if ((s & 7) == 5 && mod == 0) { i->base = -1; mod = 2; }
      } else if ((m & 7) == 5 && mod == 0) i->riprel = 1, mod = 2;
      else i->base = i->rm;
      if (mod == 1) i->disp = (i64)(i8)NEXT();
      else if (mod == 2) { u32 d = 0; for (int k = 0; k < 4; k++) d |= (u32)NEXT() << 8 * k; i->disp = (i64)(i32)d; }
    }
  }
  // Immediates: n bytes, sign-extended to 64 bits.
  int n = 0, z = i->size == 2 ? 2 : 4;
  if (i->map == 0) {
    if (b < 0x40) n = (b & 7) == 4 ? 1 : (b & 7) == 5 ? z : 0;
    else if (b >= 0xB8 && b <= 0xBF) n = i->size == 8 ? 8 : z;
    else if (b >= 0xB0 && b <= 0xB7) n = 1;
    else if (b >= 0x70 && b <= 0x7F) n = 1;
    else if (b >= 0xE0 && b <= 0xE7) n = 1;
    else if (b >= 0xA0 && b <= 0xA3) n = i->asz ? 4 : 8;
    else switch (b) {
      case 0x68: case 0x69: case 0x81: case 0xC7: case 0xA9: n = z; break;
      case 0x6A: case 0x6B: case 0x80: case 0x83: case 0xA8: case 0xC0: case 0xC1: case 0xC6:
      case 0xCD: case 0xEB: n = 1; break;
      case 0xE8: case 0xE9: n = 4; break;
      case 0xC2: n = 2; break;
      case 0xC8: n = 3; break;
      case 0xF6: n = (i->reg & 7) < 2 ? 1 : 0; break;
      case 0xF7: n = (i->reg & 7) < 2 ? z : 0; break;
    }
  } else if (i->map == 1) {
    if (b >= 0x80 && b <= 0x8F) n = 4;
    else if ((b >= 0x70 && b <= 0x73) || b == 0xA4 || b == 0xAC || b == 0xBA || b == 0xC2 ||
             b == 0xC4 || b == 0xC5 || b == 0xC6) n = 1;
  } else if (i->map == 3) n = 1;
  if (n) {
    u64 v = 0; for (int k = 0; k < n; k++) v |= (u64)NEXT() << 8 * k;
    i->imm = n < 8 ? (u64)((i64)(v << (64 - 8 * n)) >> (64 - 8 * n)) : v;
  }
  i->len = p - ip; i->next = p;
  if (i->riprel) i->disp += p;
  // LOCK is legal only on a memory-destination read-modify-write (SDM LOCK).
  if (i->lock) {
    int ok = 0, r = i->reg & 7;
    if (i->map == 0) ok = (b < 0x38 && (b & 7) < 2) || ((b >= 0x80 && b <= 0x83) && r != 7) ||
                          b == 0x86 || b == 0x87 || ((b == 0xF6 || b == 0xF7) && (r == 2 || r == 3)) ||
                          ((b == 0xFE || b == 0xFF) && r < 2);
    else if (i->map == 1) ok = b == 0xAB || b == 0xB3 || b == 0xBB || (b == 0xBA && r > 4) ||
                               b == 0xB0 || b == 0xB1 || b == 0xC0 || b == 0xC1 || (b == 0xC7 && r == 1);
    if (!ok || !i->mem) return raise_exc(c, SIGILL, 2, ip);
  }
  return 0;
}
