// kx86: x86-64 userspace CPU engine for LinuxOnTab 3.0 (wasm32 host).
// See README.md for the design. SDM = Intel Software Developer's Manual.
#ifndef KX_H
#define KX_H
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t i8; typedef int16_t i16; typedef int32_t i32; typedef int64_t i64;

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI };
enum { F_CF = 1, F_PF = 4, F_AF = 16, F_ZF = 64, F_SF = 128, F_DF = 0x400, F_OF = 0x800 };
#define F_ARITH (F_CF | F_PF | F_AF | F_ZF | F_SF | F_OF)

// Lazy flags: ccop = kind * 4 + log2(size); flags come from ccd/ccs on demand.
enum {
  CC_EFLAGS,  // ccs = the flag bits themselves
  CC_ADD,     // ccd = result, ccs = second operand
  CC_SUB,     // ccd = first operand, ccs = second operand (cmp fuses with jcc)
  CC_LOGIC,   // ccd = result
  CC_INC,     // ccd = result, ccs = preserved CF
  CC_DEC,
  CC_SHL,     // ccd = result, ccs = value shifted by count - 1
  CC_SAR,     // same, for shr and sar
  CC_IMUL,    // ccd, ccs = the operands
};
#define CCOP(kind, lg) ((kind) * 4 + (lg))

typedef union {
  u8 b[16]; u16 w[8]; u32 d[4]; u64 q[2]; i8 sb[16]; i16 sw[8]; i32 sd[4]; i64 sq[2];
  float f[4]; double lf[2];
} __attribute__((aligned(16))) xmm_t;

typedef struct cpu {
  u64 r[16];
  u64 rip;
  u64 ccd, ccs;
  u32 ccop;
  i32 budget;            // back edges left before translated code must return
  u64 fs, gs;
  u32 df;                // direction flag, 0 or 1
  u32 mxcsr;
  xmm_t x[16];
  long double st[8];     // binary128 on wasm32, rounded to 64-bit mantissa
  u16 fcw, fsw; u8 ftop, ftag;  // ftag: bit per physical register, 1 = valid
  u32 from;              // the region that ran last: its slot in ht, and 1 << 16 if it is optimized
  u32 slow;              // translated code left because this instruction needs the interpreter
  int sig, code, err; u64 addr;  // pending synchronous exception
  volatile u32 sig_pending;      // an asynchronous signal may be deliverable
  u32 alt_flags; u64 sigmask, alt_sp, alt_size, suspend_mask; int suspended;
  u64 clear_tid;
  int shl; void *shrec;  // shared memory: lock held by this instruction, private copies in use (shm.c)
  volatile u32 dsig;     // KX_SIG arrived
  u32 shf, scr, shn, sha;   // segments: table slot of shmem.wat, scratch page, bytes to store back and where to
  u8 *shadow;            // locked instruction in progress: its memory operand, see locked()
} cpu;

typedef struct insn {
  u64 ip, next, disp, imm;
  u8 map;                // 0 = one-byte, 1 = 0F, 2 = 0F38, 3 = 0F3A
  u8 op, len, rex, osz, asz, rep, lock, seg;  // rep: 0, F2, F3; seg: 0, 4 fs, 5 gs
  u8 hasmodrm, mem, reg, rm, riprel, scale;
  i8 base, index;
  u8 size;               // operand size in bytes: 1, 2, 4, 8
  u8 ctx;                // translator: which inlined call this copy belongs to
} insn;

