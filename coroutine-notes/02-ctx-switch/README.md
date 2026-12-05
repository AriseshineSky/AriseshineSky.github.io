# 02 · C 协程的三条上下文切换路线

对应博文：[C 协程的三条上下文切换路线：ucontext / setjmp·longjmp / 汇编](/posts/c-context-switch/)。

本目录是一个**可用**的最小有栈协程原语（`co.h` / `co.c`）加四组对照实验。所有数字都在下面这台机器上测得：

```
Intel i7-10700 (16 线程, 2.9 GHz) / Linux 6.18.49 / glibc 2.44 / gcc 16.2.1 -O2
```

## 文件

| 文件 | 作用 |
| --- | --- |
| `co.h` / `co.c` | 原语本体：`co_ctx_switch`（汇编）、`co_create`（mmap + 守卫页）、`co_resume` / `co_yield`、栈水位 |
| `bench_switch.c` | 两个协程来回切 200 万次，报 ns/switch（可传栈大小：`./bench_switch 8`） |
| `bench_create.c` | 10 万个协程的创建 / 销毁成本与 RSS |
| `bench_many.c` | 10 万协程轮转：首次 resume、稳态 resume（工作集效应） |
| `demo_depth.c` | 在深调用链里 yield，量栈水位随深度增长 |
| `demo_guard.c` | 无限递归撞守卫页 → SIGSEGV 落在 `[lo, hi)`，进程存活 |
| `fpu_demo.c` | 存 / 不存 MXCSR 的差别（舍入模式泄漏）+ 两种切换的成本 |
| `ctx_ucontext.c` | 路线 A：`swapcontext` 版本 |
| `ctx_setjmp.c` + `ctx_setjmp_entry.S` | 路线 B：`setjmp`/`longjmp` 版本（含 FORTIFY 复现） |
| `inspect_jmpbuf.c` | 解剖 glibc 2.44 的 `jmp_buf`：8 个槽、混淆规则、`__pointer_chk_guard` |

## 编译与运行

```bash
bash run.sh            # 全部编译 + 跑一遍
bash run.sh build      # 只编译
```

单独编：

```bash
gcc -O2 -o bench_switch bench_switch.c co.c && ./bench_switch 64
gcc -O2 -o bench_create bench_create.c co.c && ./bench_create
gcc -O2 -o bench_many   bench_many.c   co.c && ./bench_many
gcc -O2 -o demo_depth   demo_depth.c   co.c && ./demo_depth
gcc -O2 -o demo_guard   demo_guard.c   co.c && ./demo_guard
gcc -O2 -o fpu_demo     fpu_demo.c -lm      && ./fpu_demo
gcc -O2 -o ctx_ucontext ctx_ucontext.c      && ./ctx_ucontext
gcc -O2 -o ctx_setjmp   ctx_setjmp.c ctx_setjmp_entry.S && ./ctx_setjmp
gcc -O2 -D_FORTIFY_SOURCE=2 -o ctx_setjmp_chk ctx_setjmp.c ctx_setjmp_entry.S && ./ctx_setjmp_chk
gcc -O1 -o inspect_jmpbuf inspect_jmpbuf.c -ldl && ./inspect_jmpbuf
```

## 实测结果

切换成本（每方向）：

| 方案 | ns/switch | 能否换栈 | 说明 |
| --- | --- | --- | --- |
| 同栈"空切换"（只 push/pop/ret） | 2.30 | 否 | 指令成本下限 |
| 汇编 `co_ctx_switch`（裸） | 7.05 | 是 | 6 个 callee-saved + `rsp` |
| `setjmp` / `longjmp` | 7.48 | 是（未定义） | FORTIFY 下 abort |
| 汇编 + `co.c` 包装（resume/yield） | 9.4 | 是 | TLS、caller、state 的开销 |
| 同上，但 10 万协程轮转 | 15.2 | 是 | 工作集变大 → TLB / cache 代价 |
| `swapcontext` | 157 | 是 | 每次一次 `rt_sigprocmask` |

其它：

| 项目 | 数值 |
| --- | --- |
| `co_create`（8 KiB 栈） | 2869 ns |
| `co_destroy` | 1629 ns |
| 10 万协程 RSS（8 KiB 栈） | 4.12 KiB/协程（共 402 MiB） |
| 栈水位 | ~136 B/层（`volatile char pad[128]` 的帧） |
| 8 KiB 栈可用深度 | ~55 层 |
| 存 MXCSR 的额外成本 | 测量噪声内（8.29 vs 7.97 ns） |

## 踩过的坑

1. **新栈布局**：`co_ctx_switch` 先 push 6 个寄存器再 `ret`，所以新栈顶部必须是"6 个寄存器槽 + 返回地址"，少摆 48 字节就会 `ret` 到 0（`rip = 0x0`）。
2. **对齐**：SysV ABI 要求函数入口 `rsp ≡ 8 (mod 16)`，返回地址要放在 16 字节对齐位再往下 8 字节处。
3. **跳板传参**：`co_create` 把 `co*` 预先放进 `r12` 槽，跳板 `mov %r12, %rdi` 之后才进 C 代码。
4. **MXCSR 不保存**：协程改了舍入模式会泄漏给调用者（`setjmp`/`longjmp` 同样不保存，`swapcontext` 保存）。
5. **守卫页只能兜住、不能恢复**：命中后协程状态停在 `CO_RUNNING`，正确做法是杀掉整个进程或标记该协程不可用——不要试图 `siglongjmp` 回主循环继续用这个协程栈。
6. **FORTIFY 的 `__longjmp_chk`**：`main → 协程` 方向的 `longjmp` 会因为目标 `sp` 不在线程栈上而直接 abort；`协程 → main` 方向反而放行。