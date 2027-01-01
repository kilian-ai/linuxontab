# LinuxOnTab 3.0: x86-64 backend

Status 2026-12-31. The backend is a new engine, [kx86](../kx86/README.md). Blink stays in 2.0 and is used here only as a comparison.

## Why a new engine

Blink walks emulated page tables on memory access and translates small pieces. kx86 uses flat memory, keeps registers in wasm locals and compiles whole loops. The 2.0 kernel has no MMU, so kx86 runs as a normal process and needs no kernel change; `fork` in a threaded program needs one small change to the page runtime (`worker.ts`). (kwemu lives inside an MMU kernel; that could be a later step.)

## Test results

Headless guest under Node, 7.1 kernel. No x86 hardware or QEMU was available: expected values come from Intel's manual, Linux behaviour, or agreement between engines.

| Test | kx86 | Blink |
|---|---|---|
| Architecture probe | 40 of 40 | 27 of 40 |
| Compute-only program can be killed | yes | no |
| Blink `test/asm` | 31 of 32 | 32 of 32 |
| Blink `test/func` | 26 of 30 | 23 of 30 |
| Thread suite (199 checks), 5 runs each on 1 and 4 CPUs | all pass | not run |
| Shared memory suite (127 checks), 1 and 4 CPUs, with and without translator | all pass | not run |
| epoll, eventfd, timerfd, signalfd, signal masks (62 checks) | all pass | not run |
| Translator hashes, 5 programs | same as Blink on 4; `ops2` hashes undefined flags, `ops2def` agrees | reference |
| 351 SSE operations | interpreter = translator | differs on some arithmetic ops that can produce NaN |
| NaN rules | 1900 of 1900 | 900 of 1900 |
| Faults, `mremap`, self-modifying code | pass | `mremap` not run |

kx86 `test/asm` failure: `cmpxchg16b`, not in x86-64-v1, so SIGILL is intended.
kx86 `test/func` failures: `robust_exit` (never ends with musl, whose `pthread_kill` does not return `ESRCH` for an exited thread; robust mutexes are covered by the thread suite); `trap_rdtsc` (`PR_SET_TSC`); `largefile` (reports 1 GiB for a 5 GiB file, as Blink does); `busted` (`int3` handling; also fails in Blink, cause not investigated).

Real programs that ran with the expected output: SQLite (including `integrity_check`), QuickJS, busybox `ash` with pipes, fork, exec, traps and gzip, and a dynamically linked musl program.

**Node 24.18.1** (unmodified x86-64 musl build, V8 compiling to x86 as usual) runs: timers, files, HTTP server and client, worker threads with `SharedArrayBuffer`, child processes, zlib, brotli, ECDSA, AES-GCM, Intl, and `npm -v`. Installing packages was not tried: the test guest has no network.

**Chromium 131** (unmodified Alpine x86-64 build, headless, one process) runs: it renders text, canvas and backgrounds to a screenshot, loads pages from files and over local HTTP, and runs JavaScript with V8's JIT on or off. The plain test page passed 5 of 5 runs without the JIT, and a heavier page (2,000 elements, maps, primes) 3 of 3 with it. Not tried: a window on the X server, multiple processes, real web sites, a browser as the host.

Drawing on a canvas needs `--disable-accelerated-2d-canvas`. Without it Chromium stops on its own `NOTREACHED` check with these no-GPU flags, and does the same under Blink.

What it needed besides high addresses: SSE3, private priority-inheritance futexes, `statfs`, `fallocate`, and three kx86 bug fixes: directory listing always failed (the buffer pointer was clamped instead of its size), `getrlimit` ignored an unwritable result buffer, and a path string next to an unreadable page was rejected.

## Speed

Milliseconds, lower is better, translation time included. **Mostly single runs** on a laptop: treat as indicative. A repeat was spoiled by the machine sleeping.

| Workload | kx86 | Blink with its translator | Ratio |
|---|---|---|---|
| FNV hash loop | 32 | 170 | 5.3x |
| qsort | 177 | 415 | 2.3x |
| snprintf | 111 | 154 | 1.4x |
| fib(27) | 13.5 | 16.4 | 1.2x |
| Matrix multiply | 1.7 | 13.9 | 8x |
| memcpy 40 MiB | 1.0 | 610 | about 600x (one host copy) |
| malloc/free | 42 | 142 | 3.4x |
| SQLite script | 1215 | 2831 | 2.3x |
| QuickJS fib / sort / regex | 87 / 302 / 45 | 341 / 1555 / 61 | 3.9x / 5.1x / 1.4x |
| QuickJS json / float / bigint | 713 / 173 / 14 | 1573 / 932 / 15 | 2.2x / 5.4x / 1.1x |

The first seven rows pair kx86 with Blink's figures from the run just before it, not the same guest. All predate the change that grows guest memory on demand. Not measured: a browser, v86, native.

Rerun with thread support, two runs: SQLite 1116 and 1179 ms, QuickJS fib 58/60, sort 202/206, regex 28/30, json 449/456, float 138/128, bigint 10/10; the first seven rows are unchanged within noise. Blink was not rerun.

Threads: the same programs after starting a second thread run at the same speed. 1, 2 and 4 threads with equal work each took 202, 203 and 223 ms on 4 virtual CPUs. Creating and joining a thread costs about 40 ms, because each one is a new worker. Sharing translations did not change that (60 threads: 2.3 s before and after), so the cost is starting the worker.

Node, single runs, 2 to 4 virtual CPUs (the first two with the default threshold of 400):

