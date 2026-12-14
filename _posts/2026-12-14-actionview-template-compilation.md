---
title: "模板怎么变成一个方法：ActionView 的编译与缓存"
date: 2026-12-14 10:00:00 -0600
categories: [rails, internals]
tags: [rails, actionview, erb, erubi, template-compilation, caching, strict-locals]
description: >-
  ERB 模板不是"每次渲染都解释一遍"，而是编译成一个方法挂到模块上，之后只是普通方法调用。本文跟着
  Template#compile! 的双检锁、compiled_source 拼出的方法签名、以及 ERB handler 的编码处理走一遍，
  并解释方法名里的 hash 与 __id__ 为什么重要。
---

> 素材：`actionview` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 组件页：[Action View 源码研究](/learning/rails-actionview/)；ERB 编译器的另一侧见 [Herb 那篇](/posts/herb-rails-8-2-erb-compiler/)。

模板渲染的性能问题经常被误判成"模板太复杂"。实际上第一次渲染之后，ERB 已经不在场了：
模板被**编译成一个 Ruby 方法**，后续每次 `render` 都只是一次方法调用 + 一次字符串拼接。
理解这条路径，才能判断"慢"到底慢在编译、查找、还是方法体本身。

## TL;DR

- `Template#compile!` 用 `@compile_mutex.synchronize` 做双检锁：多线程同时首次渲染时只有一个线程编译，其余等它完成后直接复用。
- `compiled_source` 把 handler 的输出包成 `def <method_name>(local_assigns, output_buffer, &_)`，并在方法开头注入 `@virtual_path`。
- `method_name` 形如 `_users_show__<identifier.hash>_<object_id>`；**模板一改就是新方法名**，旧方法不会被覆盖。
- 编译结果是 `module_eval` 到 `view.compiled_method_container` 里（同一个 controller 共享一个模块）。
- ERB handler 先处理编码（`<%# encoding %>`、强制 BINARY 再转回），再交给可替换的 `erb_implementation`（默认 Erubi）。
- `strict_locals` 会被编译成方法的关键字参数，参数检查发生在编译之后、拿 `instance_method(...).parameters` 比对。

<details markdown="1">
<summary>English</summary>

ERB is not interpreted on every render: the template is **compiled into a Ruby method**, and later renders are a method call plus string building. `compile!` double-checks under `@compile_mutex` so concurrent first renders compile once; `compiled_source` wraps the handler output in `def <method_name>(local_assigns, output_buffer, &_)` and injects `@virtual_path`; `method_name` embeds the identifier hash and object id, so **changing the template yields a new method name**; the result is `module_eval`ed into `view.compiled_method_container`; the ERB handler normalises encoding before delegating to a replaceable `erb_implementation` (Erubi by default); and `strict_locals` become real keyword parameters, validated after compilation by inspecting the compiled method's parameters.

</details>

## 一、方法名：为什么要带 hash 和 object_id

```ruby
# actionview/lib/action_view/template.rb:402-409
def method_name # :nodoc:
  @method_name ||= begin
    m = +"_#{identifier_method_name}__#{@identifier.hash}_#{__id__}"
    m.tr!("-", "_")
    m
  end
end
```

源码：`actionview/lib/action_view/template.rb:402-409`。

三段拼起来：模板逻辑名（`users/show`）、**identifier 的 hash**、以及 Template 对象的 `__id__`。
第一段给人看，第二段保证"模板内容变了就是另一个方法"，第三段保证"同一个模板对象不会被两个模块互相覆盖"。
后果很实际：**开发环境里改模板不会热替换旧方法，而是新增一个**——所以开发时进程的内存会缓慢增长，这是设计代价，不是泄漏。

<details markdown="1">
<summary>English</summary>

Three parts: the logical identifier, the identifier's hash, and the object id. The first is for humans, the second guarantees a changed template maps to a different method, and the third stops two modules from clobbering each other. Consequence: in development, editing a template adds a method rather than replacing one, so process memory creeps — a design cost, not a leak.

