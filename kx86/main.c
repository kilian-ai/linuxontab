// Entry point, ELF loading, AMD64 process stack (psABI 3.4), dispatch loop.
#include "kx.h"
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
int kx_log; const char *guest_exe;
void sys_init(void); void container_main(const char *, int, char **); void agent_main(char **);
extern u64 brk_start, brk_cur, brk_end;
__attribute__((export_name("__lot_big_memory"))) void lot_big_memory(void) {}
// Start at the size the module declares, not at 128 MiB: fork copies all of it, and Safari counts all of it.
__attribute__((export_name("__lot_small_start"))) void lot_small_start(void) {}
u64 kx_tsc(void);
void klog(const char *f, ...) {
  if (!kx_log) return; char b[512]; va_list a; va_start(a, f); static u64 t0; if (!t0) t0 = kx_tsc(); int n = snprintf(b, sizeof b, "kx86[%d]: ", (int)syscall(SYS_gettid)); if (kx_log > 1) n += snprintf(b + n, sizeof b - n, "%.1f ms ", (kx_tsc() - t0) / 1e6); n += vsnprintf(b + n, sizeof b - n, f, a); va_end(a); write(2, b, n < sizeof b ? n : sizeof b - 1);
}
u64 kx_tsc(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ull + t.tv_nsec; }
static void die(const char *p, const char *m) { dprintf(2, "kx86: %s: %s\n", p, m); _exit(126); }

