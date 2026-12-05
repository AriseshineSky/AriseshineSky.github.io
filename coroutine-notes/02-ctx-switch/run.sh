#!/usr/bin/env bash
# 编译（并运行）02-ctx-switch 下的全部实验
set -euo pipefail
cd "$(dirname "$0")"

CC=${CC:-gcc}
CFLAGS=${CFLAGS:--O2 -Wall -Wextra}

build() { echo ">>> $*"; "$@"; }

build $CC $CFLAGS -o bench_switch   bench_switch.c co.c
build $CC $CFLAGS -o bench_create   bench_create.c co.c
build $CC $CFLAGS -o bench_many     bench_many.c co.c
build $CC $CFLAGS -o demo_depth     demo_depth.c co.c
build $CC $CFLAGS -o demo_guard     demo_guard.c co.c
build $CC $CFLAGS -o fpu_demo       fpu_demo.c -lm
build $CC $CFLAGS -o ctx_ucontext   ctx_ucontext.c
build $CC $CFLAGS -o ctx_setjmp     ctx_setjmp.c ctx_setjmp_entry.S
build $CC $CFLAGS -D_FORTIFY_SOURCE=2 -o ctx_setjmp_chk ctx_setjmp.c ctx_setjmp_entry.S
build $CC -O1 -Wall -o inspect_jmpbuf inspect_jmpbuf.c -ldl

[[ ${1:-run} == build ]] && exit 0

echo "===== 切换成本 ====="
./bench_switch 8
./bench_switch 64
./ctx_ucontext
./ctx_setjmp
echo "----- FORTIFY 下（预期 abort）-----"
./ctx_setjmp_chk || echo "aborted: longjmp causes uninitialized stack frame"

echo "===== 创建 / 规模 ====="
./bench_create
./bench_many

echo "===== 深度与守卫页 ====="
./demo_depth
./demo_guard

echo "===== FPU 状态 ====="
./fpu_demo

echo "===== jmp_buf 解剖 ====="
./inspect_jmpbuf