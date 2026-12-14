---
title: Action View 模板层研究
icon: fas fa-layer-group
blurb: 一个 .erb 文件如何变成方法：Template 的编译缓存、LookupContext 的查找、OutputBuffer 与 HTML 安全、partial/layout/collection 的渲染协议，还有 helpers 是从哪继承进来的。
order: 11
group: rails
---

Action View 通常被当成"模板引擎"，但它其实不是：它不解释模板，也不在每次请求里解析 `.erb`。它做的事是把一个**虚拟路径**（`posts/show`、`posts/_form`）解析成一个模板对象，把这个模板的源码编译成一个 Ruby 方法挂到某个模块上，然后**调一次方法**。渲染一个页面的成本因此分成两半：一半是"找到并编译"（有缓存、只做一次），一半是"调方法 + 拼字符串"（每次都做，但只是一次普通的方法调用加若干次 `<<`）。所有看起来像模板语法的东西，最后都落进这两个阶段之一，落到哪一半决定了它的性能特征——`locals` 是方法参数，`yield` 是块，`content_tag` 是普通 helper 调用。

`ActionView::Base` 是这个编译产物的宿主。它不是"视图对象"这么简单：每个 controller 类都通过 `view_context_class` 拿到（或造出）一个 `ActionView::Base` 的匿名子类，里面 include 了该 controller 的路由 helpers 与 `_helpers` 模块，编译出来的模板方法就塞进这个子类的 `compiled_method_container`。所以"两个 controller 能不能共用同一个模板编译结果"这个问题，答案取决于它们是否共用同一个 view context 类——而 `inherit_view_context_class?` 只在 `supports_path?`、`_routes`、`_helpers` 三者都相同（`equal?`）时才允许继承。

这也解释了为什么 Action View 的可读入口不在 `base.rb` 里那几百行注释：真正决定行为的是一串很短的类——`Template`（编译与缓存）、`LookupContext` / `PathSet` / `FileSystemResolver`（查找）、`Renderer` 的三个子类（渲染协议）、`OutputBuffer`（输出与转义）、`CacheHelper`（片段缓存）。helpers 则是另一条线：它从 `ActionController::Base` 的 `_helpers` 模块链一路 include 到 view context 类上，和模板编译没有关系。

对照版本：**Rails 8.1.3**，gem 路径 `~/.rbenv/versions/3.3.8/lib/ruby/gems/3.3.0/gems/actionview-8.1.3`。下文 `path:line` 都相对该 gem 根目录，行号以此版本为准，并用 `sed -n 'LINEp'` 逐条核对过。少数几处（helper 注入、`perform_caching`）的代码在 `actionpack-8.1.3`，已单独标出 gem 名——这几处没有 Action View 侧的等价物，不写就只能靠猜。

## 分章

1. **`ActionView::Base` 是什么** — 构造函数只有三个参数：`lookup_context`（查哪里）、`assigns`（controller 的实例变量转成的 hash，最后一步才 `instance_variable_set`，注释里写的是"minimize the number of shapes"）、`controller`（`assign_controller` 存下 `@_controller` 与 `@_request`，把 `config` 拷一份 `inheritable_copy`，`params` / `session` / `cookies` 等则用 `delegate(*CONTROLLER_DELEGATES, to: :controller)` 转发）。类体里一次 `include Helpers, ::ERB::Util, Context` 就把全部 helper 装进来。真正的"每个 controller 一个视图类"发生在 `ActionView::Rendering#view_context_class`：`@view_context_class ||= build_view_context_class(...)`，而后者 `Class.new(klass)` 时把 `routes.url_helpers`、`mounted_helpers`、`_helpers` 一并 include；`klass` 是 `DetailsKey.view_context_class` 缓存的那个 `ActionView::Base.with_empty_template_cache` 子类。（[已发布：ActionView::Base 是什么](/posts/actionview-base/)）
   源码入口：`actionview/lib/action_view/base.rb:249`、`actionview/lib/action_view/base.rb:159`、`actionview/lib/action_view/rendering.rb:82`、`actionview/lib/action_view/rendering.rb:59`

