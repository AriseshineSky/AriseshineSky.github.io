---
title: "Ruby 里怎么测时间：分辨率、精度，以及最小可测区间"
date: 2026-12-08 20:00:00 +0800
categories: [ruby, performance]
tags: [ruby, performance, benchmark, clock-gettime, measurement, profiling]
description: >-
  clock_getres 说 1 ns，你能信的下限却是 1.3 µs；Time.now.to_f 的 ULP 有 238 ns，根本存不下纳秒。
  这篇用本机实测把"分辨率 / 准确度 / 重复性 / 测量开销"分开，给出 Ruby 的批量测量模板、
  噪声源清单和五个必踩的坑。
---

"这段代码跑了 30.5 微秒，重跑一遍变 47 微秒" —— 出现这种情况，90% 不是代码变了，而是**测量方法**错了。
计时这件事有四个独立的概念，混在一起就会得出无法复现的结论。

## TL;DR

- `Process.clock_getres` 报 **1 ns**，但本机实测相邻两次调用的最小间隔是 **111 ns**，单次计时调用成本约 **133 ns**——**小于 1 µs 的区间不要单次测**。
- `Time.now.to_f` 和 `CLOCK_REALTIME` 是"秒的 Float"，此刻 ULP ≈ **238 ns**；要精度就用 `Process.clock_gettime(..., :nanosecond)` 拿 **Integer**。
- 同一段代码重复 200 次，CV **8.2%**、`max` 是 `median` 的近 2 倍 → **报中位数与分布，别报单次值**。
- 测耗时用 **`CLOCK_MONOTONIC`**；`CLOCK_REALTIME` 会被 NTP 回拨，`Time.now` 只适合记"什么时候发生"。
- 小区间唯一的可靠测法是**批量放大**：预热 → 重复 → 取中位数 → 除以批量。

## 一、四个必须分开的概念

| 概念 | 含义 | 怎么得到 |
| --- | --- | --- |
| **分辨率（resolution）** | 时钟最小可表示的差值 | `Process.clock_getres(clk, :nanosecond)` |
| **准确度（accuracy）** | 与"真实时间"的偏差 | NTP 状态；对时长测量不重要 |
| **重复性（precision）** | 同一操作反复测有多散 | 多次采样的 CV、min/median/p90 |
| **测量开销（overhead）** | 测时间本身花的时间 | 空转里只调计时器 |

只有第一个能由系统 API 直接回答，后三个都取决于**你的机器状态**，所以必须实测。

## 二、本机实测（Ruby 3.3.8 / Linux 6.18 / i7-10700）

```text
clock_getres(CLOCK_MONOTONIC)       = 1 ns          ← 内核标称值
相邻两次调用的最小正间隔            = 111 ns        ← 实际粒度
单次 clock_gettime 往返开销         ≈ 133 ns        ← Ruby 层调用成本
CLOCK_REALTIME 当 Float 的 ULP      ≈ 238 ns        ← 表示精度损失
CLOCK_MONOTONIC 当 Float 的 ULP     ≈ 0.058 ns      ← 因为它的值小（开机以来）
Time.now.to_f 的 ULP                ≈ 238 ns
Benchmark.measure { } 自身开销      = 3.7 µs
1000 次 i*2 × 200 轮：median 29.56 µs，min 29.36 µs，max 56.63 µs，CV 8.2%
```

复现脚本：

```ruby
N = 1_000_000
t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond)
prev = t0; min_gap = 10**9
N.times do
  now = Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond)
  g = now - prev
  min_gap = g if g > 0 && g < min_gap
  prev = now
end
total = Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond) - t0
puts "单次开销 ≈ #{(total.to_f / N).round(1)} ns，最小间隔 = #{min_gap} ns"

re = Process.clock_gettime(Process::CLOCK_REALTIME)
puts "REALTIME 作为 Float 的 ULP ≈ #{((re.next_float - re).abs * 1e9).round} ns"
```

三条能直接改变写法的结论：

1. **标称分辨率 ≠ 可用精度**。`1 ns` 是内核的说法，你的下限是"单次调用成本 ×10"——这台机器上约 **1.3 µs**。
2. **Float 存不下纳秒**。墙钟的秒数在 1.7e9 量级，Float64 的 mantissa 只够到 ~238 ns；`Time.now - t0` 的小数位是噪声。
3. **抖动比精度更影响结论**。CV 8.2%、max 近 2× median：单次测量没有统计意义。

## 三、该用哪个时钟

| 用途 | 用 | 理由 |
| --- | --- | --- |
| 测耗时（默认） | `Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond)` | 单调、不受 NTP 回拨；返回 Integer |
| 极细粒度、怕频率校正 | `CLOCK_MONOTONIC_RAW` | 不受 NTP 频率调整，代价是与 MONOTONIC 漂移 |
| 记录"什么时候发生" | `Time.now` / `CLOCK_REALTIME` | 墙钟语义；不要用它算差值 |
| CPU 时间（排除等待） | `Process.times` / `Benchmark.measure` 的 `utime+stime` | 区分"算得久"与"等得久" |
| GC 花了多少 | `GC.stat(:time)`、`GC::Profiler` | 把 GC 从总时间里拆出来 |

