// SPDX-License-Identifier: MIT

import { platform } from "./platform.ts";

export interface Instance extends WebAssembly.Instance {
  exports: {
    __indirect_function_table: WebAssembly.Table;
    boot(): void;
    trigger_irq(irq: number): void;
    syscall(
      nr: number,
      arg0: number,
      arg1: number,
      arg2: number,
      arg3: number,
      arg4: number,
      arg5: number,
    ): number;
    get_thread_area(): number;
    /** LinuxOnTab: size of the pending exec args (pre-7.1 userspace compat). */
    get_args_length(): number;
    copy_siginfo(to: number): number;
    clear_siginfo(): void;
  };
}

export interface UserContext {
  module: WebAssembly.Module;
  memory: WebAssembly.Memory;
  // The JS API cannot recover a memory's maximum after construction.
  maximum_pages: number;
}

const supported_user_module_imports = new Set([
  "env\0memory\0memory",
  "linux\0syscall\0function",
  "linux\0get_thread_area\0function",
  "linux\0copy_siginfo\0function",
  // LinuxOnTab: binaries built against the pre-7.1 ABI (all shipped packages)
  // fetch their argv/envp through these two host imports; see the compat
  // shims in worker.ts.
  "linux\0get_args_length\0function",
  "linux\0get_args\0function",
]);

/** Whether every import can be supplied when a userspace module is instantiated. */
export function user_module_imports_supported(module: WebAssembly.Module): boolean {
  return WebAssembly.Module.imports(module).every(({ module, name, kind }) =>
    supported_user_module_imports.has(`${module}\0${name}\0${kind}`) ||
    // LinuxOnTab: WALI (Rust) modules import wali.SYS_* plus env.* hooks that
    // the wali bridge supplies at instantiation (a missing one fails loudly).
    (kind === "function" && (module === "wali" || module === "env")) ||
    // LinuxOnTab: WASI preview1 modules (GOOS=wasip1 Go); src/lot/wasi-bridge.js.
    (kind === "function" && module === "wasi_snapshot_preview1"),
  );
}

/**
 * Allocates a shared memory, halving the maximum whenever the engine refuses
 * to reserve that much address space, degrading as far as the initial size.
 */
/*
 * LinuxOnTab: one more memory, the same one in every process. A module loaded
 * with lot_wasm_load may import it as env.lot_shm (kx86 keeps MAP_SHARED pages
 * there). Fixed size, so that nobody has to learn about growth; the host only
 * commits what is touched. Undefined if the host won't give us one.
 */
export function allocate_shm(): WebAssembly.Memory | undefined {
  for (let pages = is_ios ? 2048 : 8192; pages >= 1024; pages /= 2) {
    try {
      return new WebAssembly.Memory({ initial: pages, maximum: pages, shared: true });
    } catch { /* try a smaller one */ }
  }
  return undefined;
}

export function allocate_shared_memory(
  initial_pages: number,
  preferred_maximum_pages: number,
  allocate: (descriptor: WebAssembly.MemoryDescriptor) => WebAssembly.Memory = (descriptor) =>
    new WebAssembly.Memory(descriptor),
): { memory: WebAssembly.Memory; maximum_pages: number } {
  let maximum_pages = preferred_maximum_pages;
  for (;;) {
    try {
      return {
        memory: allocate({
          initial: initial_pages,
          maximum: maximum_pages,
          shared: true,
        }),
        maximum_pages,
      };
    } catch (error) {
      const smaller_maximum = Math.max(initial_pages, Math.floor(maximum_pages / 2));
      if (!(error instanceof RangeError) || smaller_maximum >= maximum_pages) {
        throw error;
      }
      maximum_pages = smaller_maximum;
    }
  }
}

