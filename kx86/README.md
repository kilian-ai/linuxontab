# kx86: x86-64 CPU engine for LinuxOnTab 3.0

Runs unmodified x86-64 Linux programs on the 2.0 wasm kernel. The kernel stays the operating system; kx86 is an ordinary guest process that supplies the CPU and translates the x86-64 syscall ABI. It shares no code with Blink, or with kwemu/Unkernel (GPL-2.0).

## Run a program

    sh kx86/build.sh /tmp/lot-build/kx86        # -> /tmp/lot-build/kx86/kx86, copy it into the guest
    kx86 ./program args...                      # inside the guest
    KX86_ROOT=/x86root kx86 ./dynamic-program   # dynamic: existing absolute paths under KX86_ROOT win over the guest's own

In the page: `make-disk.sh` builds a disk with Node, npm, QuickJS and SQLite. Save it as `shell/linux-dist/x86-kx86.ext4` (not deployed), run `./serve.sh 3000`, open `http://localhost:3000/shell/wasm.html?xdisk=linux-dist/x86-kx86.ext4`, then in the guest:

    mkdir -p /opt/x86; mount -t ext4 -o ro /dev/vdc /opt/x86; /opt/x86/setup; node -v

`setup` puts `node`, `npm` and `npx` on PATH and registers kx86 with `binfmt_misc`, so static x86-64 programs start like any other.

| Variable | Meaning |
|---|---|
| `KX86_LOG` | 1 = unsupported syscalls and statistics, 2 = every syscall, 3 = also log each syscall on entry (shows where a thread is stuck) and keep a wasm module the browser rejected |
| `KX86_JIT=0` | interpreter only |
| `KX86_HOT` | executions before an address is translated (default 400; 2 is good for testing, 1 is very slow) |
| `KX86_HEAT` | samples in which a region is found running before it is optimized (default 8) |
| `KX86_CACHE` | directory for saved translations (default `$XDG_CACHE_HOME/kx86`, else `$HOME/.cache/kx86`); 0 = do not save |
| `KX86_MEM` | limit on real guest memory in MiB (default 2048, grown on demand); also backs the high addresses |

`kx86 --container <spec> [-- command]` starts a program inside an unpacked container image (`ctr.c`, `docs/docker-in-browser.md`).
`kx86 --agent <port> <token file> <root>` serves its files, log and shells to the page (`agent.c`).

## Design

- **Memory below 4 GiB is flat.** Guest address `a` is wasm address `gbase + a`. One byte per 4 KiB page (`pf`) says what translated code may do; anything else goes to `mem_slow`. No page-table walk.
- **Addresses above 4 GiB** (`hi.c`): a 47-bit address space on top of the flat memory. A reservation is only a list entry. A 64 KiB chunk gets real memory on first touch, and a small table maps chunk to memory; translated code reads that table directly. Mappings of 1 GiB or more go there. Once a program has one, all its translated code carries the lookup and its no-access reservations of 32 MiB or more go there too. Programs without one keep the plain code.
- **Interpreter** (`interp.c`, `sse.c`, `x87.c`): the reference. It runs cold code and every case the translator declines.
- **Translator** (`jit.c`): a hot address becomes a region of blocks reachable by direct jumps, with small callees inlined. Guest registers are wasm locals across the region, and control flow becomes structured wasm. Regions tail-call each other, skipping the dispatcher. Counters for cold addresses live in a table of their own, so cold code cannot push hot regions out.
- **Two kinds of region.** An address that runs 400 times gets compact code: checks and atomics are calls to helpers at the front of each module, nothing is inlined, and only blocks that have run are included. A region that samples keep finding at work is translated again with everything inline.
- **Translation store** (`cache.c`): finished regions wait in a queue and are loaded up to 32 to a module, or as soon as one of them keeps running. Region code contains nothing specific to a thread, so other threads and forked children load the same modules instead of translating again.
- **Cache between runs.** Regions whose guest code came from a file are appended to one file per program. Each is stored with the address ranges it was made from and a hash of those bytes, and is used only if the ranges are executable and still match, so an updated program never gets old code. Code that programs generate (V8) is not saved. The file belongs to one kx86 build, carries checksums, is locked while written, starts anew at 128 MB, and is refused if it belongs to another user or others can write to it, because its contents run as code. A read-only file works, so an image can ship with one.
- **Precise faults.** Every check in an instruction comes before its first state change. A failed check leaves with `rip` at that instruction and the interpreter raises the fault.
- **Self-modifying code.** Pages holding decoded code are not writable to translated code; a store there drops the translations that include that page.
- **Always interruptible.** Loop back edges spend a budget, then return to the dispatcher, which yields to the kernel.
- **Threads** (`thread.c`): one kernel thread per guest thread. Wasm shares memory between threads but not function tables, so each thread has its own CPU state, decode cache and translations. Once a second thread exists, all code is retranslated with ordered memory accesses and real atomics (x86 promises stronger ordering than wasm on ARM hosts).
- **Fork** starts the child from a clone entry and the copied CPU state. It works from any thread and needs no asyncify. In a threaded program it needs the `entry_fork` rule in `shell/linux-dist-7.1/src/kernel/worker.ts`.
- **Shared mappings** (`shm.c`, `shmem.wat`): every process has its own wasm memory. While one process maps an object it is ordinary memory at full speed. Once a second process maps it, or after `fork`, the bytes live in one place:
  - *Anonymous memory, `/dev/shm`, memfds:* in `env.lot_shm`, a second wasm memory that the runtime gives to all processes (up to 512 MiB, only with `bootMachine({commonMemory: true})`). Translated code gets a copy of the operand in a scratch page and stores it back after the instruction: about 9 ns a load, 18 ns a store. Locked instructions are compare-and-swap loops in the interpreter, about 120 ns. Waiting on a futex between processes still goes through a file and a signal.
  - *Files on a disk,* browsers without wasm multi-memory, or when the 512 MiB are full: the file is the memory. Each access runs in the interpreter under one machine-wide file lock: correct, but microseconds each. `KX86_SHM=0` forces this.
  - When the other processes are gone the object goes back to ordinary memory.