`utime` 与墙钟的差别很直观（本机实测）：

```text
sleep 0.2      → real=0.200  utime=0.000   # 纯等待
CPU 忙等       → real=0.179  utime=0.178   # 真在算
```

## 四、操作规程：批量法

```ruby
def bench(label, warmup: 100, repeats: 30, batch: 1_000)
  work = -> { batch.times { |i| i * 2 } }        # ← 换成被测代码
  warmup.times(&work)                             # 预热：分支预测、常量缓存、任何惰性加载
  samples = repeats.times.map do
    t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond)
    work.call
    Process.clock_gettime(Process::CLOCK_MONOTONIC, :nanosecond) - t0
  end.sort
  mid = samples[samples.size / 2].fdiv(batch)
  printf("%-20s median=%8.1f ns/op  min=%8.1f  p90=%8.1f\n",
         label, mid, samples[0].fdiv(batch), samples[(samples.size * 9) / 10].fdiv(batch))
end

bench("i*2")
```

四个动作缺一不可：**预热**（消除首次执行成本）、**重复**（得到分布）、**取中位数**（抗离群值）、**除以批量**（把区间放大到可测范围）。

### 噪声源清单

| 噪声源 | 处理 |
| --- | --- |
| GC | 微基准里 `GC.disable` + 事先 `GC.start`；或记录 `GC.stat(:minor_gc_count)` 的变化 |
| CPU 降频 / 睿频 | `lscpu` 里 "CPU MHz" 会浮动（本机曾看到 38%）；测前固定频率或至少记录 |
| 容器 CPU 配额 | 看 cgroup 的 `cpu.max`、`cpu.stat` 的 throttling 计数 |
| 首次执行的惰性加载 | 预热次数写进函数参数，不要"跑一次就下结论" |
| 计时器自身开销 | 区间 < 1 µs 时按"总时间 / N"算，别逐次相减 |

## 五、五个必踩的坑

1. **用 `Time.now - t0` 测微秒级耗时**：Float 的 ULP 就有 238 ns，结果是"有小数位，但都是噪声"。
2. **只测一次**：本机 min 与 max 差近 2 倍，单次值不可复现。
3. **把 GC 混进实现成本**：先在 `GC.disable` 下测纯逻辑，再单独测"含 GC"的版本；两个数字都有用，别混在一起。
4. **多线程下用墙钟当 CPU 时间**：GVL 与 IO 让墙钟变长、CPU 时间不变；判断"是不是 CPU 瓶颈"要看 `utime`。
5. **`Benchmark.bm` 套微秒级代码**：它自身开销 3.7 µs，比你测的东西还大。

## 六、心算表（先用数量级决定测法）

| 你的操作 | 大致耗时 | 该怎么测 |
| --- | --- | --- |
| 一次简单表达式（`i * 2`） | ~30 ns | 批量 ≥1000 次 |
| 一次方法调用 + 少量运算 | ~0.1–0.5 µs | 批量 ≥10000 次 |
| 一次 `Hash` 查找 / 小数组遍历 | ~0.1–1 µs | 批量 |
| 一次 JSON 解析（小对象） | ~10 µs | 单次就够（>>1.3 µs 阈值） |
| 一次数据库查询（本地） | ~0.1–10 ms | 单次 + 分布（关注 p99） |

判据：**目标耗时 ≥ 100 × 测量下限（约 1.3 µs）时，单次测量才有意义**；否则一律批量。

## 七、再往上：三个现成工具

| 工具 | 用途 | 注意 |
| --- | --- | --- |
| `benchmark-ips`（gem） | 直接给 iterations/second，自带预热与统计 | 适合比较两个实现的相对快慢 |
| `GC::Profiler` | 逐次 GC 的耗时表（本机 81 次 GC 的逐行数据） | 定位"时间花在 GC 还是逻辑" |
| `GC.stat(:time)` | 累计 GC 时间 | 只能给总量，要看分布得用 Profiler |

## 自测

1. 为什么 `clock_getres` 报 1 ns，而你能信的下限是 1.3 µs？两个数字分别测量了什么？
2. 把 `bench` 里的"中位数"换成"平均值"，遇到 `max` 离群值时会得到什么结论？为什么它可能是错的？
3. 你的接口 P99 从 200 ms 涨到 3 s，但 `utime` 几乎没变——先怀疑什么？

## 相关

- [CRuby GC 源码研究](/learning/ruby-gc/) —— `GC.stat(:time)` / `GC::Profiler` 到底统计了什么
- [Ruby / Rails 线程安全 · 高级课堂](/learning/ruby-thread-safety/) —— 多线程下墙钟与 CPU 时间为什么会对不上
- [CRuby 源码笔记](/learning/cruby/) —— `clock_gettime` 在 VM 里的调用路径（`rb_hrtime` 系列）