/*
 * LinuxOnTab: Chromium gives one page (with all its frames and workers) address
 * space for 125 memories, whatever their size, and frees an unused one only at
 * the next garbage collection of the worker that held it. A process that sits
 * in a wasm loop never has one. Asking for a large buffer, which nobody
 * touches, makes V8 collect at once (about 1 ms). transfer(0) gives the buffer
 * itself back at once: left to the collector, a few containers' worth of them
 * filled the 4 GB a page has for arrays.
 */
const user_agent = globalThis.navigator?.userAgent ?? "";
const is_v8 = /Chrome|Node\.js/.test(user_agent);
export const is_ios = /iPhone|iPad|iPod/.test(user_agent);
const is_webkit = !is_v8 && /AppleWebKit/.test(user_agent);
/*
 * Safari reserves a memory's maximum, in an area that all array buffers share:
 * 64 GiB on a Mac and in the iOS simulator, but 16 GiB on a real iPhone. There
 * the first three memories take 4 GiB each, whatever their maximum is, so that
 * all processes together have about 3.7 GiB. When it is full, fork fails and
 * then Safari ends the page (WebKit: Gigacage.h, maxNumWasmFastMemories).
 */
/*
 * What a C program starts with. An iPhone kills a page that uses too much, and
 * fork writes all of the copy, so programs start at 16 MiB there and grow.
 */
export const USER_MEMORY_DEFAULT_MIN_PAGES = is_ios ? 256 : 2048;
export const USER_MEMORY_HOST_MAX_PAGES = is_ios ? 3072 : is_webkit ? 16384 : 65536;
/* On an iPhone, small programs (the shell and its tools) get 64 MiB at most. */
export function program_maximum_pages(maximum: number, program_bytes: number): number {
  return is_ios && program_bytes < 3 * 2 ** 20 ? Math.min(maximum, 1024) : maximum;
}
/* And a forked copy 96 MiB, or 32 MiB more than it has: most of them soon run another program. */
export function fork_maximum_pages(maximum: number, pages: number): number {
  return is_ios ? Math.min(maximum, Math.max(1536, pages + 512)) : maximum;
}
/*
 * Of an iPhone's three 4 GiB areas, the machine's own memories use two. Programs
 * must not get the third: when one that had it ends, and a small array then lands
 * in the gap, every new memory first asks for 4 GiB in vain, and meanwhile other
 * requests fail. So the machine keeps it. If it is taken, this costs 64 KiB each.
 */
export function hold_fast_memories(): WebAssembly.Memory[] {
  const held: WebAssembly.Memory[] = [];
  try { while (is_ios && held.length < 2) held.push(new WebAssembly.Memory({ initial: 1, maximum: 32, shared: true })); } catch { /* as it is */ }
  return held;
}
let tiny_module: WebAssembly.Module | undefined;
export function release_unused_memories(): void {
  // Once its few 4 GiB areas are taken, Safari does a full collection before it makes any
  // memory, so a small one will do (2 MiB: under 1 MiB is scarce, see new_bytes). Two, in case the first still gets such an area.
  // (Do not ask for a memory that cannot fit: that also collects, but other workers'
  // requests fail meanwhile. And large array buffers only start a quick collection, which
  // leaves older objects alone.)
  if (is_ios) {
    for (let i = 0; i < 2; i++) {
      try { new WebAssembly.Memory({ initial: 1, maximum: 32, shared: true }); } catch { /* only the attempt matters */ }
    }
    // That finds the garbage. Safari frees it when it next makes an object of the same kind,
    // or in idle time, which a worker that waits inside the kernel never has. A memory is
    // kept by its program's instance and by its buffer, so make a few of those as well.
    try {
      tiny_module ??= new WebAssembly.Module(new Uint8Array([0, 0x61, 0x73, 0x6d, 1, 0, 0, 0]));
      for (let i = 0; i < 8; i++) { new WebAssembly.Instance(tiny_module); new SharedArrayBuffer(1); }
      new WebAssembly.Memory({ initial: 1, maximum: 32, shared: true });
    } catch { /* as above */ }
    return;
  }
  if (!is_v8) return;
  try { (new ArrayBuffer(512 * 2 ** 20) as ArrayBuffer & { transfer?(n: number): ArrayBuffer }).transfer?.(0); } catch { /* only the attempt matters */ }
}