// ---- memory: guest address a lives at host address gbase + a ----
enum { P_R = 1, P_W = 2, P_X = 4, P_HI = 8, P_SH = 0x10, P_COH = 0x20, P_CODE = 0x40, P_MAPPED = 0x80 };
enum { Q_R = 1, Q_W = 2, Q_RN = 4, Q_WN = 8 };  // fast bits; N = next page too
#define NPAGES (1u << 20)
extern u8 pp[NPAGES];    // true protection
extern u8 pf[NPAGES];    // what translated code may do without asking
extern u8 *gbase; extern u64 glimit;
u8 *mem_slow(cpu *, u64 a, u32 n, int need);
static inline u8 *mem(cpu *c, u64 a, u32 n, int w) {
  if (!(a >> 32) && (pf[a >> 12] & (w ? Q_WN : Q_RN))) return gbase + (u32)a;
  return mem_slow(c, a, n, w ? P_W : P_R);
}
int mem_check(cpu *, u64 a, u32 n, int need);
void mem_flag(u64 a, u64 len, int set, int clear);
// ---- shared mappings (shm.c) ----
#define KX_SIG 63        // host signal between kx86 processes
extern int sh_nreg;
u8 *memk(cpu *, u64 a, u32 n, int w); void sh_commit(cpu *);   // memory for system calls
u8 *sh_access(cpu *, u64 a, u32 n, int w); void sh_end(cpu *, int ok);
void sh_lock(void); void sh_unlock(void); void sh_service(void);
i64 sh_mmap(cpu *, u64 a, u64 len, int prot, int fl, int fd, i64 off); i64 sh_mremap(cpu *, u64 a, u64 old, u64 len, int fl);
void sh_unmap(u64 a, u64 len); int sh_canwrite(u64 a, u64 len); i64 sh_sync(u64 a, u64 len, int disk); void sh_file(int fd, int after, u64 off, u64 n); extern int sh_files; int sh_ownfd(int fd);
void sh_prefork(void); void sh_postfork(int ok); void sh_child(cpu *); void sh_leave(void); void sh_rejoin(void);
int sh_is(u64 a); i64 sh_futex(cpu *, u64 a, int op, u32 val, const i64 *ts, u32 val2, u64 a2, u32 val3);
extern u32 *sva, sh_looked, sh_lookat;   // segment address of each shared page, 0 if it has none
u32 sh_xlat(cpu *, u32 f, u32 n, int w); void sh_put(cpu *); u32 sh_lockaddr(u64 a, u32 n); u64 sh_ld(u32 a, u32 n); int sh_cas(u32 a, u64 old, u64 v, u32 n);
// ---- addresses above 4 GiB (hi.c) ----
// P_HI marks arena pages behind them; their fast bits are shifted by 4, so a
// stray low address cannot reach them.
#define HTLB 8192
extern int hi; extern u64 htlb[HTLB];
u32 hi_miss(u64 a); u32 hi_force(u64 a); int hi_state(u64 a); int hi_perm(u64 a); u32 flat_l(u64 a); void hi_each(u64 a, u64 len, void (*f)(u64, u64, u64), u64 arg);
int hi_any(u64 a, u64 len); int hi_mapped(u64 a, u64 len); i64 hi_map(u64 a, u64 len, int prot); i64 hi_unmap(u64 a, u64 len); i64 hi_place(u64 want, u64 len); i64 hi_protect(u64 a, u64 len, int prot); void hi_zero(u64 a, u64 len);
static inline u32 hi_flat(u64 a) { u64 e = __atomic_load_n(&htlb[a >> 16 & (HTLB - 1)], 5); return e >> 20 == a >> 16 && e ? ((u32)e << 12) + (u32)(a & 65535) : hi ? hi_miss(a) : 0; }
// Arena address of a guest address, 0 if there is none.
static inline u32 flat(u64 a) { return a >> 32 ? hi_flat(a) : pp[a >> 12] & P_HI ? 0 : (u32)a; }
// Translations and decoded instructions go stale page by page (pgen), or all at
// once (code_gen). code_sum changes with either.
extern volatile u32 code_gen, code_sum, pgen[NPAGES];
void code_stale(u64 page);        // mem_lock held
static inline u32 cpage(u64 a) { return (a >> 32 ? hi_flat(a) : (u32)a) >> 12; }
static inline u32 igen(u64 ip, u64 next) { return code_gen + pgen[cpage(ip)] + pgen[cpage(next - 1)]; }
u32 mem_span(u64 a, u64 n);      // the same for a range, 0 unless it is contiguous in the arena
int mem_state(u64 a);            // true protection of a page
int mem_any(u64 a, u64 len);     // is anything mapped here?
i64 mem_map_low(u64 want, u64 len, int prot, int fixed); void mem_refresh(u64 lo, u64 hi); void mem_zero(u64 a, u64 len);
void mem_mark_code(u64);
void mem_init(u64 limit);
i64 mem_map(u64 want, u64 len, int prot, int fixed);
i64 mem_protect(u64 a, u64 len, int prot);
i64 mem_unmap(u64 a, u64 len);
int mem_mapped(u64 a, u64 len);
void mem_layout(u64 mmap_base);

int decode_marked(cpu *, u64 ip, insn *);
int decode(cpu *, u64 ip, insn *);              // 0, or -1 with an exception set
int raise_exc(cpu *, int sig, int code, u64 addr);  // always returns -1
enum { S_OK, S_EXC = -1, S_SYSCALL = 1 };
int step(cpu *);
int exec_insn(cpu *, const insn *);
int exec_sse(cpu *, const insn *);
int exec_x87(cpu *, const insn *);
void x87_reset(cpu *); void x87_fx(cpu *c, u8 *p, int load);
u64 ea_of(cpu *, const insn *);
u32 cc_flags(u32 op, u64 d, u64 s);
int cc_cond(u32 op, u64 d, u64 s, int cond);
static inline u32 get_flags(cpu *c) { return cc_flags(c->ccop, c->ccd, c->ccs); }
static inline void set_flags(cpu *c, u32 f) { c->ccop = CC_EFLAGS; c->ccs = f & F_ARITH; c->ccd = 0; }