| Command | kx86 | Blink |
|---|---|---|
| `tests/node-basic.js`, by its own clock | 1.4 to 2.1 s | 40 s (then crashed on exit) |
| `npm -v` | 11 s | not finished in the 100 s limit shared with the runs above |

Blink ran with its usual Node settings (no optimizing compiler). Most of the kx86 time is compiling regions: `npm -v` at threshold 40 loaded 21,000 wasm modules (200 MB).

Chromium, same page over HTTP, V8 JIT off, one run each in the same guest: kx86 15 s, Blink 35 s. The heavier page with V8's JIT takes about 25 s on kx86.

Cost of high addresses (Mac in Low Power Mode, so compare only within a line):

| Comparison | Result |
|---|---|
| Ordinary programs, final build against one with the ordinary-path edits undone, medians of 4 | same within noise (fnv 54/57, qsort 454/441, snprintf 238/254, fib 36/40, malloc 123/120 ms) |
| The same loop on low and on high memory | 15 and 25 ms |
| `npm -v` kept low, and forced to use high addresses | 8.5 and 12 s |

### Memory shared by several processes

Before, the shared file was the memory and every access took a machine-wide file lock. Now it is a second wasm memory (`kx86/shm.c`). Headless guest,
4 virtual CPUs, 2027-01-01, unmodified Docker images:

| Workload | Before | Now |
|---|---|---|
| php:8.3-apache, loop of 200,000 steps, with opcache as the image sets it | 9,300 to 9,600 ms | 78 to 158 ms, mostly 85 to 90 |
| the same with opcache off (no shared memory involved) | 42 to 67 ms | 43 to 67 ms |
| postgres:17, insert 2,000 rows with a primary key | 1,130 ms | 133 ms |
| postgres:17, count and sum over them | 84 ms | 15 ms |
| postgres:17, create table | 340 ms | 48 ms |
| postgres:17, `sum` over `generate_series(1, 200000)` (hardly any shared memory) | 312 ms | 323 ms |
| 100 semaphore round trips between two processes | 78 ms | 41 ms |

In the page: 5,000 rows into Postgres 9.2 s before, 0.49 s now. The Postgres figures were taken before a last shortening of the load path.

### Start-up, with batching, compact code and the cache

Wall-clock seconds for the whole command, 4 virtual CPUs, Low Power Mode off, old and new build in the same guest. Not comparable with the seconds above, which were measured in other conditions.

| Command | Before | Empty cache | Saved cache | Runs |
|---|---|---|---|---|
| `node a.js` (files, timers, small script) | 2.0 | 1.55 | 1.3 | 3 each |
| `npm -v` | 7.2 | 3.8 | 2.9 | 3 each |
| Chromium, small page | 7.4 (ran first) | 4.2 | 3.6 | 1, 1, 2 |
| Chromium, heavy page, V8 JIT on | 14.0 (ran last) | 7.7 (ran first) | 5.8 | 1, 1, 2 |

In 15 more Chromium runs (5 each of the heavy page, the small page, and the small page with V8's JIT off) every result was correct.

Most of the gain comes from smaller code: 58.8 MB of wasm for `npm -v` before, and a 7.4 MB cache file for Node now. Batching and caching alone, with the old code shape, took `npm -v` only from 7.7 to about 5 s. Lower translation thresholds (150, 50, 20) were no better than 400.

Ordinary programs, medians of 3 before and after: SQLite 1201 and 979 ms, QuickJS fib 65/59, sort 235/217, regex 45/18, json 498/425, float 137/136, qsort 237/238, fib 17.6/20.8, malloc 71/70. The price is the very first run: short hot loops start in compact code, and QuickJS fib took 98 ms against 63 (one run).

### npm install

Works in the browser page and headless, over the real registry. Ran correctly afterwards: is-odd, express serving a request, TypeScript's `tsc`, esbuild (a native x86-64 Go program, started by Node and directly), and `npx cowsay`.

Seconds, 4 virtual CPUs, headless, single runs with other programs loading the Mac: is-odd 20 the first time and 13 after, express (68 packages) 46 then 38, against 53 then 40 before cold counters got their own table. In the page with one virtual CPU, before that change: is-odd 22, express 73, TypeScript 51, compiling a one-line file with `tsc` 89. After it: express 46, esbuild about 35, with less else running on the Mac.

Where the 13 s go: about half is npm loading its own JavaScript. The work is spread over thousands of briefly used regions with no hot spot. Lower translation thresholds, more eager optimization, V8 flags and Node's compile cache (npm already uses it) did not help. The interpreter still runs about 90 million instructions, one in six decoded anew.

### Claude Code

`@anthropic-ai/claude-code@2.1.112`, the last version in plain JavaScript, installs in the page and runs interactively up to its login choice; no sign-in or conversation was tried. `claude --version` takes about 12 s. It needs Node's longer connection timeout, which `demo-setup` sets. From 2.1.113 on the package is a native program (317 MB in 2.1.358), which stops with an illegal instruction at `popcnt`: kx86 would need the instruction sets up to SSE4.2, and possibly more after that.

## Next

1. `SIGKILL` to a busy program can hang the guest. Reproduced on the committed 2.0 runtime with Blink, so not a kx86 bug.
2. True `vfork` sharing: glibc's `posix_spawn` reports a failed `exec` through it.
3. Translate the remaining fallbacks (16-bit rotates, x87).
4. Faster interpreter for code that runs only briefly; it dominates `npm install`. Carry chains (`adc`, `sbb`) with live flags still fall back, and AES-GCM runs at about 8 MB/s.
5. Chromium in a window, console row, shipping a filled translation cache on the disk.
