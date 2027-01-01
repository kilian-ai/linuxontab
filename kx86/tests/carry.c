/* adc and sbb of every size with all flags, mul, and carry chains, checked against plain C. */
#include <stdio.h>
#include <stdint.h>
typedef uint64_t u64; static int n, bad; static u64 s = 88172645463325252ull;
static u64 rnd(void) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; static const u64 e[] = {0, 1, ~0ull, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0x7fffffff, 0x80000000, 0xffffffff, 0x7fffffffffffffff, 0x8000000000000000, 15, 16}; return s & 0x300 ? s * 0x2545F4914F6CDD1Dull : e[(s >> 20) % 15]; }
#define C(x, ...) do { n++; if (!(x)) { if (bad++ < 10) { printf("BAD %s: ", #x); printf(__VA_ARGS__); puts(""); } } } while (0)
static u64 want(u64 a, u64 b, int c, int bits, int sub, u64 *f) {
  u64 m = bits == 64 ? ~0ull : (1ull << bits) - 1; a &= m; b &= m; unsigned __int128 w = sub ? (unsigned __int128)a - b - c : (unsigned __int128)a + b + c; u64 r = (u64)w & m, t = 1ull << (bits - 1);
  int cf = sub ? a < (unsigned __int128)b + c : (w >> bits) & 1, of = sub ? !!((a ^ b) & (a ^ r) & t) : !!(~(a ^ b) & (a ^ r) & t);
  *f = cf | !(__builtin_popcountll(r & 255) & 1) << 2 | ((a ^ b ^ r) & 16) | !r << 6 | !!(r & t) << 7 | of << 11; return r;
}
#define OP(name, in, suf, T, bits, sub) static void name(u64 a, u64 b, int c) { T r = a; u64 f, g; \
  __asm__ volatile("btl $0, %k[c]\n" in suf " %[b], %[r]\n pushfq\n popq %[f]" : [r] "+q"(r), [f] "=r"(f) : [b] "q"((T)b), [c] "r"(c) : "cc"); \
  T x = want(a, b, c, bits, sub, &g); C(r == x && (f & 0x8d5) == g, "%s %llx %llx %d = %llx %llx, want %llx %llx", #name, a, b, c, (u64)r, f & 0x8d5, (u64)x, g); \
  T q = a, y; unsigned char cf, le, pe; __asm__ volatile("btl $0, %k[c]\n" in suf " %[b], %[r]\n setc %[cf]\n setle %[le]\n setp %[pe]" : [r] "+q"(q), [cf] "=&q"(cf), [le] "=&q"(le), [pe] "=&q"(pe) : [b] "m"(*(T[1]){(T)b}), [c] "r"(c) : "cc"); \
  C(q == x && cf == (g & 1) && le == (!!(g & 64) | (!!(g & 128) ^ !!(g & 2048))) && pe == !!(g & 4), "%s conditions %llx %llx %d", #name, a, b, c); }
OP(adc8, "adc", "b", uint8_t, 8, 0) OP(adc16, "adc", "w", uint16_t, 16, 0) OP(adc32, "adc", "l", uint32_t, 32, 0) OP(adc64, "adc", "q", u64, 64, 0)
OP(sbb8, "sbb", "b", uint8_t, 8, 1) OP(sbb16, "sbb", "w", uint16_t, 16, 1) OP(sbb32, "sbb", "l", uint32_t, 32, 1) OP(sbb64, "sbb", "q", u64, 64, 1)
static void chain(u64 a, u64 b) {   // four words, and multiply-accumulate as OpenSSL does it
  u64 x[4] = {a, b, rnd(), rnd()}, y[4] = {b, rnd(), a, rnd()}, r[4], t[4]; unsigned char c; unsigned __int128 w = 0;
  __asm__ volatile("movq (%1),%%rax\n addq (%2),%%rax\n movq %%rax,(%3)\n movq 8(%1),%%rax\n adcq 8(%2),%%rax\n movq %%rax,8(%3)\n movq 16(%1),%%rax\n adcq 16(%2),%%rax\n movq %%rax,16(%3)\n movq 24(%1),%%rax\n adcq 24(%2),%%rax\n movq %%rax,24(%3)\n setc %0" : "=&q"(c) : "r"(x), "r"(y), "r"(r) : "rax", "cc", "memory");
  for (int k = 0; k < 4; k++) { w += (unsigned __int128)x[k] + y[k]; t[k] = w; w >>= 64; } C(r[0] == t[0] && r[1] == t[1] && r[2] == t[2] && r[3] == t[3] && c == (int)w, "add chain");
  __asm__ volatile("movq (%1),%%rax\n subq (%2),%%rax\n movq %%rax,(%3)\n movq 8(%1),%%rax\n sbbq 8(%2),%%rax\n movq %%rax,8(%3)\n movq 16(%1),%%rax\n sbbq 16(%2),%%rax\n movq %%rax,16(%3)\n movq 24(%1),%%rax\n sbbq 24(%2),%%rax\n movq %%rax,24(%3)\n setc %0" : "=&q"(c) : "r"(x), "r"(y), "r"(r) : "rax", "cc", "memory");
  int br = 0; for (int k = 0; k < 4; k++) { unsigned __int128 v = (unsigned __int128)y[k] + br; t[k] = x[k] - (u64)v; br = x[k] < v; } C(r[0] == t[0] && r[1] == t[1] && r[2] == t[2] && r[3] == t[3] && c == br, "sub chain");
  u64 lo, hi; __asm__ volatile("mulq %3\n addq %4,%0\n adcq $0,%1" : "=&a"(lo), "=&d"(hi) : "0"(a), "r"(b), "r"(x[2]) : "cc"); w = (unsigned __int128)a * b + x[2]; C(lo == (u64)w && hi == (u64)(w >> 64), "mul %llx %llx = %llx:%llx", a, b, hi, lo);
  // school-book 64x64 from 16-bit pieces, so the check does not lean on mul itself
  u64 p[9] = {0}; for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { u64 q = (u64)(uint32_t)((a >> 16 * i & 0xffff) * (b >> 16 * j & 0xffff)); p[i + j] += q & 0xffff; p[i + j + 1] += q >> 16; }
  for (int k = 0; k < 8; k++) { p[k + 1] += p[k] >> 16; p[k] &= 0xffff; } __asm__ volatile("mulq %3" : "=a"(lo), "=d"(hi) : "0"(a), "r"(b) : "cc"); C(hi == (p[4] | p[5] << 16 | p[6] << 32 | p[7] << 48) && lo == (p[0] | p[1] << 16 | p[2] << 32 | p[3] << 48), "mul high %llx %llx", a, b);
}
int main(void) {
  for (int k = 0; k < 40000; k++) { u64 a = rnd(), b = rnd(); int c = rnd() >> 7 & 1; adc8(a, b, c); adc16(a, b, c); adc32(a, b, c); adc64(a, b, c); sbb8(a, b, c); sbb16(a, b, c); sbb32(a, b, c); sbb64(a, b, c); chain(a, b); }
  printf("carry: %d checks, %d bad\n", n, bad); return !!bad;
}
