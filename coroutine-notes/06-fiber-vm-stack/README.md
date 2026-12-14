# 06 · Ruby Fiber 与 VM 栈

对应博文：[Ruby Fiber 的 C 层解剖：cont.c 里的栈、状态机与线程边界](/posts/ruby-fiber-c-internals/)。

本目录是**纯 Ruby** 的对照实验：把 `cont.c` 里的结构体与切换路径，换成可测的数字——
创建成本、内存账本、两座栈各自的边界、以及 Fiber 与 Thread 在调度权上的差别。

对应源码版本：**CRuby master，`ruby 4.1.0dev`，commit `e83592ba14`**（文中所有 `file:line` 以该版本为准）。

## 文件

| 文件 | 作用 |
| --- | --- |
| `bench_switch.rb` | `Fiber#resume/yield`、`Fiber#transfer`、两个 Thread 用 Queue 对打，各报 ns/switch |
| `bench_create.rb` | `Fiber.new`（未 resume）／跑完就结束／`Thread.new + join` 的每个成本 |
| `bench_memory.rb` | 10 万 Fiber、2 千 Thread 的 VmSize 与 RSS（读 `/proc/self/statm`） |
| `bench_stack.rb` | 递归深度：纯 Ruby 递归（吃 VM 栈）vs 穿过 C 函数（吃机器栈），在 root fiber／Fiber／Thread 里各测一遍 |
| `bench_preempt.rb` | 不让出的 fiber 会卡住整个线程；不让出的 thread 不会；GVL 下 2 线程 ratio≈1，2 Ractor ratio≈0.5；跨线程 resume 报 `FiberError` |

## 运行

```bash
bash run.sh                              # 用 PATH 里的 ruby
RUBY=/home/sky/src/ruby/ruby bash run.sh # 用与文中一致的 4.1.0dev
```

只依赖标准库，不装 gem。

## 实测（i7-10700 / Linux 6.18 / ruby 4.1.0dev e83592ba14）

| 指标 | 数值 |
| --- | --- |
| `Fiber#resume` / `Fiber.yield` 一次切换 | 92–106 ns |
| `Fiber#transfer` 一次切换 | 43–61 ns |
| 两个 Thread 经 Queue 交接一次 | 3.0–3.2 µs |
| `Fiber.new`（未 resume） | 0.46 µs / 0.9 KiB |
| `Fiber.new + resume + 结束` | 1.37 µs |
| `Thread.new + join` | 28.4 µs / 2.5 MiB 虚拟、20 KiB RSS |
| 10 万个 resume 后停住的 Fiber | 63.5 GiB 虚拟（≈644 KiB/个）、12.0 KiB RSS/个 |
| 递归深度：纯 Ruby / 穿 C | root 11910·4094、Fiber 1483·510、Thread 11909·1162 |
| 2 线程 vs 1 线程做同样的 CPU 活 | ratio 1.0–1.1（不并行） |
| 2 Ractor vs 1 线程做同样的 CPU 活 | ratio 0.5–0.6（并行） |