</details>

## 二、compile!：双检锁与"只编译一次"

```ruby
# actionview/lib/action_view/template.rb:424-440
def compile!(view)
  return if @compiled

  @compile_mutex.synchronize do
    return if @compiled
    mod = view.compiled_method_container

    instrument("!compile_template") do
      compile(mod)
    end
```

源码：`actionview/lib/action_view/template.rb:424-440`。

两个 `return if @compiled`：外面那次是快速路径（已编译就直接返回），里面那次是**拿到锁之后重新检查**——
因为等锁期间别的线程可能已经编译完了。少了里面这次，多线程首次渲染会重复 `module_eval`，同一个方法名被定义两次。

`instrument("!compile_template")` 意味着编译耗时可以用 Notifications 观测：

```ruby
ActiveSupport::Notifications.subscribe("!compile_template.action_view") do |*args|
  # 编译一次花了多久；生产环境应接近 0（模板预编译过）
end
```

<details markdown="1">
<summary>English</summary>

The outer `return if @compiled` is the fast path; the inner one re-checks after acquiring the lock, because another thread may have finished meanwhile. Without it, concurrent first renders would `module_eval` the same method twice. The `!compile_template` instrumentation makes compilation time observable — it should be near zero in production, where templates are precompiled.

</details>

## 三、compiled_source：从 ERB 到方法体

```ruby
# actionview/lib/action_view/template.rb:449-472
def compiled_source
  set_strict_locals = strict_locals!
  source = encode!
  code = @handler.call(self, source)
  ...
  source = +<<-end_src
    def #{method_name}(#{method_arguments})
      @virtual_path = #{@virtual_path.inspect};#{locals_code};#{code}
    end
  end_src
```

源码：`actionview/lib/action_view/template.rb:449-472`。

三件事拼在方法体开头：

1. **`@virtual_path`**：`users/show`，让 `url_for`、`render partial:` 在模板内部能推断上下文；
2. **`locals_code`**：把 `local_assigns` 里的键赋值成局部变量——这就是模板里能直接写 `post.title` 的原因（`local_assigns[:post]` 被转成了 `post = local_assigns[:post]`）；
3. **handler 返回的代码**：ERB 的 `<%= %>`、`<% %>` 已变成 `@output_buffer.append= ...` / 普通语句。

`compile(mod)` 用 `module_eval(compiled_source, identifier, offset)` 执行它，所以**模板的报错行号指向模板文件本身**，不是框架内部。

<details markdown="1">
<summary>English</summary>

The method body starts with three things: `@virtual_path` (so `url_for` and partial rendering can infer context inside the template), `locals_code` (assigning `local_assigns` entries to real local variables — why `post.title` works in a template), and the handler's generated code (`<%= %>` becomes `@output_buffer.append=`). `module_eval` runs it with the template identifier and a line offset, so template errors point at the template file rather than framework internals.

</details>

## 四、ERB handler：先修编码，再交给 Erubi

```ruby
# actionview/lib/action_view/template/handlers/erb.rb:65-80
def call(template, source)
  template_source = source.b
  erb = template_source.gsub(ENCODING_TAG, "")
  encoding = $2
  erb.force_encoding valid_encoding(source.dup, encoding)
  erb.encode!
```

源码：`actionview/lib/action_view/template/handlers/erb.rb:65-80`。

这段绕口令是为了一个边角情况：**模板第一行的 `# encoding:` 注释在浏览器/编辑器里可能不是声明的那种编码**。
处理顺序是：先转成 BINARY（避免非法字节直接抛 `Encoding::InvalidByteSequenceError`），用正则抽出编码声明，
校验并强制回声明编码，再统一成 default_internal。

之后才交给实现类：

```ruby
# :17
class_attribute :erb_implementation, default: Erubi
```

这行说明 **ERB 是可替换的**：`erb_implementation` 换成任何 `Erubi::Engine` 兼容类（比如带静态分析或 source map 的编译器），
模板编译流程完全不变——这也是 `herb` 那类"编译器替代 handler"方案能插进来的位置。

