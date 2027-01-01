#!/bin/sh
# Build kx86 for the LinuxOnTab guest: sh kx86/build.sh [outdir]  -> outdir/kx86
# Same toolchain as spikes/x86-chromium/build.sh.
set -eu
HERE="$(cd "$(dirname "$0")" && pwd)"; REPO="$(cd "$HERE/.." && pwd)"; OUT="${1:-/tmp/lot-build/kx86}"; mkdir -p "$OUT/o"
CLANG="${LOT_CLANG:-$(ls -d /nix/store/*-clang-19*/bin/clang 2>/dev/null | grep -v wrapper | sort | head -1)}"
LLD="$(ls -d /nix/store/*/bin/wasm-ld 2>/dev/null | sort | head -1)"; export PATH="$(dirname "$LLD"):$PATH"
SR="$REPO/toolchain/musl-sysroot-fixed"; CC="$CLANG -target wasm32 --sysroot=$SR -O2 -matomics -mbulk-memory -msimd128 -w -I$OUT"
wasm-as --enable-multimemory --enable-threads --enable-bulk-memory "$HERE/shmem.wat" -o "$OUT/shmem.wasm"; { echo "static const unsigned char shmem_wasm[] = {"; od -An -v -tu1 "$OUT/shmem.wasm" | sed "s/\([0-9][0-9]*\)/\1,/g"; echo "};"; } > "$OUT/shmem.h"
for f in decode mem interp sse x87 sys main jit thread shm hi cache ctr agent; do $CC -Wall -Wno-parentheses -Wno-dangling-else -Wno-misleading-indentation -Wno-missing-braces -c "$HERE/$f.c" -o "$OUT/o/$f.o" & P="${P:-} $!"; done
for f in wasm_dlmalloc_mt wasm_ld128; do $CC -c "$REPO/sysroot/$f.c" -o "$OUT/o/$f.o" & P="$P $!"; done
for p in $P; do wait "$p"; done
# Saved translations contain addresses inside kx86, so each build has its own cache files.
rm -f "$OUT/o/id.o"; ID=$(cat "$OUT"/o/*.o "$SR/lib/libc.a" | shasum -a 256 | cut -c1-32); echo "const char kx_build[] = \"$ID\";" > "$OUT/id.c"; $CC -c "$OUT/id.c" -o "$OUT/o/id.o"
$CLANG -target wasm32 --sysroot="$SR" -fuse-ld=lld -nostdlib -static -Wl,--import-memory,--export-memory,--export-table,--growable-table,--table-base=2 \
  -Wl,--export=__heap_base,--export=__data_end,--export=lot_fork_map,--shared-memory,--max-memory=4294967296 -Wl,-z,stack-size=1048576 \
  "$SR/lib/crt1.o" "$OUT"/o/*.o -lc -lm "$SR/lib/clang/19/lib/wasm32-unknown-linux-musl/libclang_rt.builtins.a" -o "$OUT/kx86.wasm"
# No asyncify: fork starts the child from a clone entry (thread.c).
wasm-opt --enable-exception-handling --enable-simd --enable-threads --enable-bulk-memory -O3 "$OUT/kx86.wasm" -o "$OUT/kx86"
chmod +x "$OUT/kx86"; ls -la "$OUT/kx86"