2. **模板编译流水线** — `Template#render` 第一件事是 `compile!(view)`，而 `compile!` 是双重检查加 `@compile_mutex`：`@compiled` 为真就直接 return，否则进锁、再查一次、`mod = view.compiled_method_container` 然后 `compile(mod)`、最后置 `@compiled = true`。`compile(mod)` 里只有一句 `mod.module_eval(compiled_source, identifier, offset)`，也就是说模板源码是**字符串拼接出来的方法定义**：`compiled_source` 先 `strict_locals!` 取 `locals:` 魔法注释、`encode!` 定编码、`@handler.call` 交给 Erubi 生成代码，再套一层 `def #{method_name}(local_assigns, output_buffer, ...)`。8.1.3 的方法名**不是**老版本的 `_app_views_*`：`method_name` 是 `_#{identifier_method_name}__#{@identifier.hash}_#{__id__}`，其中 `identifier_method_name` 是 `short_identifier.tr("^a-z_", "_")`。实测一个 `a/b.html.erb` 编译出来就是 `def _a_b_html_erb___3777681270530506204_60(local_assigns, output_buffer, &_)`，方法体第一句是 `@virtual_path = "a/b";`，然后是 `@output_buffer.append=( x )` 与 `@output_buffer.safe_append='text'.freeze`，最后返回 `@output_buffer`。（[已发布：模板怎么变成一个方法](/posts/actionview-template-compilation/)）
   源码入口：`actionview/lib/action_view/template.rb:271`、`actionview/lib/action_view/template.rb:424`、`actionview/lib/action_view/template.rb:449`、`actionview/lib/action_view/template.rb:506`

3. **查找模板** — `LookupContext#find` / `find_all` 只做两件事：`normalize_name` 把 `"posts/show"` 拆成 name + prefixes，`detail_args_for` 算出 `details` 与 `details_key`，然后整包丢给 `@view_paths.find(...)`。`PathSet` 按 `search_combinations(prefixes)` 逐个 resolver 试，第一个返回非空数组的赢，`find` 拿 `.first`、拿不到就抛 `MissingTemplate`。缓存有三层：`Resolver.caching` 是类级开关（`cattr_accessor :caching, default: true`），`details_key` 是通过 `DetailsKey.details_cache_key` 记忆化的 details 对象（当 key 用），`FileSystemResolver#_find_all` 用 `cache = key ? @unbound_templates : Concurrent::Map.new` 决定这次查找是否走缓存——注意 8.1.3 里**没有** `ActionView::Resolver::Cache` 这个类，缓存就是这张 `@unbound_templates` 的 `Concurrent::Map`，存的是 `UnboundTemplate`，取出来才 `bind_locals` 成 `Template`。（[已发布：模板查找](/posts/actionview-template-lookup/)）
   源码入口：`actionview/lib/action_view/lookup_context.rb:128`、`actionview/lib/action_view/path_set.rb:45`、`actionview/lib/action_view/template/resolver.rb:133`、`actionview/lib/action_view/template/resolver.rb:50`

4. **渲染协议** — controller 侧入口是 `Rendering#_render_template`：取 `view_context`，交给 `view_renderer.render(context, options)`；`Renderer#render_to_object` 只分了两个岔：有 `:partial` 走 `render_partial_to_object`，否则走 `TemplateRenderer`；`render_partial_to_object` 才在里面按 `collection_from_options`、`options.key?(:object)` 再分给 `CollectionRenderer` / `ObjectRenderer` / `PartialRenderer` 三者之一。`TemplateRenderer#render_with_layout` 先 `find_layout`，再 `view.view_flow.set(:layout, yield(layout))` 与 `layout.render(view, locals) { |*name| view._layout_for(*name) }`——layout 模板里的 `yield` 编译成对传入 block 的调用，落到 `Context#_layout_for`，那里 `name ||= :layout` 后 `view_flow.get(name).html_safe`，所以 `yield` 取的就是刚塞进 flow 的 body。partial 侧 `PartialRenderer#render` 先 `find_template(partial, template_keys(partial))`，locals 作为方法的第一个参数 `local_assigns` 传进去，非 strict 模式下 `locals_code` 生成 `x = local_assigns[:x]; x = x;` 把它摊成真正的局部变量（第二句是为了消掉 unused variable 警告），strict locals 模式下改走 `**locals` 关键字参数、不匹配就抛 `StrictLocalsError`，collection 则展开成 `render_collection_with_partial`：先 `retrieve_variable(path)` 得到 `item` / `item_counter` / `item_iteration` 三个名字，每个元素渲染一次，`spacer_template` 插在中间。（[已发布：视图上下文](/posts/actionview-view-context/)）
   源码入口：`actionview/lib/action_view/rendering.rb:127`、`actionview/lib/action_view/renderer/template_renderer.rb:71`、`actionview/lib/action_view/renderer/partial_renderer.rb:261`、`actionview/lib/action_view/renderer/collection_renderer.rb:112`