/*
 * A new array. Safari on an iPhone, short of address space, refuses arrays of
 * about 64 KB to 1 MB while it still has plenty for larger ones. Then take
 * part of a larger one: the rest is never touched, so it costs nothing.
 */
export function new_bytes(length: number): Uint8Array<ArrayBuffer> {
  try {
    return new Uint8Array(length);
  } catch (error) {
    if (length >= 2 ** 20) throw error;
    return new Uint8Array(new ArrayBuffer(2 ** 20), 0, length);
  }
}

/* A copy of (possibly shared) memory. */
export function clone_bytes(source: Uint8Array<ArrayBufferLike>): Uint8Array<ArrayBuffer> {
  try {
    return source.slice() as Uint8Array<ArrayBuffer>;   // in Chrome far faster than set()
  } catch {
    const copy = new_bytes(source.byteLength);
    copy.set(source);
    return copy;
  }
}

/* A tenth of a second. Even the four bytes to wait on can be refused. */
function pause(): void {
  try { Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, 100); } catch { /* then without a pause */ }
}

/* Anything that needs memory in a worker: make room and try again for three seconds before giving up. */
export function with_memory<T>(make: () => T): T {
  for (let i = 0; (is_v8 || is_webkit) && i < 30; i++) {
    try {
      return make();
    } catch (error) {
      if (!(error instanceof RangeError) && !/memory/i.test(String(error))) throw error;
      release_unused_memories();
      pause();
    }
  }
  return make();
}

/* For a process, in its worker: processes that just ended may still hold theirs. */
export function allocate_user_memory(initial_pages: number, maximum_pages: number) {
  const wanted = maximum_pages;
  for (let i = 0; (is_v8 || is_webkit) && i < (is_ios ? 80 : 30); i++) {
    // An iPhone has room for about 20 programs of 192 MiB. When it is short, a program gets
    // less, down to 72 MiB (kx86 needs 66 to start anything): most are small tools that end soon.
    if (is_ios && i) maximum_pages = Math.min(wanted, Math.max(initial_pages + 256, i < 4 ? 2048 : i < 12 ? 1536 : 1152));
    try {
      return { memory: new WebAssembly.Memory({ initial: initial_pages, maximum: maximum_pages, shared: true }), maximum_pages };
    } catch {
      release_unused_memories();
      pause();
    }
  }
  return allocate_shared_memory(initial_pages, maximum_pages);
}

/*
 * Read memory.buffer immediately before constructing a view so growth in
 * another worker is visible. Turn invalid bounds and host exceptions into an
 * ordinary failure result for kernel copy helpers.
 *
 * Omitting length returns the remainder of the current memory. Fork uses this
 * to derive the child's initial page count and bytes from the same view.
 */
export function memory_bytes(
  memory: WebAssembly.Memory,
  address: number,
  length?: number,
): Uint8Array<ArrayBufferLike> | null {
  try {
    const buffer = memory.buffer;
    const view_length = length ?? buffer.byteLength - address;
    if (
      !Number.isSafeInteger(address) ||
      !Number.isSafeInteger(view_length) ||
      address < 0 ||
      view_length < 0 ||
      view_length > buffer.byteLength ||
      address > buffer.byteLength - view_length
    ) {
      return null;
    }
    return new Uint8Array(buffer, address, view_length);
  } catch {
    return null;
  }
}

const WASM_USER_MEMORY_NONE = 0;
const WASM_USER_MEMORY_SHARE = 1;
const WASM_USER_MEMORY_COPY = 2;

/** Values for the kernel.terminate_machine guest/host ABI. */
export const MachineTerminationReason = {
  Clean: 0,
  Panic: 1,
} as const;