struct img { u64 base, entry, phdr, end; int phnum; char interp[256]; };
static void load_elf(const char *path, u64 dyn, struct img *o) {
  Elf64_Ehdr h; Elf64_Phdr ph[64]; int fd = open(path, O_RDONLY | O_CLOEXEC); if (fd < 0) die(path, strerror(errno));
  if (read(fd, &h, sizeof h) != sizeof h || memcmp(h.e_ident, ELFMAG, 4)) die(path, "not an ELF file");
  if (h.e_ident[EI_CLASS] != ELFCLASS64 || h.e_ident[EI_DATA] != ELFDATA2LSB || h.e_machine != EM_X86_64) die(path, "not a little-endian x86-64 ELF");
  if (h.e_type != ET_EXEC && h.e_type != ET_DYN) die(path, "not an executable");
  if (h.e_phentsize != sizeof *ph || !h.e_phnum || h.e_phnum > 64) die(path, "bad program headers");
  if (pread(fd, ph, h.e_phnum * sizeof *ph, h.e_phoff) != (ssize_t)(h.e_phnum * sizeof *ph)) die(path, "short program headers");
  memset(o, 0, sizeof *o); o->base = h.e_type == ET_DYN ? dyn : 0; o->phnum = h.e_phnum;
  for (int k = 0; k < h.e_phnum; k++) {
    Elf64_Phdr *p = &ph[k];
    if (p->p_type == PT_INTERP) { if (p->p_filesz > 255 || pread(fd, o->interp, p->p_filesz, p->p_offset) < 0) die(path, "bad PT_INTERP"); }
    if (p->p_type != PT_LOAD || !p->p_memsz) continue;
    if (p->p_filesz > p->p_memsz || ((p->p_vaddr ^ p->p_offset) & 4095)) die(path, "bad load segment");
    u64 a = o->base + p->p_vaddr, lo = a & -4096ull, hi = (a + p->p_memsz + 4095) & -4096ull;
    if (hi < lo || hi > glimit) die(path, "segment outside guest memory");
    int pr = (p->p_flags & PF_R ? 1 : 0) | (p->p_flags & PF_W ? 2 : 0) | (p->p_flags & PF_X ? 4 : 0);
    if (mem_mapped(lo, 1)) lo += 4096;   // segments may share a boundary page
    if (hi > lo && mem_map(lo, hi - lo, pr, 1) < 0) die(path, "cannot map segment");
    for (u64 n = 0; n < p->p_filesz;) { ssize_t r = pread(fd, gbase + a + n, p->p_filesz - n, p->p_offset + n); if (r <= 0) die(path, "short segment"); n += r; }
    if (pr & 4) cache_filecode(a, p->p_filesz);
    if (h.e_phoff >= p->p_offset && h.e_phoff < p->p_offset + p->p_filesz) o->phdr = a + h.e_phoff - p->p_offset;
    if (hi > o->end) o->end = hi;
  }
  if (!o->end) die(path, "no load segments"); o->entry = o->base + h.e_entry; close(fd);
}
void load_program(cpu *c, const char *path, int argc, char **argv, char **envp) {
  struct img m, in; load_elf(path, 0x400000, &m); u64 entry = m.entry, ibase = 0;
  brk_start = brk_cur = m.end; brk_end = m.end + (32 << 20); mem_layout(brk_end); brk_end &= -4096ull;
  if (m.interp[0]) {
    char b[512]; const char *root = getenv("KX86_ROOT"); snprintf(b, sizeof b, "%s%s", root ? root : "", m.interp);
    u64 at = (brk_end + 0xfffff) & -0x100000ull; load_elf(b, at, &in); entry = in.entry; ibase = in.base; mem_layout(in.end);
  }
  u64 sz = 8 << 20; i64 stk = mem_map_low(0, sz, 3, 0); if (stk < 0) die(path, "no stack");
  mem_map(stk, 4096, 0, 1);   // guard page
  u64 sp = stk + sz; int ec = 0; while (envp[ec]) ec++;
#define PUSHB(p, n) (sp -= (n), memcpy(gbase + sp, p, n), sp)
  u8 rnd[16]; syscall(SYS_getrandom, rnd, 16, 0); u64 *v = calloc(argc + ec + 64, 8); int n = 1 + argc + 1 + ec + 1; v[0] = argc;
  // Same order as Linux, strings ascending and adjacent: programs that set their title rely on it.
  sp -= 8; u64 fn = PUSHB(path, strlen(path) + 1);
  for (int k = ec; k--;) v[argc + 2 + k] = PUSHB(envp[k], strlen(envp[k]) + 1);
  for (int k = argc; k--;) v[1 + k] = PUSHB(argv[k], strlen(argv[k]) + 1);
  u64 plat = PUSHB("x86_64", 7), rn = PUSHB(rnd, 16);
  u64 aux[] = {AT_PHDR, m.phdr, AT_PHENT, 56, AT_PHNUM, m.phnum, AT_PAGESZ, 4096, AT_BASE, ibase, AT_FLAGS, 0, AT_ENTRY, m.entry, AT_UID, getuid(), AT_EUID, geteuid(), AT_GID, getgid(), AT_EGID, getegid(),
               AT_SECURE, 0, AT_CLKTCK, 100, AT_HWCAP, 0x07888111, AT_RANDOM, rn, AT_PLATFORM, plat, AT_EXECFN, fn, AT_NULL, 0};
  memcpy(v + n, aux, sizeof aux); n += sizeof aux / 8;
  sp = (sp - n * 8) & -16ull; memcpy(gbase + sp, v, n * 8); free(v);
  c->r[RSP] = sp; c->rip = entry; c->mxcsr = 0x1F80; x87_reset(c); set_flags(c, 0);
}

static int use_jit = 1; static u32 hot = 400, heat = 8;
static u32 sample = 8192;    // back edges and region changes between two looks at what is running
 u64 st_step, st_disp;
