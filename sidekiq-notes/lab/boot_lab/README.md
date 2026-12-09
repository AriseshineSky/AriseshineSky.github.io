# boot_lab：Sidekiq 进程的内存与启动账

配套文章：[/posts/sidekiq-process-memory/](https://kakeyaconjecture.top/posts/sidekiq-process-memory/)

一个**最小 Rails 应用**（只有 Active Record + 一个 model + 一个 job 类），用来量三件事：

1. 完整 `config/environment.rb` 启动 vs 只 require `active_record` 的「轻启动」差多少；
2. 同一应用跑 4 份：**独立 exec** 与 **fork 共享** 的实际物理内存差多少（`ΣPss`，不是 `ΣRss`）；
3. fork 之后跑一次 GC，COW 共享会崩掉多少；fork 前 `GC.start×4 + GC.compact` 能挽回多少。

## 怎么跑

需要 ruby 3.3.x + rails 8.1.x（本机用 `rails 8.1.3` 跑出文章里的数字）。不需要 bundler：
所有 gem 都在系统 gem 里，脚本用 `require` 直接加载。

```bash
cd sidekiq-notes/lab/boot_lab

# 1) 启动 & 内存：完整 Rails vs 轻启动
RAILS_ENV=production ruby measure.rb full
ruby measure.rb lean

# 2) 4 个独立 exec vs 4 个 fork（同一应用）
RAILS_ENV=production ruby exec_vs_fork.rb

# 3) fork 后 GC 对 COW 的影响
RAILS_ENV=production ruby cow_lab.rb
```

## 读数的三个坑

- **看 `Pss`，不要看 `Rss`**。`ps` 显示的是 `Rss`，fork 出来的 4 个进程会各算一遍共享页，
  于是 `ΣRss` 比真实占用高 4–5 倍；`Pss` 把共享页按份额摊开，才是「实际吃了多少物理内存」。
- **页面在第一次 GC 后才会变私有**。Ruby 的标记位写在堆页里，子进程跑一轮 GC 就会把活对象所在页
  弄脏，`Private_Dirty` 从几 MB 跳到几百 MB。
- **线程很便宜，但 glibc arena 很贵（虚拟地址）**。50 个线程 `VmRSS` 只涨 1 MB，`VmSize` 涨近 1 GB
  ——那是 malloc arena 的预留，`MALLOC_ARENA_MAX=2` 能压下去。

## 数字说明

这个应用是**合成基线**：绝对数字比真实应用小 3–5 倍（官方 wiki 给的典型值：30 MB 裸 Ruby、
300–500 MB 典型 Rails 应用、1–2 GB 也不罕见）。可迁移的是**比例**：轻启动的 2.4× 启动差、
exec 与 fork 的 4.8× 内存差、一次 GC 把 `ΣPss` 抬高 3.3 倍。