/** Values for the kernel.terminate_machine guest/host ABI. */
export type MachineTerminationReason =
  (typeof MachineTerminationReason)[keyof typeof MachineTerminationReason];

export interface Imports {
  env: { memory: WebAssembly.Memory };
  boot: {
    get_devicetree(buf: number, size: number): number;
    get_initramfs(buf: number, size: number): number;
  };
  kernel: {
    breakpoint(): void;
    halt_worker(): void;
    /** Reports that the whole machine ended, rather than only this worker. */
    terminate_machine(reason: MachineTerminationReason): void;
    boot_console_write(msg: number, len: number): void;
    boot_console_close(): void;
    return_address(_level: number): number;
    /** Unix time in nanoseconds, monotonically advancing during this session. */
    get_now_nsec(): bigint;
    get_stacktrace(buf: number, size: number): void;
    spawn_worker(
      fn: number,
      arg: number,
      comm: number,
      comm_len: number,
      user_memory: number,
    ): number;
    run_on_main(fn: number, arg: number): void;
  };
  user: {
    compile_begin(size: number): number;
    compile_write(buf: number, offset: number, size: number): number;
    compile_end(maximum_memory_pages: number): number;
    compile_abort(): void;
    instantiate(fresh_memory: number): void;
    call(): void;
    switch_entry(fn: number, arg: number): void;
    call_signal_handler(fn: number, sig: number): void;
    call_siginfo_handler(
      trampoline: number,
      fn: number,
      sig: number,
      code: number,
      pid: number,
      uid: number,
      value: number,
      timerid: number,
      overrun: number,
    ): void;
    read(to: number, from: number, n: number): number;
    write(to: number, from: number, n: number): number;
    write_zeroes(to: number, n: number): number;
    futex_atomic_op(oldval: number, uaddr: number, op: number, oparg: number): number;
    futex_atomic_cmpxchg(
      oldval: number,
      uaddr: number,
      expected: number,
      replacement: number,
    ): number;
  };
  virtio: {
    set_features(dev: number, features: bigint): void;

    setup(dev: number, config_irq: number, config_addr: number, config_len: number): void;
    reset(dev: number): void;

    enable_vring(dev: number, vq: number, size: number, desc_addr: number, irq: number): void;
    disable_vring(dev: number, vq: number): void;

    notify(dev: number, vq: number): void;
  };
}

/**
 * LinuxOnTab: a value to throw that unwinds through user wasm frames without
 * being caught by them. Halts unwind through the user module (a thread that
 * exits inside a syscall, a process replaced by exec), and wasm exception
 * handling lets C++ `catch (...)`, cleanup pads and noexcept terminate pads
 * catch any foreign JS value — a Symbol included: LibreOffice threads killed
 * by exit_group caught the halt, ran on as dead tasks into std::terminate and
 * re-entered the kernel (task_work_run then called the NULL work_exited
 * sentinel). The error object a real trap produces stays uncatchable by wasm
 * when JS rethrows it (V8), so the halt values are trap errors; where that
 * isn't so it degrades to an ordinary throwable, as the Symbol was.
 */
export function uncatchable_halt(label: string): unknown {
  // (module (func (export "trap") unreachable))
  const trap_module = with_memory(() => new Uint8Array([
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60, 0x00, 0x00, 0x03, 0x02, 0x01,
    0x00, 0x07, 0x08, 0x01, 0x04, 0x74, 0x72, 0x61, 0x70, 0x00, 0x00, 0x0a, 0x05, 0x01, 0x03, 0x00, 0x00, 0x0b,
  ]));
  try {
    const trap = new WebAssembly.Instance(new WebAssembly.Module(trap_module)).exports.trap as () => void;
    trap();
  } catch (error) {
    if (error instanceof Error) error.message = label;
    return error;
  }
  return Symbol(label);
}

export const HALT_KERNEL = uncatchable_halt("halt kernel");

