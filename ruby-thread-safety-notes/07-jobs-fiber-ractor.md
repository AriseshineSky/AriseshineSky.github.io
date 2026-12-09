# 07 · 后台任务、Fiber 与 Ractor：什么时候不该用线程

> 系列导航：[Ruby/Rails 线程安全·高级课堂](./README.md)；上一章：[06 缓存与记忆化](./06-cache-memoization.md)。

线程是最容易被滥用的并发工具。这一章把"四种并发载体"摆在一起，给出选择表，再讲 `Thread.new` 的
正确姿势与它最容易泄漏的东西。

## 1. 四种载体

| 载体 | 并行 | 共享内存 | 适合 | 不适合 |
| --- | --- | --- | --- | --- |
| **Puma 线程**（请求线程） | IO 可重叠 | 全进程 | 处理请求 | 长任务（会占满线程池） |
| **后台作业**（Sidekiq / Solid Queue） | 独立进程 | 不共享（各自进程） | 重活、可重试、需要持久化 | 毫秒级的小任务（入队开销） |
| **Fiber + 调度器**（async / falcon） | 单线程内协作 | 同线程 | 高并发 IO | CPU 密集、阻塞 C 调用 |
| **Ractor**（3.x 实验） | 真并行 | 只能传 shareable/move | CPU 密集、隔离计算 | 依赖大量共享状态的老代码 |

选择顺序（培训要求背下来）：**能不并发就不并发 → 能进程就不线程 → 能队列就不共享内存**。

这条"能进程就不线程"不是口号，有实测：**纯 CPU 4 线程的总耗时是单线程的 4 倍**（0.66 s → 2.73 s，
总吞吐不变，另有约 3% 的交接开销）——因为 GVL 让 CPU 密集的 Ruby 代码没有并行。所以：

| 负载 | 用 | 实测依据 |
| --- | --- | --- |
| HTTP / DB 等 IO | 多线程（Puma threads） | 阻塞会放锁，2 线程几乎不产生切换 |
| CPU 密集 | **多进程**（Puma workers / 独立作业进程） | 线程拿不到并行，只有交接 |
| 超长 C 调用（大 `sort!`、压缩） | 丢进作业进程 | 持锁期间同进程其他线程推进 0 次 |

细节与数据见[第 1 章 §2](./01-gvl-mental-model.md)。

## 2. `Thread.new` 的五个必须

```ruby
threads = []
threads << Thread.new do
  Rails.application.executor.wrap do                      # 1. 进入 Rails 边界
    ActiveRecord::Base.connection_pool.with_connection do # 2. 自己借连接
      perform_work
    end
  end
end
threads.each(&:join)                                      # 3. 必须 join
```

4. **处理异常**：默认线程里的异常会被吞掉（除非 `Thread.report_on_exception = true` / `thread.value` 重新抛出）；
5. **参与停机**：注册 `at_exit` 或在 `TERM` 时停止，否则进程退出会打断任务。

```ruby
Thread.report_on_exception = true     # 让异常显式打印，而不是静默死掉
begin
  thread.value                        # 会重新抛出线程里的异常
rescue => e
  Rails.logger.error("worker failed: #{e.class}: #{e.message}")
end
```

## 3. 请求线程里不要做长任务

Puma 的线程数（默认 5）就是**并发请求上限**。在请求里 `sleep 10` 或跑重计算，等于把吞吐
直接砍到 1/N。判据：

| 任务 | 放哪 |
| --- | --- |
| < 50 ms、纯计算 | 请求内 |
| 外部 API / 邮件 / 图片处理 | 后台作业 |
| 需要重试/幂等 | 后台作业（队列天然支持） |
| 需要并发抓 100 个页面 | 后台作业 + 内部队列/线程池（受控并发） |

## 4. Fiber：并发不等于并行

```ruby
require "async"        # 需要 gem "async"
Async do |task|
  task.async { fetch(url_a) }   # 协作式调度：遇到 IO 让出
  task.async { fetch(url_b) }
end
```

两点必须清楚：

- **Fiber 只解决"等待 IO 时让出"**，CPU 密集或阻塞的 C 调用仍然占住线程；
- **`CurrentAttributes` 的隔离级别要改成 `:fiber`**（第 5 章），否则同线程的多个 Fiber 共享同一份 `Current`。

## 5. Ractor：真并行，但要求"不共享"

```ruby
r = Ractor.new(10_000) { |n| (1..n).sum }     # 计算在独立 Ractor
r.take                                         # => 50005000
```

三条硬约束：

1. 参数与返回值必须是 **shareable**（深冻结）或 **move** 的：`Ractor.shareable?({a: 1}.freeze) # => true`；
2. 不能直接访问外部的可变对象（`Ractor::IsolationError`）；
3. 生态兼容性有限（很多 gem 依赖全局状态）。

所以它的定位是**"把纯计算切出去"**，不是"给现有代码加并行"。

## 6. 实验

```bash
# 1) 观察请求线程被长任务占满：起 Puma（threads 1..1），两个请求一个 sleep 3 → 第二个必然排队
# 2) 用 Thread.report_on_exception = false/true 对比：线程里抛异常是否可见
# 3) 用 Ractor.shareable? 检查你程序里的"配置对象"是否真的不可变
```

## 7. 自测

1. 为什么"在请求线程里发邮件"是并发问题，而不只是性能问题？
2. `Thread.new` 里没 `join` 也没 `report_on_exception`，任务失败时你会看到什么？
3. Ractor 与线程的根本差别是什么？为什么它不能直接用来加速现有 Rails 代码？