- **CPUID** reports x86-64-v1 plus SSE3, which Chromium uses without asking. Later extensions (SSSE3 and up, AVX, BMI) raise SIGILL.

One deliberate shortcut: translated code assumes flags are not read across `call` and `ret`. The psABI says so and compilers obey, but hand-written assembly that returns a result in a flag could misbehave. `KX86_JIT=0` avoids it.

## Not supported

| Missing | What happens |
|---|---|
| `clone` sharing memory without being a thread, `clone3`, `membarrier`, `rseq` | `ENOSYS`; C libraries fall back |
| Priority-inheritance futexes in shared memory | `ENOSYS` (private ones work) |
| Strict ordering of `rsp`-based and 16-byte SSE accesses, and split locks (misaligned `lock`) against ordinary accesses | plain accesses; could misorder in unusual code |
| Futexes in a child forked from a threaded program that never calls `exec` | may share wake-ups with the parent |
| More than about 2 GiB of memory in use at once | `mmap` returns `ENOMEM`, or the program faults on a high page that cannot get memory (logged with `KX86_LOG=1`) |
| Fixed low mappings over memory that backs high addresses; `mremap` of shared memory above 4 GiB | `ENOMEM` |
| `inotify`, `io_uring`, memfd sealing | error |
| Shared file mappings in fast mode | `read()` from *another* process sees changes only after `msync`, `munmap`, `fork`, `exec` or exit, and a mapping does not see its `write()`s. Changes since then are lost if the process is killed by a signal from outside |
| `O_DIRECT` | accepted but buffered: without an MMU the kernel fails such I/O with `EFAULT`. `fsync` works as usual |
| `MAP_SYNC` with `MAP_SHARED_VALIDATE` | `EOPNOTSUPP`, as on any disk that is not persistent memory |
| Access beyond the end of a mapped file | reads zero, no `SIGBUS` |
| Robust mutexes when the owner is killed from outside | not marked as owner-died |
| `vfork` sharing memory with the parent | works as `fork`; child writes are not visible |
| `prctl(PR_SET_TSC)` | error |
| `SIGKILL` to a busy program | can hang the guest ("scheduling while atomic"). A kernel or runtime bug: the committed runtime does it with Blink too |
| x87 | 64-bit mantissa through binary128; rare double rounding |

## Tests

`tests/`: `cache.sh` with `cache-prog.c` (87 checks: damaged, cut, foreign and read-only files, a replaced program, parallel runs), `threads` (199 checks; add `-pthread`; run on 1 and 4 CPUs), `shared` (158 checks), `segment` (206: atomics, ordering, mode changes under load, `/dev/shm` files through `read` and `write`, killed users), `epoll` (62), `carry` (800,000 checks of adc, sbb, mul; also passes on a Mac), `container` (65: fxsave, file syncing, signal waiting, user ids, System V shared memory, batched sockets), `agent.py` (35; run it in a python container) and `highmem` (205; addresses above 4 GiB and syscall buffers; all need `-pthread`), `sse3` (24,001; add `-msse3`), `node-*.js` (run with an x86-64 musl Node), `ssefuzz` (351 operations, random inputs, one hash each), `ops2def` (integer, defined flags only), `nan`, `mremap`, `parts` (timings), and the SQLite, QuickJS and busybox workloads. `spikes/x86-chromium/conformance/` has the architecture probe and the compute-only signal test. Compile with `x86_64-linux-musl-gcc -static`. Run each with `KX86_JIT=0` and `KX86_HOT=2` and compare. Results: `docs/x86-64-backend.md`.