// Set once this worker's kernel thread has halted: the user syscall entry
// rethrows HALT_KERNEL instead of re-entering the kernel as a dead task.
let worker_halted = false;
export function is_worker_halted(): boolean {
  return worker_halted;
}

export function kernel_imports({
  is_worker,
  memory,
  spawn_worker,
  boot_console_write,
  boot_console_close,
  terminate_machine,
  run_on_main,
  get_user_context,
  worker_exit,
}: {
  is_worker: boolean;
  memory: WebAssembly.Memory;
  spawn_worker: (
    fn: number,
    arg: number,
    name: string,
    user: UserContext | null,
    copy_user_memory: boolean,
  ) => number;
  boot_console_write: (message: ArrayBuffer) => void;
  boot_console_close: () => void;
  terminate_machine: (reason: MachineTerminationReason) => void;
  run_on_main: (fn: number, arg: number) => void;
  get_user_context: () => UserContext | null;
  /** Reports that this worker's kernel thread halted and the worker is closing. */
  worker_exit: () => void;
}): Imports["kernel"] {
  return {
    breakpoint: () => {
      debugger;
    },
    halt_worker: () => {
      if (!is_worker) throw new Error("Halt called in main thread");
      // Messages posted after platform.quit() are not guaranteed to arrive.
      worker_halted = true;
      worker_exit();
      // Safari often keeps what a worker still held if it closes from within its
      // last call. There start_later() closes it, from an empty stack.
      if (!is_ios) platform.quit();
      throw HALT_KERNEL;
    },
    terminate_machine: (reason) => {
      if (!is_worker) {
        throw new Error("Machine termination called in main thread");
      }
      worker_halted = true;
      terminate_machine(reason);
      throw HALT_KERNEL;
    },

    boot_console_write: (msg, len) => {
      const address = msg >>> 0;
      const length = len >>> 0;
      boot_console_write(new Uint8Array(memory.buffer, address, length).slice().buffer);
    },
    boot_console_close,

    return_address: (_level) => {
      return 0;
    },

    get_now_nsec: () => {
      /*
        The more straightforward way to do this is
        `BigInt(Math.round(performance.now() * 1_000_000))`.
        Below is semantically identical but has less floating point
        inaccuracy.
        `performance.now()` has 5μs precision in the browser.
        In server runtimes it has full nanosecond precision, but this code
        rounds to the same 5μs precision.
      */
      return BigInt(Math.round((performance.now() + performance.timeOrigin) * 200)) * 5000n;
    },

    get_stacktrace: (buf, size) => {
      const address = buf >>> 0;
      const capacity = size >>> 0;
      // 5 lines: strip Error, strip 4 common lines of stack
      const trace = new TextEncoder().encode(new Error().stack?.split("\n").slice(5).join("\n"));
      if (trace.byteLength > capacity && capacity >= 3) {
        /// 46 = "."
        trace[capacity - 1] = 46;
        trace[capacity - 2] = 46;
        trace[capacity - 3] = 46;
      }
      new Uint8Array(memory.buffer).set(trace.subarray(0, capacity), address);
    },

    spawn_worker: (fn, arg, comm, comm_len, user_memory) => {
      const comm_address = comm >>> 0;
      const comm_length = comm_len >>> 0;
      const name = new TextDecoder().decode(
        new Uint8Array(memory.buffer, comm_address, comm_length).slice(), // copy to transfer to non-shared backing
      );
      let user: UserContext | null = null;
      let copy_user_memory = false;
      if (user_memory !== WASM_USER_MEMORY_NONE) {
        const context = get_user_context();
        if (!context) return -22; // invalid argument

        switch (user_memory) {
          case WASM_USER_MEMORY_SHARE:
            user = context;
            break;
          case WASM_USER_MEMORY_COPY:
            user = context;
            copy_user_memory = true;
            break;
          default:
            return -22; // invalid argument
        }
      }
      return spawn_worker(fn, arg, name, user, copy_user_memory);
    },

    run_on_main,
  };
}
