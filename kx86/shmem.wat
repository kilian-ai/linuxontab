;; kx86's window on env.lot_shm, the one wasm memory all processes share
;; (shell/linux-dist-7.1/src/kernel/wasm.ts, allocate_shm). C code cannot name a
;; second memory, so shm.c calls these. Exports in the order of enum F_* there.
;; ld, st and cas need natural alignment; n is 1, 2, 4 or 8.
(module
  (import "env" "memory" (memory $u 1 65536 shared))
  (import "env" "lot_shm" (memory $s 0 8192 shared))
  (func (export "a") (param $a i32) (param $n i32) (result i64)
    (if (i32.eq (local.get $n) (i32.const 8)) (then (return (i64.atomic.load $s (local.get $a)))))
    (if (i32.eq (local.get $n) (i32.const 4)) (then (return (i64.atomic.load32_u $s (local.get $a)))))
    (if (i32.eq (local.get $n) (i32.const 1)) (then (return (i64.atomic.load8_u $s (local.get $a)))))
    (i64.atomic.load16_u $s (local.get $a)))
  (func (export "b") (param $a i32) (param $v i64) (param $n i32)
    (if (i32.eq (local.get $n) (i32.const 8)) (then (i64.atomic.store $s (local.get $a) (local.get $v)) (return)))
    (if (i32.eq (local.get $n) (i32.const 4)) (then (i64.atomic.store32 $s (local.get $a) (local.get $v)) (return)))
    (if (i32.eq (local.get $n) (i32.const 1)) (then (i64.atomic.store8 $s (local.get $a) (local.get $v)) (return)))
    (i64.atomic.store16 $s (local.get $a) (local.get $v)))
  (func (export "c") (param $a i32) (param $o i64) (param $v i64) (param $n i32) (result i64)
    (if (i32.eq (local.get $n) (i32.const 8)) (then (return (i64.atomic.rmw.cmpxchg $s (local.get $a) (local.get $o) (local.get $v)))))
    (if (i32.eq (local.get $n) (i32.const 4)) (then (return (i64.atomic.rmw32.cmpxchg_u $s (local.get $a) (local.get $o) (local.get $v)))))
    (if (i32.eq (local.get $n) (i32.const 1)) (then (return (i64.atomic.rmw8.cmpxchg_u $s (local.get $a) (local.get $o) (local.get $v)))))
    (i64.atomic.rmw16.cmpxchg_u $s (local.get $a) (local.get $o) (local.get $v)))
  ;; private -> shared, shared -> private
  (func (export "d") (param $a i32) (param $p i32) (param $n i32)
    (atomic.fence) (memory.copy $s $u (local.get $a) (local.get $p) (local.get $n)) (atomic.fence))
  (func (export "e") (param $p i32) (param $a i32) (param $n i32)
    (atomic.fence) (memory.copy $u $s (local.get $p) (local.get $a) (local.get $n)) (atomic.fence))
  (func (export "f") (param $a i32) (param $n i32) (memory.fill $s (local.get $a) (i32.const 0) (local.get $n)))
  (func (export "g") (result i32) (memory.size $s)))