void jit_reset(cpu *c) { thr *t = THR(c); memset(t->ht, 0, sizeof t->ht); memset(t->vt, 0, sizeof t->vt); memset(t->phead, 0, sizeof t->phead); memset(t->grp, 0, sizeof t->grp); t->pn = 0; code_gen++; }
void run(cpu *c) {
  u32 tick = 0, turns = 0; hent *ht = THR(c)->ht, *vt = THR(c)->vt, *cold = THR(c)->cold; u32 *hits = THR(c)->hits;
  for (;;) {
    THR(c)->epoch++;
    // A compute-only program must still enter the kernel, or it could not be
    // preempted or signalled (Blink's worst bug).
    if (c->budget <= 0) {
      u32 f = c->from; c->budget = sample; if (!(f >> 16) && ht[f].fn && ht[f].gen == code_gen && ++hits[f] == heat) jit_want(c, ht[f].ip, W_HEAT);   // found here often: optimize it
      if (++turns >= (1 << 18) / sample) { turns = 0; sched_yield(); }
    }
    if (++tick >= 1 << 16) { tick = 0; sched_yield(); }
    if (c->sig_pending) deliver_pending(c);
    u32 h = HASH(c->rip);
    if (ht[h].ip != c->rip && vt[h].ip == c->rip && vt[h].gen == code_gen) region_swap(c, h);
    if (ht[h].ip == c->rip && ht[h].gen == code_gen && ht[h].fn) { st_disp++; c->slow = 0; ((jitfn)(uintptr_t)ht[h].fn)(c); if (c->sig) { deliver_exc(c); continue; } if (!c->slow) continue; }
    else if (use_jit) {
      hent *q = &cold[h]; u32 n;
      if (q->ip != c->rip || q->gen != code_gen) { *q = (hent){.ip = c->rip, .gen = code_gen}; if (cache_maybe(c->rip) && jit_want(c, c->rip, W_LOOK)) { q->ip = ~0ull; continue; } }
      if (++q->fn >= hot) { n = q->fn - hot; if (!n || (n & 63) == 0 && n <= 1024 || n == hot * 8) if (jit_want(c, c->rip, n && n != hot * 8 ? W_AGAIN : W_HOT)) { q->ip = ~0ull; continue; } }
    }
    for (;;) {
      u64 ip = c->rip; int r = step(c); st_step++;
      if (r == S_SYSCALL) { do_syscall(c); break; }
      if (r < 0) { deliver_exc(c); break; }
      if (c->rip - ip > 15 || c->rip == ip) break;   // taken branch: a possible block start
    }
  }
}
void stats_main(void) { klog("%u pages of code rewritten, %u full invalidations\n", code_sum, code_gen - 1); klog("interpreted %llu instructions, %llu dispatches\n", st_step, st_disp); }
extern char **environ;
int main(int argc, char **argv) {
  if (argc == 5 && !strcmp(argv[1], "--agent")) agent_main(argv + 2);
  if (argc > 2 && !strcmp(argv[1], "--container")) container_main(argv[2], argc > 4 && !strcmp(argv[3], "--"), argv + 4);
  char **envp = environ; thread_init();
  const char *s = getenv("KX86_LOG"); if (s) kx_log = atoi(s);
  if ((s = getenv("KX86_JIT")) && *s == '0') use_jit = 0; if ((s = getenv("KX86_HOT"))) hot = atoi(s); if ((s = getenv("KX86_HEAT"))) heat = atoi(s); if ((s = getenv("KX86_SAMPLE"))) sample = atoi(s);
  int k = 1; if (k < argc && !strcmp(argv[k], "-0")) k++; int z = k == 2;
  if (k >= argc) { dprintf(2, "usage: kx86 program [args]\n"); return 2; }
  u64 mb = (s = getenv("KX86_MEM")) ? atoi(s) : 2048; mem_init(mb << 20);
  static char real[4096]; if (!realpath(argv[k], real)) die(argv[k], strerror(errno)); guest_exe = real;
  const char *path = argv[k]; if (z) k++;
  klog("start\n"); cpu *c = &T0.c; load_program(c, path, argc - k, argv + k, envp); c->budget = 1 << 18; klog("loaded\n"); if (use_jit) jit_init(); sys_init(); run(c);
}
