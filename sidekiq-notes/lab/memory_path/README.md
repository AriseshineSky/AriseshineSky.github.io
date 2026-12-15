# memory_path：一个 job 的申请/释放账

配套文章：[/posts/sidekiq-memory-allocation-free-path/](https://kakeyaconjecture.top/posts/sidekiq-memory-allocation-free-path/)

不启动 Rails，只模拟 Sidekiq server 拿到 job JSON 后的动作，观察内存跨过五层时的数字：

1. 场景 1：`JSON.parse` → `klass.new` → `perform`（2000 个小 Hash/字符串 + 100 个 2 KiB
   字符串 + 一个 40 MiB 大字符串）→ 丢引用 → GC。40 MiB 超过 glibc 32 MiB 的 max mmap
   threshold，保证走 `mmap`，用来对比"大块 free 立刻 `munmap`"和"小块留在 arena"。
2. 场景 2：80 万短命对象，观察 Ruby 堆页从 520 页回到 ~90 页，以及空闲 slot 比例不到
   阈值时为什么页不会归还。

```bash
ruby sidekiq-notes/lab/memory_path/job_memory_lab.rb
```

环境：Linux 6.18 / glibc 2.44 / Ruby 3.3.8 / 16 核。绝对数字会随 Ruby 启动加载的 gem 数
漂移，文章里只比较同一台机器上的前后差值。