void run(cpu *) __attribute__((noreturn));
// Region table, also read by translated code when one region jumps to another.
#define HN (1 << 16)
typedef struct { u64 ip; u32 fn, gen; } hent;
#define DC 32768
typedef struct { insn i; u32 gen; } dcent;
#define PH 4096
#define MAXG 8192
struct pnode { u32 next, page, h; };
struct pnd { volatile u32 on; int code; u32 a, b, v; };
// Everything one guest thread owns. The cpu comes first: THR(c) gets back here.
typedef struct thr {
  cpu c;
  volatile int gone;     // exiting
  volatile int alive;    // cleared by the kernel when the host thread is gone
  volatile int safe;     // > 0: holds no direct pointer into guest memory
  volatile u32 epoch, wk, fwait;   // dispatch count; shared futex: wake-up word, host address slept on
  u32 tid, stack_top, tls_base; u64 ptid, ctid, robust;
  u8 tp[256], tls[256] __attribute__((aligned(16)));
  struct pnd pend[65];
  char path[2][4400]; int pathn;
  struct pnode *pool; u32 pcap, pn, phead[PH];   // which regions contain code from which page
  u32 grp[MAXG];         // first table slot of each loaded group (cache.c), 0 = not loaded
  hent ht[HN]; u32 hits[HN];     // installed regions; translated code looks here only
  hent vt[HN]; u32 vhits[HN];    // the region last pushed out of each slot, for the dispatcher
  hent cold[HN];                 // addresses without a region: fn counts executions
  dcent dc[DC];
  u8 scratch[8192];      // one page of it, see sh_xlat
} thr;
#define THR(c) ((thr *)(c))
extern thr T0; extern _Thread_local thr *self;
extern int mt;           // set once the process has had a second thread
void robust_all(cpu *); void thread_init(void); void thread_exit(cpu *, int code) __attribute__((noreturn));
i64 sys_clone(cpu *, u64 fl, u64 sp, u64 ptid, u64 ctid, u64 tls);
long kx_futex(void *p, int op, u32 v, const i64 *ts, void *p2, u32 v3);
void host_mask(cpu *); void kx_lock(volatile int *); void kx_unlock(volatile int *);
void thr_quiesce(void); void thr_wake_range(u8 *p, u64 n);
void mem_lock(void); void mem_unlock(void); void jit_lock(void); void jit_unlock(void);
#define HASH(ip) (((ip) ^ (ip) >> 16) & (HN - 1))
void thr_drop_page(u64 page); void region_swap(cpu *c, u32 h); void region_install(cpu *, u64 ip, u32 fn, const u32 *pages, int n);
void jit_init(void); void jit_reset(cpu *); void jit_stats(void);
typedef void (*jitfn)(cpu *);
int jit_want(cpu *, u64 ip, int why);   // 1 = there is now a region for ip
enum { W_LOOK, W_HOT, W_AGAIN, W_HEAT };
const u8 *jit_helpers(u32 *n, u32 *bytes, const u8 **types);
// Kind of code being generated: bit 0 = ordered memory accesses (threads),
// 1 = high address lookups, 2 = no tail calls, 4 = stores to shared segments
// (bit 3 is the optimizing tier, in cache.c). Bits are only ever added.
extern volatile u32 jv; void jit_variant(u32 bit);
// ---- cache.c ----
struct crange { u64 a; u32 n; };
void cache_open(void); void cache_exit(void); void cache_child(void); int cache_ownfd(int fd); void cache_filecode(u64 a, u64 len);
int cache_maybe(u64 ip); int cache_find(cpu *, u64 ip, int optimized); int cache_queued(u64 ip); int cache_full(void); void cache_drop(void); void cache_flush(void); int cache_tailcalls(void); void cache_stats(void);
int cache_add(u64 ip, int tier, const u8 *body, u32 len, const struct crange *, u32 nr);
void dep_reset(void); int dep(u64 a); int dep_install(cpu *, u64 ip, u32 slot, u32 gen0); void thr_forget_groups(void);

void do_syscall(cpu *);
void deliver_pending(cpu *); void deliver_exc(cpu *);
void load_program(cpu *, const char *path, int argc, char **argv, char **envp);
extern int kx_log; extern const char *guest_exe;
void klog(const char *, ...);
#endif
