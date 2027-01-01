/* SSE3: expected values are worked out in plain C. Runs each op often enough to be translated. */
#include <pmmintrin.h>
#include <stdio.h>
#include <string.h>
static int n, bad; static void eq(const char *w, __m128 v, float a, float b, float c, float d) { float e[4] = {a, b, c, d}; n++; if (memcmp(&v, e, 16)) { bad++; if (bad < 20) printf("BAD %s\n", w); } }
static void eqd(const char *w, __m128d v, double a, double b) { double e[2] = {a, b}; n++; if (memcmp(&v, e, 16)) { bad++; if (bad < 20) printf("BAD %s\n", w); } }
int main(void) {
  unsigned ax = 1, bx, cx = 0, dx; __asm__("cpuid" : "+a"(ax), "=b"(bx), "+c"(cx), "=d"(dx)); n++; if (!(cx & 1)) { bad++; puts("BAD cpuid"); }
  static char raw[64]; for (int i = 0; i < 2000; i++) { volatile float q = i * 1.25f; float a = q, b = q + 2, c = -q, d = q * 3, e = q - 7, f = 9, g = q * q, h = 1 / (q + 1); __m128 x = _mm_setr_ps(a, b, c, d), y = _mm_setr_ps(e, f, g, h); __m128d u = _mm_setr_pd(a, h), v = _mm_setr_pd(g, e);
    eq("movshdup", _mm_movehdup_ps(x), b, b, d, d); eq("movsldup", _mm_moveldup_ps(x), a, a, c, c); eq("haddps", _mm_hadd_ps(x, y), a + b, c + d, e + f, g + h); eq("hsubps", _mm_hsub_ps(x, y), a - b, c - d, e - f, g - h); eq("addsubps", _mm_addsub_ps(x, y), a - e, b + f, c - g, d + h);
    eqd("movddup", _mm_movedup_pd(u), a, a); double m = q; eqd("movddup m", _mm_loaddup_pd(&m), q, q); eqd("haddpd", _mm_hadd_pd(u, v), (double)a + h, (double)g + e); eqd("hsubpd", _mm_hsub_pd(u, v), (double)a - h, (double)g - e); eqd("addsubpd", _mm_addsub_pd(u, v), (double)a - g, (double)h + e);
    memcpy(raw + 3, &x, 16); __m128i w = _mm_lddqu_si128((void *)(raw + 3)); n++; bad += !!memcmp(&w, &x, 16);
    double t = i * 1.9 - 900; short s; int k; long long l; __asm__("fldl %3\n fisttps %0\n fldl %3\n fisttpl %1\n fldl %3\n fisttpll %2" : "=m"(s), "=m"(k), "=m"(l) : "m"(t)); n++; if (s != (short)t || k != (int)t || l != (long long)t) { bad++; puts("BAD fisttp"); } }
  printf("sse3: %d checks, %d bad\n", n, bad); return !!bad;
}