5. **helpers 从哪来** — `ActionView::Helpers` 是一个纯 include 集合（`ActiveSupport::Benchmarkable` 加二十几个 `XxxHelper`），它在 `ActionView::Base` 类体里被一次性 include 进去，时机是**加载 action_view 时**，不是请求时——所以那次 include 只决定"有哪些 helper 方法名"，不决定"某个 controller 有哪些"。真正的按 controller 定制走 `AbstractController::Helpers`（在 actionpack）：这个 concern 被 include 时就 `self._helpers = define_helpers_module(self)` 给当前类建一个 `HelperMethods` 模块，`helper :foo` 把模块 `include` 进去，而写入前必须过 `_helpers_for_modification`——它只在 `@_helpers` 还是继承来的那个时才 clone 出一份新模块，典型写时复制，这样子类改 helper 不会污染父类；`ActionView::Rendering` 再把 `_helpers` 塞进 `build_view_context_class` 的 `include helpers`。所以 helper 的作用域是 view context 类，不是模板。（[已发布：helpers 从哪来](/posts/actionview-helpers/)）
   源码入口：`actionview/lib/action_view/helpers.rb:30`、`actionview/lib/action_view/base.rb:159`、`actionpack/lib/abstract_controller/helpers.rb:198`、`actionpack/lib/abstract_controller/helpers.rb:218`

6. **输出与安全** — 模板方法的第二个参数就是 `output_buffer`，`<%= %>` 在 HTML 模板里编译成 `@output_buffer.append=`（即 `<<`），静态文本编译成 `safe_append=`，而 `OutputBuffer#<<` 里只有一个判断：`value.html_safe?` 为真就原样拼，否则 `ERB::Util.unwrapped_html_escape`。决定这两者的开关有点反直觉：handler 传的是 `escape: escape_ignore_list.include?(template.type)`，只有 `text/plain` 这类在忽略表里的类型才置真走 `safe_expr_append=`（不转义），HTML 走 `append=`（转义）。注意它和 `ActiveSupport::SafeBuffer` 的区别：`OutputBuffer` 拼之前先 `to_s`（所以 `obuf << 5` 得到 `"hello5"` 而不是带 `\u0005` 的字节），`safe_concat` 则完全跳过检查。`capture` 的机制是**换 buffer**：`OutputBuffer#capture` 把 `@raw_buffer` 换成新字符串、yield、`ensure` 换回来，返回 `new_buffer.html_safe`；helper 层的 `capture` 走的是 `@output_buffer.capture { value = yield }` 再加一层兼容：block 的返回值就是 buffer 本身时直接返回这块 buffer，否则取 `buffer.presence || value`——这是为了同时照顾"往 buffer 里写"和"直接 return 一段字符串"两种写法。`content_tag` / `tag` 的转义分两段：属性走 `tag_options` → `tag_option`（key 用 `xml_name_escape`，value 用 `unwrapped_html_escape`），内容走 `content_tag_string` 里的 `escape && content.present?` 分支。（[已发布：输出与安全](/posts/actionview-output-safety/)）
   源码入口：`actionview/lib/action_view/buffers.rb:21`、`actionview/lib/action_view/buffers.rb:72`、`actionview/lib/action_view/helpers/capture_helper.rb:47`、`actionview/lib/action_view/helpers/tag_helper.rb:226`

