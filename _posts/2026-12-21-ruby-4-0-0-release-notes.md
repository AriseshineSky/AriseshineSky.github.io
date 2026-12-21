---
title: "Ruby 4.0.0 发布说明精读：Ruby Box、ZJIT、Ractor::Port 与兼容性清单"
date: 2026-12-21 11:55:00 -0600
categories: [ruby, notes]
tags: [ruby, ruby-4-0, release-notes, zjit, yjit, ruby-box, ractor, rubygems, bundler]
description: >-
  Ruby 4.0.0（2025-12-25）带来两个新面孔：实验性的 Ruby::Box 与下一代 JIT「ZJIT」，
  同时 Ractor 拿到 Ractor::Port、去掉 yield/take，核心类与标准库也有一批行为变化。
  这篇按机制把发布说明拆开，并单列升级时真正会撞上的兼容性项（默认 gem 变动、Net::HTTP、backtrace 格式）。
---

> 素材：[Ruby 4.0.0 Released](https://www.ruby-lang.org/en/news/2025/12/25/ruby-4-0-0-released/)（naruse，2025-12-25）。
> 完整变更：[Ruby 4.0 NEWS](https://docs.ruby-lang.org/en/4.0/NEWS_md.html)、
> [v3.4.0...v4.0.0 diff](https://github.com/ruby/ruby/compare/v3_4_0...v4.0.0)（3889 files changed，+230769 / -297003）。
> 站内相关：[Ruby::Box 的实现拆解](/posts/ruby-box-namespace/)、[YJIT 的取舍](/posts/remote-ruby-225-yjit-optimization/)、
> [Ruby 4.0.10 安全发布](/posts/ruby-4-0-10-security-releases/)。

Ruby 4.0.0 不是一次「加几个语法糖」的年度更新。它把两条新的执行路径同时推上台面：
**Ruby::Box** 给定义隔离开了一个实验入口，**ZJIT** 则是 YJIT 之后的下一代 JIT；Ractor 的 API 做了一次
不兼容重排（`Ractor::Port` 取代 `yield`/`take`），核心类与标准库也有一批默认行为变化。
下面按发布说明的顺序重新组织：先讲两个头条特性，再讲语言与核心类、标准库与兼容性，最后给一张升级动作表。

## TL;DR

- **Ruby::Box（实验）**：设置 `RUBY_BOX=1` 后可用 `Ruby::Box` 隔离 monkey patch、全局/类变量、类/模块定义以及已加载的 Ruby/原生库；用例包括测试隔离、单进程内的蓝绿部署、依赖升级的响应 diff；作为 `package` 类高层 API 的底层基础。
- **ZJIT（实验）**：新的 method-based JIT，构建时需要 Rust 1.85.0+，用 `--zjit` 或 `RubyVM::ZJIT.enable` 开启；**比解释器快，但还比不上 YJIT**，官方建议先别上生产，目标是在 Ruby 4.1 超过 YJIT 并 production-ready。
- **Ractor**：新增 `Ractor::Port`（`receive` / `send` / `<<` / `close` / `closed?`），移除 `Ractor.yield`、`Ractor#take`、`close_incoming`、`close_outgoing`；新增 `Ractor#join`/`value`、`default_port`、`Ractor.shareable_proc`/`shareable_lambda`；官方计划在明年去掉 experimental 标签。
- **语言**：`*nil` 不再调 `nil.to_a`；行首的逻辑二元运算符（`||`、`&&`、`and`、`or`）会续接上一行。
- **核心类**：`Set` 与 `Pathname` 升为 core class；`Kernel#inspect` 支持 `#instance_variables_to_inspect` 隐藏敏感字段；`Enumerator.produce` 支持 `size:`；`Array#rfind`/`find`、`Binding#implicit_parameters`、`Fiber`/`Thread#raise(cause:)` 等一批更新。
- **兼容性雷区**：RubyGems/Bundler 升到 4.0.3；CGI 不再作为 default gem（只留 `cgi/escape`）；`SortedSet` 不再自动加载；`Net::HTTP` 带 body 的请求不再自动补 `Content-Type: application/x-www-form-urlencoded`；backtrace 隐藏 `internal` 帧，`ArgumentError` 的参数个数错误会带 `Foo#bar` 这样的接收者名。

<details markdown="1">
<summary>English</summary>

Ruby 4.0.0 is not a "few syntax sugar" annual update. It puts two new execution paths side by side: **Ruby::Box** as an experimental entry point for definition isolation, and **ZJIT** as the next-generation JIT after YJIT. Ractor gets an incompatible API reshuffle (`Ractor::Port` replaces `yield`/`take`), and core classes and stdlib carry several default-behavior changes.

- **Ruby::Box (experimental)**: with `RUBY_BOX=1`, `Ruby::Box` isolates monkey patches, global/class variable changes, class/module definitions and loaded Ruby/native libraries. Use cases: test isolation, blue-green deployment inside one Ruby process, diffing responses while evaluating dependency updates; it is also meant as a low-level foundation for a future package API.
- **ZJIT (experimental)**: a method-based JIT that needs Rust 1.85.0+ to build and is enabled with `--zjit` or `RubyVM::ZJIT.enable`. It is faster than the interpreter but **not yet as fast as YJIT**; hold off production use. The goal is for it to beat YJIT and be production-ready in Ruby 4.1.
- **Ractor**: `Ractor::Port` (`receive` / `send` / `<<` / `close` / `closed?`) is added; `Ractor.yield`, `Ractor#take`, `close_incoming` and `close_outgoing` are removed. Added `Ractor#join`/`value`, `default_port`, `Ractor.shareable_proc`/`shareable_lambda`. Official plan: drop the experimental flag next year.
- **Language**: `*nil` no longer calls `nil.to_a`; leading logical binary operators (`||`, `&&`, `and`, `or`) continue the previous line.
- **Core classes**: `Set` and `Pathname` become core classes; `Kernel#inspect` honors `#instance_variables_to_inspect`; `Enumerator.produce` takes `size:`; plus `Array#rfind`/`find`, `Binding#implicit_parameters`, `Fiber`/`Thread#raise(cause:)` and more.
- **Compatibility traps**: RubyGems/Bundler ship as 4.0.3; CGI is no longer a default gem (only `cgi/escape` remains); `SortedSet` is no longer autoloaded; `Net::HTTP` no longer auto-sets `Content-Type: application/x-www-form-urlencoded` for requests with a body; backtraces hide `internal` frames and `ArgumentError` arity errors include the receiver name such as `Foo#bar`.

</details>

## 一、Ruby::Box：给定义加一层隔离

Ruby::Box 是一个**实验特性**，开启方式是环境变量 `RUBY_BOX=1`，对应类 `Ruby::Box`（[Feature #21311](https://bugs.ruby-lang.org/issues/21311)、[Misc #21385](https://bugs.ruby-lang.org/issues/21385)）。
它隔离的不是线程或进程，而是**定义（definitions）**：在某个 box 里加载的代码，其 monkey patch、全局变量/类变量改动、类和模块定义，乃至加载过的 Ruby/原生库，都不会泄漏到别的 box。

发布说明给的典型场景有四个：

- 测试用例放进 box 跑：用例里改了 monkey patch，也不影响其他测试；
- 同一台 app server、同一个 Ruby 进程内并行跑两套 web app，做蓝绿部署；
- 并行跑两个版本的应用，比响应 diff，用来评估依赖升级；
- 作为高层「package」API 的底层基础（该高层 API 还没设计）。

机制层面的拆解（`rb_classext_t` 的 box 维度、写时复制、`def->box` 与 `current_box_on_cfp`、代价）在
[Ruby::Box：进程内的命名空间隔离是怎么实现的](/posts/ruby-box-namespace/) 里已经写透；这里只记两件事：
**它是实验特性**，以及**它是进程启动时打开的开关**（`RUBY_BOX=1`），不是运行时随手 toggle 的东西。官方文档见
[Ruby::Box](https://docs.ruby-lang.org/en/master/Ruby/Box.html) 与 [box.md](https://docs.ruby-lang.org/en/4.0/language/box_md.html)。

<details markdown="1">
<summary>English</summary>

Ruby::Box is experimental, enabled by `RUBY_BOX=1`, with the class `Ruby::Box` ([Feature #21311](https://bugs.ruby-lang.org/issues/21311), [Misc #21385](https://bugs.ruby-lang.org/issues/21385)). What it isolates is not a thread or a process, it is **definitions**: code loaded in a box gets its own monkey patches, global/class variable changes, class and module definitions, and loaded Ruby/native libraries, none leaking to other boxes.

The release lists four expected use cases: running test cases in a box so monkey patches do not affect other tests; running two versions of a web app in parallel inside one Ruby process for blue-green deployment; evaluating dependency updates by diffing responses between two boxes; and serving as the low-level foundation for a future high-level "package" API (not yet designed).

The mechanism — the box dimension in `rb_classext_t`, copy-on-write, `def->box` and `current_box_on_cfp`, and the cost — is covered in [Ruby::Box internals](/posts/ruby-box-namespace/). Just remember: it is **experimental**, and it is enabled **at process start** (`RUBY_BOX=1`), not toggled at runtime. Docs: [Ruby::Box](https://docs.ruby-lang.org/en/master/Ruby/Box.html), [box.md](https://docs.ruby-lang.org/en/4.0/language/box_md.html).

</details>

## 二、ZJIT：下一代 JIT，以及 YJIT 的几处调整

ZJIT 是作为 **YJIT 的下一代**开发的新 JIT，采用更传统的 method-based 编译器路线。发布说明给了两条动机：

1. **抬高性能天花板**：更大的编译单元（compilation unit）与 SSA IR；
2. **鼓励外部贡献**：更传统的 method compiler 更容易让新作者参与。

构建 Ruby 时要带 ZJIT 支持，需要 **Rust 1.85.0 或更新版本**；使用方式与 YJIT 类似：命令行 `--zjit`，或运行时
`RubyVM::ZJIT.enable`。详细背景见官方博客
[Launching ZJIT](https://railsatscale.com/2025-12-24-launch-zjit/) 与
[ZJIT 文档](https://docs.ruby-lang.org/en/master/jit/zjit_md.html)。

现状要说清楚，别把「更快」当成「比 YJIT 快」：

| JIT | 4.0.0 里的状态 | 建议 |
| --- | --- | --- |
| YJIT | 生产可用 | 继续用；关注 `runtime_stats` 与 `enable` 的新选项 |
| ZJIT | 实验：比解释器快，**不如 YJIT** | 可以试用，不建议上生产；目标 Ruby 4.1 超过 YJIT 并 production-ready |
| RJIT | `--rjit` 已移除 | 实现迁到 [ruby/rjit](https://github.com/ruby/rjit) 仓库 |

YJIT 这一侧的改动：

- `RubyVM::YJIT.runtime_stats` 里 **`ratio_in_yjit` 默认构建不再可用**，要用 `configure --enable-yjit=stats` 启用（再配合 `--yjit-stats`）；
- 默认 stats 新增 `invalidate_everything`，TracePoint 把所有代码失效时递增；
- `RubyVM::YJIT.enable` 新增 `mem_size:` 与 `call_threshold:` 选项。

<details markdown="1">
<summary>English</summary>

ZJIT is the next-generation JIT after YJIT and follows a more traditional method-based compiler design. The release gives two motivations: **raising the performance ceiling** (larger compilation units and SSA IR) and **encouraging outside contribution** (a more conventional method compiler). Building Ruby with ZJIT requires **Rust 1.85.0 or newer**; enable it with `--zjit` or `RubyVM::ZJIT.enable`. See [Launching ZJIT](https://railsatscale.com/2025-12-24-launch-zjit/) and the [ZJIT docs](https://docs.ruby-lang.org/en/master/jit/zjit_md.html).

Keep the status straight:

| JIT | State in 4.0.0 | Advice |
| --- | --- | --- |
| YJIT | production-ready | keep using it; note the new `runtime_stats` and `enable` options |
| ZJIT | experimental: faster than the interpreter, **not as fast as YJIT** | experiment, but don't deploy to production; target is Ruby 4.1, faster than YJIT and production-ready |
| RJIT | `--rjit` removed | implementation moved to [ruby/rjit](https://github.com/ruby/rjit) |

YJIT changes: `ratio_in_yjit` in `RubyVM::YJIT.runtime_stats` no longer works in the default build — configure with `--enable-yjit=stats` to get it back with `--yjit-stats`; default stats add `invalidate_everything`, incremented when TracePoint invalidates all code; `RubyVM::YJIT.enable` accepts `mem_size:` and `call_threshold:`.

</details>

## 三、Ractor：`Ractor::Port` 与一次不兼容重排

Ractor 在 3.0 作为实验特性引入，4.0 的一批改动让它更接近摘掉 experimental 标签。API 层面最显眼的是
**`Ractor::Port`**：一个专门收发消息的同步对象（[Feature #21262](https://bugs.ruby-lang.org/issues/21262)）。

```ruby
port1 = Ractor::Port.new
port2 = Ractor::Port.new

Ractor.new port1, port2 do |port1, port2|
  port1 << 1
  port2 << 11
  port1 << 2
  port2 << 12
end

2.times { p port1.receive } # => 1, 2
2.times { p port2.receive } # => 11, 12
```

`Ractor::Port` 提供 `receive`、`send`（或 `<<`）、`close`、`closed?`。随之而来的 API 变化：

- **移除**：`Ractor.yield`、`Ractor#take`、`Ractor#close_incoming`、`Ractor#close_outgoing`；
- **新增**：`Ractor#join`、`Ractor#value`（类似 `Thread#join`/`Thread#value`），底层接口 `Ractor#monitor`/`unmonitor`，以及 `Ractor#default_port`（`Ractor.send`/`Ractor.receive` 走默认 port）；
- `Ractor.select` 现在只接受 Ractors 和 Ports；传入 Ractor 时，在其终止时返回；
- `Ractor.shareable_proc` 与 `Ractor.shareable_lambda` 用来把 `Proc`/lambda 变成可跨 Ractor 共享。

性能与稳定性侧的改动（发布说明里的实现清单）：冻结字符串与 symbol 表改用无锁哈希集合；方法缓存查找在多数情况下避免加锁；类/泛型 ivar 访问避免加锁；对象分配用 per-ractor 计数器、`xmalloc`/`xfree` 用线程局部计数器来减少 CPU cache 争用；`object_id` 多数情况下不加锁。此外修了 Ractor 与 Thread 混用的死锁、Ractor 内 `require`/`autoload`、编码转换、GC 与方法失效竞态、启动 Ractor 后 fork 等问题。
官方博客见 [Ractor::Port: Revamping the Ractor API](https://dev.to/ko1/ractorport-revamping-the-ractor-api-98)，目标是明年（2026）去掉 experimental。

<details markdown="1">
<summary>English</summary>

Ractor was introduced as experimental in 3.0; 4.0 brings a batch of changes that move it closer to losing that label. The headline API addition is **`Ractor::Port`**, a dedicated synchronization object for sending and receiving messages ([Feature #21262](https://bugs.ruby-lang.org/issues/21262)).

```ruby
port1 = Ractor::Port.new
port2 = Ractor::Port.new

Ractor.new port1, port2 do |port1, port2|
  port1 << 1
  port2 << 11
  port1 << 2
  port2 << 12
end

2.times { p port1.receive } # => 1, 2
2.times { p port2.receive } # => 11, 12
```

`Ractor::Port` provides `receive`, `send` (or `<<`), `close` and `closed?`. API changes that follow:

- **Removed**: `Ractor.yield`, `Ractor#take`, `Ractor#close_incoming`, `Ractor#close_outgoing`.
- **Added**: `Ractor#join`, `Ractor#value` (like `Thread#join`/`Thread#value`), low-level `Ractor#monitor`/`unmonitor`, and `Ractor#default_port` (used by `Ractor.send`/`Ractor.receive`).
- `Ractor.select` now accepts only Ractors and Ports; given Ractors, it returns when one terminates.
- `Ractor.shareable_proc` and `Ractor.shareable_lambda` make `Proc`/lambda objects shareable across Ractors.

Performance and stability work listed in the release: lock-free hash sets for frozen strings and the symbol table; lock-free method-cache lookups in most cases; lock-free class/generic-ivar access; per-ractor allocation counters and thread-local `xmalloc`/`xfree` counters to reduce CPU cache contention; `object_id` mostly lock-free. Fixes cover Ractor+Thread deadlocks, `require`/`autoload` inside Ractors, encoding/transcoding, GC and method-invalidation races, and forking after starting a Ractor. See [Ractor::Port: Revamping the Ractor API](https://dev.to/ko1/ractorport-revamping-the-ractor-api-98); the plan is to drop "experimental" next year (2026).

</details>

## 四、语言变化与核心类更新

### 4.1 两处语法/语义变化

**`*nil` 不再调用 `nil.to_a`**，与 `**nil` 不调用 `nil.to_hash` 对齐（[Feature #21047](https://bugs.ruby-lang.org/issues/21047)）。依赖
`*nil` 摊平为空数组之外的副作用（比如自定义 `nil.to_a`）的代码要检查。

**行首的逻辑二元运算符续接上一行**，与 fluent dot 的风格一致（[Feature #20925](https://bugs.ruby-lang.org/issues/20925)）：

```ruby
# 现在可以这样写，等价于上一行末尾带 &&
if condition1
&& condition2
  # ...
end
```

过去必须写成 `if condition1 && condition2` 或把 `&&` 放在上一行末尾。现在把 `||`、`&&`、`and`、`or` 放在新行行首也能续接。

### 4.2 值得注意的核心类变化

| 类 / 模块 | 变化 | 备注 |
| --- | --- | --- |
| Array | 新增 `Array#rfind`、`Array#find` | `rfind` 是 `reverse_each.find` 的更高效替代；`find` 覆盖了 `Enumerable#find`，避免通用路径 |
| Binding | `local_variables` 不再包含编号参数；`local_variable_get/set/defined?` 拒绝编号参数 | 新增 `implicit_parameters`、`implicit_parameter_get`、`implicit_parameter_defined?` 访问编号参数与 `it` |
| Enumerator | `Enumerator.produce` 接受 `size:` 关键字 | 可为整数、`Float::INFINITY`、可调用对象（lambda）或 `nil`；缺省为 `Float::INFINITY` |
| ErrorHighlight | `ArgumentError` 同时显示调用点（caller）与定义点（callee）的代码片段 | 见下方示例 |
| Fiber / Thread | `Fiber#raise(cause:)`、`Thread#raise(cause:)` | 与 `Kernel#raise` 的 `cause:` 对齐 |
| Fiber::Scheduler | 新增 `fiber_interrupt`、`yield`；重新引入 `io_close`；flush 写缓冲时调用 `io_write` | `fiber_interrupt` 用于中断阻塞在已关闭 IO 上的 fiber |
| File::Stat | Linux 上通过 `statx` 提供 `birthtime` | 需内核与文件系统支持 |
| IO / Kernel | `IO.select` 接受 `Float::INFINITY` 超时；移除前导 `\|` 的进程创建（`IO` 类方法与 `Kernel#open`） | 旧的 deprecated 行为被删掉 |
| Kernel | `Kernel#inspect` 检查 `#instance_variables_to_inspect` | 用来在 `inspect` 里隐藏密码等字段 |
| Math | 新增 `Math.log1p`、`Math.expm1` | |
| Pathname | 从 default gem 升为 Ruby **core class** | |
| Proc | 匿名可选参数在 `Proc#parameters` 里显示为 `[:opt]` | 原来显示 `[:opt, nil]`，与匿名必选参数一致 |
| Range | `to_set` 对 endless range 做大小检查；`overlap?` 正确处理无限 range；修正 beginless 整数 range 的 `max` | |
| Ruby | 定义顶层模块 `Ruby`（3.4 预留） | 存放 Ruby 相关常量 |
| Set | 成为 **core class**（不再是 autoload 的 stdlib 类）；`inspect` 改为 `Set[1, 2, 3]`；给 `Set#to_set`/`Enumerable#to_set` 传参数被 deprecated | |
| Socket | `Socket.tcp` / `TCPSocket.new` 接受 `open_timeout:`；`TCPSocket.new` 超时统一抛 `IO::TimeoutError` | `Socket.tcp` 仍可能在部分场景抛 `Errno::ETIMEDOUT` |
| String | Unicode 升到 17.0.0、Emoji 17.0（Regexp 同样生效）；`strip`/`strip!`/`lstrip`/`rstrip` 等接受 `*selectors` | |

`ArgumentError` 的双片段长这样：

```text
test.rb:1:in 'Object#add': wrong number of arguments (given 1, expected 2) (ArgumentError)
caller: test.rb:3
| add(1)
^^^
callee: test.rb:1
| def add(x, y) = x + y
^^^
from test.rb:3:in '<main>'
```

`Kernel#inspect` 的敏感字段控制：

```ruby
class DatabaseConfig
  def initialize(host, user, secret)
    @host = host
    @user = user
    @secret = secret
  end

  private def instance_variables_to_inspect = [:@host, :@user]
end

conf = DatabaseConfig.new("localhost", "root", "hidden")
conf.inspect #=> #<DatabaseConfig:0x... @host="localhost", @user="root">
```

<details markdown="1">
<summary>English</summary>

### 4.1 Two syntax/semantics changes

**`*nil` no longer calls `nil.to_a`**, matching `**nil` not calling `nil.to_hash` ([Feature #21047](https://bugs.ruby-lang.org/issues/21047)). Check code that relied on the splat triggering a custom `nil.to_a`.

**Leading logical binary operators continue the previous line**, like fluent dot ([Feature #20925](https://bugs.ruby-lang.org/issues/20925)):

```ruby
# Now valid; equivalent to putting && at the end of the previous line
if condition1
&& condition2
  # ...
end
```

Previously you had to write `if condition1 && condition2` or end the previous line with `&&`. `||`, `&&`, `and` and `or` at the start of a new line now continue the expression.

### 4.2 Notable core class changes

| Class / module | Change | Note |
| --- | --- | --- |
| Array | `Array#rfind`, `Array#find` | `rfind` is a faster alternative to `reverse_each.find`; `find` overrides `Enumerable#find` with a specialized path |
| Binding | `local_variables` excludes numbered parameters; `local_variable_get/set/defined?` reject them | new `implicit_parameters`, `implicit_parameter_get`, `implicit_parameter_defined?` access numbered parameters and `it` |
| Enumerator | `Enumerator.produce` takes `size:` | integer, `Float::INFINITY`, callable (lambda) or `nil`; defaults to `Float::INFINITY` |
| ErrorHighlight | `ArgumentError` shows snippets for both caller and callee | see example below |
| Fiber / Thread | `Fiber#raise(cause:)`, `Thread#raise(cause:)` | matches `Kernel#raise` |
| Fiber::Scheduler | adds `fiber_interrupt`, `yield`; reintroduces `io_close`; invokes `io_write` when flushing | `fiber_interrupt` interrupts a fiber blocked on a closed IO |
| File::Stat | `birthtime` on Linux via `statx` | when kernel and filesystem support it |
| IO / Kernel | `IO.select` accepts `Float::INFINITY` timeout; process creation via leading `\|` removed | deprecated behavior removed |
| Kernel | `Kernel#inspect` checks `#instance_variables_to_inspect` | hide secrets from `inspect` |
| Math | `Math.log1p`, `Math.expm1` | |
| Pathname | promoted from default gem to **core class** | |
| Proc | anonymous optional parameters show as `[:opt]` | was `[:opt, nil]`, now consistent with required anonymous params |
| Range | `to_set` size checks for endless ranges; `overlap?` handles infinite ranges; beginless integer `max` fixed | |
| Ruby | top-level `Ruby` module defined (reserved in 3.4) | holds Ruby-related constants |
| Set | now a **core class** (no longer autoloaded stdlib); `inspect` uses `Set[1, 2, 3]`; passing arguments to `to_set` deprecated | |
| Socket | `Socket.tcp` / `TCPSocket.new` take `open_timeout:`; `TCPSocket.new` timeouts unified to `IO::TimeoutError` | `Socket.tcp` may still raise `Errno::ETIMEDOUT` in some cases |
| String | Unicode 17.0.0, Emoji 17.0 (also Regexp); `strip`/`strip!`/`lstrip`/`rstrip` accept `*selectors` | |

The two-snippet `ArgumentError`:

```text
test.rb:1:in 'Object#add': wrong number of arguments (given 1, expected 2) (ArgumentError)
caller: test.rb:3
| add(1)
^^^
callee: test.rb:1
| def add(x, y) = x + y
^^^
from test.rb:3:in '<main>'
```

Hiding sensitive fields from `Kernel#inspect`:

```ruby
class DatabaseConfig
  def initialize(host, user, secret)
    @host = host
    @user = user
    @secret = secret
  end

  private def instance_variables_to_inspect = [:@host, :@user]
end

conf = DatabaseConfig.new("localhost", "root", "hidden")
conf.inspect #=> #<DatabaseConfig:0x... @host="localhost", @user="root">
```

</details>

## 五、标准库与 RubyGems / Bundler 4

### 5.1 default gem → bundled gem

以下原本是 **default gem** 的库在 4.0 里被提升为 **bundled gem**（随 Ruby 一起发放，但在 Bundler 项目里需要在
Gemfile 显式声明；在 Bundler 之外也需 `gem install` 或保证可用）：

`ostruct 0.6.3`、`pstore 0.2.0`、`benchmark 0.5.0`、`logger 1.7.0`、`rdoc 7.0.2`、`win32ole 1.9.2`、
`irb 1.16.0`、`reline 0.6.3`、`readline 0.0.4`、`fiddle 1.1.8`。

新增 default gem：`win32-registry 0.1.2`。几个值得注意的 default gem 版本更新：
`RubyGems 4.0.3`、`bundler 4.0.3`、`openssl 4.0.0`、`prism 1.7.0`、`json 2.18.0`、`psych 5.3.1`、
`erb 6.0.1`、`net-http 0.9.1`、`timeout 0.6.0`。bundled gem 更新里比较显眼的是
`minitest 6.0.0`、`rake 13.3.1`、`rbs 3.10.0`、`debug 1.11.1`、`bigdecimal 4.0.1`、`csv 3.3.5`。

### 5.2 RubyGems / Bundler 4

Ruby 4.0 捆绑 **RubyGems 与 Bundler 4**（当前 4.0.3）。官方升级入口：

- [Upgrading to RubyGems/Bundler 4](https://blog.rubygems.org/2025/12/03/upgrade-to-rubygems-bundler-4.html)
- [4.0.0 Released](https://blog.rubygems.org/2025/12/03/4.0.0-released.html)

CI 和本地脚本里如果锁了旧版 Bundler 行为（`Gemfile.lock` 的 `BUNDLED WITH`、插件、缓存路径等），升级 Ruby 4.0 前后都要过一遍这份升级指南。

<details markdown="1">
<summary>English</summary>

### 5.1 default gems → bundled gems

These former **default gems** become **bundled gems** in 4.0 (shipped with Ruby, but Bundler projects must list them in the Gemfile; outside Bundler they need `gem install` or must otherwise be available): `ostruct 0.6.3`, `pstore 0.2.0`, `benchmark 0.5.0`, `logger 1.7.0`, `rdoc 7.0.2`, `win32ole 1.9.2`, `irb 1.16.0`, `reline 0.6.3`, `readline 0.0.4`, `fiddle 1.1.8`.

New default gem: `win32-registry 0.1.2`. Notable default gem updates: `RubyGems 4.0.3`, `bundler 4.0.3`, `openssl 4.0.0`, `prism 1.7.0`, `json 2.18.0`, `psych 5.3.1`, `erb 6.0.1`, `net-http 0.9.1`, `timeout 0.6.0`. Bundled gem updates include `minitest 6.0.0`, `rake 13.3.1`, `rbs 3.10.0`, `debug 1.11.1`, `bigdecimal 4.0.1`, `csv 3.3.5`.

### 5.2 RubyGems / Bundler 4

Ruby 4.0 bundles **RubyGems and Bundler 4** (currently 4.0.3). Official upgrade reading:

- [Upgrading to RubyGems/Bundler 4](https://blog.rubygems.org/2025/12/03/upgrade-to-rubygems-bundler-4.html)
- [4.0.0 Released](https://blog.rubygems.org/2025/12/03/4.0.0-released.html)

If CI or local scripts pin old Bundler behavior (`BUNDLED WITH` in `Gemfile.lock`, plugins, cache paths), walk through that guide before and after moving to Ruby 4.0.

</details>

## 六、兼容性问题：升级前必须逐条对

### 6.1 平台与 API 移除

- **Windows**：不再支持 MSVC 14.0 之前的版本（`_MSC_VER < 1900`），需要 Visual Studio 2015 或更新版本。
- **Ractor**：`Ractor.yield`、`Ractor#take`、`Ractor#close_incoming`、`Ractor#close_outgoing` 被移除（替代方案是 `Ractor::Port`）。
- `ObjectSpace._id2ref` 被 deprecated（[Feature #15408](https://bugs.ruby-lang.org/issues/15408)）。
- `Process::Status#&` 与 `Process::Status#>>` 被移除（3.3 已 deprecated）。
- `rb_path_check` 被移除（原本用于已被删掉的 `$SAFE` 路径检查）。

### 6.2 backtrace 格式变化

- `ArgumentError` 的「wrong number of arguments」backtrace 现在包含接收者的类/模块名（如 `Foo#bar` 而不是 `bar`，[Bug #21698](https://bugs.ruby-lang.org/issues/21698)）。
- backtrace 不再显示 `internal` 帧，内置方法与普通 Ruby 方法一样显示源码位置（[Bug #20968](https://bugs.ruby-lang.org/issues/20968)）：

```text
# 之前
<internal:array>:211:in 'Array#fetch': index 42 outside of array bounds: -1...1 (IndexError)
from <internal:array>:211:in 'block in Array#fetch_values'
from <internal:array>:211:in 'Array#map!'
from <internal:array>:211:in 'Array#fetch_values'
from -e:1:in '<main>'

# 之后
-e:1:in 'Array#fetch_values': index 42 outside of array bounds: -1...1 (IndexError)
from -e:1:in '<main>'
```

依赖 backtrace 文本解析的监控或测试（比如匹配 `internal:array`）需要同步调整。

### 6.3 标准库兼容性

- **CGI 从 default gem 移除**：只保留 `cgi/escape`，提供 `CGI.escape`/`unescape`、`escapeHTML`/`unescapeHTML`、`escapeURIComponent`/`unescapeURIComponent`、`escapeElement`/`unescapeElement`。
- **`SortedSet`**：`set/sorted_set.rb` 被移除，`SortedSet` 不再自动加载；需要请安装 `sorted_set` gem 并 `require "sorted_set"`。
- **Net::HTTP**：带 body 的请求在未显式设置 `Content-Type` 时，不再自动补 `application/x-www-form-urlencoded`（[GH-net-http #205](https://github.com/ruby/net-http/issues/205)）。依赖这个默认值的调用方需要自己设置 header。

### 6.4 C API 更新

- `rb_thread_fd_close` deprecated 且变为 no-op；如果要从 C 扩展向 Ruby 暴露 fd，用 `RUBY_IO_MODE_EXTERNAL` 创建 `IO` 并用 `rb_io_close(io)` 关闭。
- `rb_thread_call_with_gvl` 现在无论当前是否持有 GVL 都能工作（仍需谨慎）。
- 为 `Set` 增加 C API：`rb_set_foreach`、`rb_set_new`、`rb_set_new_capa`、`rb_set_lookup`、`rb_set_add`、`rb_set_clear`、`rb_set_delete`、`rb_set_size`。

### 6.5 实现层性能

虽然是内部优化，但升级后基准会变化：`Class#new`（含关键字参数）在所有情况下更快，并已集成进 YJIT 与 ZJIT；不同 size pool 的 GC heap 独立增长；大对象页的 GC sweeping 更快；泛型 ivar 对象（String、Array、TypedData 等）使用新的内部 fields 对象加速 ivar 访问；GC 推迟建立 `id2ref` 表，直到首次使用；Class/Module 的 `object_id` 与 `hash` 更快；较大的 bignum 仍可内嵌；`Random`、`Enumerator::Product`、`Enumerator::Chain`、`Addrinfo`、`StringScanner` 及部分内部对象加入写屏障保护。

<details markdown="1">
<summary>English</summary>

### 6.1 Platform and API removals

- **Windows**: MSVC older than 14.0 (`_MSC_VER < 1900`) is no longer supported; Visual Studio 2015 or later is required.
- **Ractor**: removes `Ractor.yield`, `Ractor#take`, `Ractor#close_incoming`, `Ractor#close_outgoing` (use `Ractor::Port`).
- `ObjectSpace._id2ref` is deprecated ([Feature #15408](https://bugs.ruby-lang.org/issues/15408)).
- `Process::Status#&` and `Process::Status#>>` are removed (deprecated in 3.3).
- `rb_path_check` is removed (it served `$SAFE` path checking, removed in 2.7).

### 6.2 Backtrace format changes

- `ArgumentError` for wrong number of arguments now includes the receiver's class/module name (`Foo#bar` instead of `bar`, [Bug #21698](https://bugs.ruby-lang.org/issues/21698)).
- Backtraces no longer show `internal` frames; built-ins look like Ruby source locations ([Bug #20968](https://bugs.ruby-lang.org/issues/20968)):

```text
# Before
<internal:array>:211:in 'Array#fetch': index 42 outside of array bounds: -1...1 (IndexError)
from <internal:array>:211:in 'block in Array#fetch_values'
from <internal:array>:211:in 'Array#map!'
from <internal:array>:211:in 'Array#fetch_values'
from -e:1:in '<main>'

# After
-e:1:in 'Array#fetch_values': index 42 outside of array bounds: -1...1 (IndexError)
from -e:1:in '<main>'
```

Monitoring or tests that parse backtrace text (e.g. matching `internal:array`) need updating.

### 6.3 Stdlib compatibility

- **CGI removed from default gems**: only `cgi/escape` remains with `CGI.escape`/`unescape`, `escapeHTML`/`unescapeHTML`, `escapeURIComponent`/`unescapeURIComponent`, `escapeElement`/`unescapeElement`.
- **`SortedSet`**: `set/sorted_set.rb` is removed and `SortedSet` is no longer autoloaded; install the `sorted_set` gem and `require "sorted_set"`.
- **Net::HTTP**: requests with a body no longer get an automatic `Content-Type: application/x-www-form-urlencoded` when the header is unset ([GH-net-http #205](https://github.com/ruby/net-http/issues/205)). Set it explicitly if a server depends on it.

### 6.4 C API updates

- `rb_thread_fd_close` is deprecated and a no-op; to expose descriptors to Ruby from C, create an `IO` with `RUBY_IO_MODE_EXTERNAL` and close it with `rb_io_close(io)`.
- `rb_thread_call_with_gvl` now works with or without the GVL (still be careful).
- Set C API added: `rb_set_foreach`, `rb_set_new`, `rb_set_new_capa`, `rb_set_lookup`, `rb_set_add`, `rb_set_clear`, `rb_set_delete`, `rb_set_size`.

### 6.5 Implementation improvements

`Class#new` (especially with keyword arguments) is faster in all cases and is integrated into YJIT and ZJIT; GC heaps of different size pools grow independently; sweeping large-object pages is faster; generic ivar objects (String, Array, TypedData, etc.) use a new internal fields object for faster access; GC avoids building the `id2ref` table until first use; `object_id` and `hash` are faster on Class/Module; larger bignums stay embedded; `Random`, `Enumerator::Product`, `Enumerator::Chain`, `Addrinfo`, `StringScanner` and some internal objects are write-barrier protected.

</details>

## 七、升级与试用清单

| 场景 | 动作 |
| --- | --- |
| 想隔离测试里的 monkey patch / 试依赖升级 | 设 `RUBY_BOX=1`，用 `Ruby::Box`（实验）；先读 [Ruby::Box 实现](/posts/ruby-box-namespace/) |
| 想试 ZJIT | 构建环境装 Rust ≥ 1.85.0；用 `--zjit` 或 `RubyVM::ZJIT.enable`；**不要上生产** |
| 在用 YJIT | 检查 `ratio_in_yjit` 是否需要 `configure --enable-yjit=stats`；换用 `mem_size:`/`call_threshold:` 新选项 |
| 有 Ractor 代码 | 把 `yield`/`take` 迁到 `Ractor::Port`，替换 `close_incoming`/`close_outgoing` |
| 升级 Rails / 普通 app | 按 [RubyGems/Bundler 4 升级指南](https://blog.rubygems.org/2025/12/03/upgrade-to-rubygems-bundler-4.html) 检查 `Gemfile.lock` 与 CI |
| Gemfile 里用 `irb`、`rdoc`、`logger`、`ostruct`、`fiddle` 等 | 它们已从 default gem 变为 bundled gem，Bundler 项目里显式声明 |
| 调 Net::HTTP 发 POST/PUT | 需要 form 编码就显式设 `Content-Type: application/x-www-form-urlencoded` |
| 用 `CGI` 或 `SortedSet` | 只用 `cgi/escape`；SortedSet 改用 `sorted_set` gem |
| 解析 backtrace 的测试/监控 | 适配「无 internal 帧」与 `Foo#bar` 接收者名格式 |
| Windows 构建 | 升级到 MSVC 14.0+ / VS2015+ |
| C 扩展 | 迁移 `rb_thread_fd_close` 用法；可用 Set C API；确认 GVL 调用假设 |

<details markdown="1">
<summary>English</summary>

| Scenario | Action |
| --- | --- |
| Isolate monkey patches in tests / evaluate dependency updates | Set `RUBY_BOX=1`, use `Ruby::Box` (experimental); read [Ruby::Box internals](/posts/ruby-box-namespace/) first |
| Try ZJIT | Install Rust ≥ 1.85.0; use `--zjit` or `RubyVM::ZJIT.enable`; **don't ship to production** |
| Already using YJIT | Check whether `ratio_in_yjit` needs `configure --enable-yjit=stats`; adopt `mem_size:`/`call_threshold:` |
| Ractor code | Migrate `yield`/`take` to `Ractor::Port`; replace `close_incoming`/`close_outgoing` |
| Upgrading Rails / regular apps | Follow the [RubyGems/Bundler 4 upgrade guide](https://blog.rubygems.org/2025/12/03/upgrade-to-rubygems-bundler-4.html) and audit `Gemfile.lock` and CI |
| Gems like `irb`, `rdoc`, `logger`, `ostruct`, `fiddle` in Gemfile | They moved from default to bundled gems; declare them explicitly in Bundler projects |
| Net::HTTP POST/PUT | Set `Content-Type: application/x-www-form-urlencoded` explicitly if the server expects it |
| `CGI` or `SortedSet` | Use only `cgi/escape`; switch SortedSet to the `sorted_set` gem |
| Tests/monitoring parsing backtraces | Adapt to no `internal` frames and the `Foo#bar` receiver format |
| Windows builds | Move to MSVC 14.0+ / VS2015+ |
| C extensions | Migrate from `rb_thread_fd_close`; consider Set C API; re-check GVL assumptions |

</details>

## 参考

- [Ruby 4.0.0 Released](https://www.ruby-lang.org/en/news/2025/12/25/ruby-4-0-0-released/)（2025-12-25）
- [Ruby 4.0 NEWS](https://docs.ruby-lang.org/en/4.0/NEWS_md.html) · [v3.4.0...v4.0.0 diff](https://github.com/ruby/ruby/compare/v3_4_0...v4.0.0)
- [Ruby::Box 文档（master）](https://docs.ruby-lang.org/en/master/Ruby/Box.html) · [box.md（4.0）](https://docs.ruby-lang.org/en/4.0/language/box_md.html) · [Feature #21311](https://bugs.ruby-lang.org/issues/21311) · [Misc #21385](https://bugs.ruby-lang.org/issues/21385)
- [Launching ZJIT](https://railsatscale.com/2025-12-24-launch-zjit/) · [ZJIT 文档](https://docs.ruby-lang.org/en/master/jit/zjit_md.html) · [ruby/rjit](https://github.com/ruby/rjit)
- [Ractor::Port: Revamping the Ractor API](https://dev.to/ko1/ractorport-revamping-the-ractor-api-98) · [Feature #21262](https://bugs.ruby-lang.org/issues/21262)
- [Upgrading to RubyGems/Bundler 4](https://blog.rubygems.org/2025/12/03/upgrade-to-rubygems-bundler-4.html) · [RubyGems/Bundler 4.0.0 Released](https://blog.rubygems.org/2025/12/03/4.0.0-released.html)
- 站内：[Ruby::Box 实现拆解](/posts/ruby-box-namespace/)、[YJIT 的取舍](/posts/remote-ruby-225-yjit-optimization/)、[Ruby 4.0.10 安全发布](/posts/ruby-4-0-10-security-releases/)