<details markdown="1">
<summary>English</summary>

The encoding dance exists for one corner case: the `# encoding:` comment on the first line may not match the file's actual bytes. It converts to BINARY first (avoiding invalid-byte exceptions), extracts the declaration, forces the declared encoding back, then normalises to default_internal. Only then does the implementation run — and `erb_implementation` is a class attribute defaulting to Erubi, which is exactly the seam where a compiler like Herb plugs in.

</details>

## 五、strict_locals：编译后的参数检查

```ruby
# actionview/lib/action_view/template.rb:518-532
parameters = mod.instance_method(method_name).parameters
parameters -= [[:req, :local_assigns], [:req, :output_buffer]]
non_kwarg_parameters = parameters.select do |parameter|
  ![:keyreq, :key, :keyrest, :nokey].include?(parameter[0])
end
unless non_kwarg_parameters.empty?
```

源码：`actionview/lib/action_view/template.rb:518-532`。

`locals: (post:)` 这种声明会编译成**真正的方法形参**，然后框架反过来读 `instance_method(...).parameters` 校验：
如果声明里混进了位置参数或 `*splat`，就报错。这是"用 Ruby 自己的方法签名当 schema"的做法——
比在运行时检查 hash 更快，也让 IDE 能跳转。

<details markdown="1">
<summary>English</summary>

A `locals: (post:)` declaration becomes real keyword parameters, and the framework then reads `instance_method(...).parameters` to validate it — positionals or splats in the declaration are rejected. Using Ruby's own method signature as the schema is faster than hash checks at runtime and gives editors something to jump to.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 生产首次渲染慢 | 模板没预编译，第一次请求才 `compile!` | 部署时跑 `bin/rails assets:precompile` 或确保 eager load 打开 |
| 开发环境内存持续增长 | 改模板会新增方法，旧方法留下 | 正常现象；重启或定期 reload 即可 |
| 模板报错行号指向框架 | 编译时没传 identifier/offset | 别自己 `eval` 模板源码；走 `Template#compile` |
| 想换 ERB 实现（source map、静态分析） | handler 写死在 ERB | 设 `ActionView::Template::Handlers::ERB.erb_implementation` |
| 模板里局部变量为 nil | `local_assigns` 没传，或用了 strict locals 但没给必填项 | 检查 `render` 的 locals 与声明 |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Slow first render in production | Templates not precompiled, so the first request compiles | Precompile during deploy, or ensure eager loading is on |
| Memory grows in development | Editing adds methods; old ones stay | Expected; restart or reload |
| Template errors point into the framework | No identifier/offset passed at compile time | Don't `eval` template source yourself; use `Template#compile` |
| Want a different ERB implementation | The handler hardcodes ERB | Set `ActionView::Template::Handlers::ERB.erb_implementation` |
| Locals are nil in the template | Missing `local_assigns`, or a required strict local not provided | Check the `render` locals and the declaration |

</details>

## 参考

- `actionview` 8.1.3：`lib/action_view/template.rb`（`method_name`、`compile!`、`compiled_source`、`compile`）、`template/handlers/erb.rb`、`template/handlers/erb/erubi.rb`。
- [Action View 源码研究](/learning/rails-actionview/)：组件页的七章与阅读顺序。
- [Herb：Rails 8.2 的 ERB 编译器](/posts/herb-rails-8-2-erb-compiler/)：另一条"替换 handler"的路线。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actionview/lib/action_view/template.rb` | L402-L409 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/template.rb#L402-L409) |
| `actionview/lib/action_view/template.rb` | L424-L440 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/template.rb#L424-L440) |
| `actionview/lib/action_view/template.rb` | L449-L472 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/template.rb#L449-L472) |
| `actionview/lib/action_view/template.rb` | L518-L532 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/template.rb#L518-L532) |
| `actionview/lib/action_view/template/handlers/erb.rb` | L65-L80 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/template/handlers/erb.rb#L65-L80) |

<!-- source-index:end -->