7. **片段缓存** — `cache` 的第一道门是 `controller.perform_caching`，关掉时直接 `yield` 且不写 key；打开时把 `options.slice(:skip_digest)` 交给 `cache_fragment_name`，算出的 key 交给 `fragment_for`，命中就 `read_fragment`、未命中就 `output_buffer.capture(&block)` 再 `write_fragment`。key 的构造全在 `fragment_name_with_digest`：hash 形式的 name 先 `controller.url_for(name).split("://").last` 变成 URL 片段，然后如果当前模板有 `virtual_path`，就拼上 `digest_path_from_template` 算出的模板摘要（模板文件本身也进 key，改模板自动失效）。`skip_digest: true` 只是让 `cache_fragment_name` 原样返回 name，跳过这一步——代价是模板改动不再自动换 key。`cache_if` / `cache_unless` 都只是条件分支，不改变 key 的算法。（[已发布：片段缓存](/posts/actionview-fragment-caching/)）
   源码入口：`actionview/lib/action_view/helpers/cache_helper.rb:176`、`actionview/lib/action_view/helpers/cache_helper.rb:223`、`actionview/lib/action_view/helpers/cache_helper.rb:248`、`actionview/lib/action_view/helpers/cache_helper.rb:267`

## 阅读顺序

依赖是单向的：**1 → 2** 是主干。1 给出"编译产物挂在哪"（`compiled_method_container`），2 给出"产物怎么生成"，先看 1 再看 2，`compile!` 里那句 `mod = view.compiled_method_container` 才不是魔法。**3** 必须排在 2 之后：`Template` 对象是 resolver 产出的，不先知道 `Template` 有 `identifier` / `virtual_path` / `bind_locals` 三个概念，`UnboundTemplate` 那层缓存看不懂在缓存什么。**4** 依赖 2 和 3（渲染就是"找 + 编译 + 调"），但它是唯一能解释 `local_assigns` 与 `view_flow` 的地方，早读也行，只是会反复回翻。**5** 与 1-4 正交，可以随时插读；不过只有读完 1 才会明白为什么 helper 要按 controller 类分模块，而不是按模板分。**6** 依赖 2（要知道 `output_buffer` 是模板方法的第二个参数），其余自成一体。**7** 最后读，它同时用到 4（`output_buffer.capture`）、6（buffer 交换）和 3（`@current_template` 来自 lookup），是前面几章的一次汇合。

一条自检：随便挑一个模板，在 `compile!` 前面插一句 `puts template.method_name`，然后确认这个名字在 `view_context_class.ancestors` 里能找到宿主模块。找不到就说明 1 还没读透；能打印出名字但对不上 `dump` 是不是 `_app_views_*`，就回去看 2 里的 `method_name`——8.1.3 已经不那样命名了。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `actionview/lib/action_view/base.rb` | L159、L249 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/base.rb#L159) |
| `actionview/lib/action_view/rendering.rb` | L59、L82、L127 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/rendering.rb#L59) |
| `actionview/lib/action_view/template.rb` | L271、L424、L449、L506 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/template.rb#L271) |
| `actionview/lib/action_view/lookup_context.rb` | L128 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/lookup_context.rb#L128) |
| `actionview/lib/action_view/path_set.rb` | L45 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/path_set.rb#L45) |
| `actionview/lib/action_view/template/resolver.rb` | L50、L133 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/template/resolver.rb#L50) |
| `actionview/lib/action_view/renderer/template_renderer.rb` | L71 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/renderer/template_renderer.rb#L71) |
| `actionview/lib/action_view/renderer/partial_renderer.rb` | L261 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/renderer/partial_renderer.rb#L261) |
| `actionview/lib/action_view/renderer/collection_renderer.rb` | L112 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/renderer/collection_renderer.rb#L112) |
| `actionview/lib/action_view/helpers.rb` | L30 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/helpers.rb#L30) |
| `actionpack/lib/abstract_controller/helpers.rb` | L198、L218 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionpack/lib/abstract_controller/helpers.rb#L198) |
| `actionview/lib/action_view/buffers.rb` | L21、L72 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/buffers.rb#L21) |
| `actionview/lib/action_view/helpers/capture_helper.rb` | L47 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/helpers/capture_helper.rb#L47) |
| `actionview/lib/action_view/helpers/tag_helper.rb` | L226 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/helpers/tag_helper.rb#L226) |
| `actionview/lib/action_view/helpers/cache_helper.rb` | L176、L223、L248、L267 | [查看](https://github.com/rails/rails/blob/v8.1.3/actionview/lib/action_view/helpers/cache_helper.rb#L176) |

<!-- source-index:end -->
