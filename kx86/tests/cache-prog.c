// Guest side of cache.sh: many small functions, a fork and threads. Built twice
// with a different K, which changes the code's bytes but not its layout.
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>
#ifndef K
#define K 0x11223344
#endif
#define F(n) static __attribute__((noinline)) unsigned f##n(unsigned x) { for (int i = 0; i < 300; i++) x = (x ^ (K + n)) * (2 * n + 1) + (x >> (n % 13 + 1)) + i; return x; }
#define T(n) F(n##0) F(n##1) F(n##2) F(n##3) F(n##4) F(n##5) F(n##6) F(n##7)
#define U(n) f##n##0, f##n##1, f##n##2, f##n##3, f##n##4, f##n##5, f##n##6, f##n##7
T(1) T(2) T(3) T(4) T(5) T(6) T(7) T(8) T(9)
static unsigned (*const f[])(unsigned) = {U(1), U(2), U(3), U(4), U(5), U(6), U(7), U(8), U(9)};
static unsigned all(unsigned x) { for (int r = 0; r < 12; r++) for (unsigned k = 0; k < sizeof f / sizeof *f; k++) x = f[k](x + k); return x; }
static void *th(void *a) { return (void *)(long)all((long)a); }
int main(int c, char **v) {
  unsigned h = all(1); printf("one %08x\n", h); fflush(stdout);
  if (c > 1) { pthread_t t[3]; void *r; for (long k = 0; k < 3; k++) pthread_create(&t[k], 0, th, (void *)k); for (int k = 0; k < 3; k++) { pthread_join(t[k], &r); printf("thread %08x\n", (unsigned)(long)r); } }
  else { int p = fork(), s; if (!p) _exit(all(7) >> 24 ^ all(9) >> 24); waitpid(p, &s, 0); printf("child %x\n", s); }
  return 0;
}
