---
title: Rails 启动与装配研究
icon: fas fa-play-circle
blurb: 从 `bin/rails` 到第一个请求：initializer 排序、`Rails::Application` 与 Engine 的装配、Zeitwerk 自动加载、executor/reloader，全部对着 railties 8.1.3 的行号核对。
order: 6
group: rails
---

railties 是 Rails 自己的启动器。它不实现 ORM、不实现 HTTP，只负责回答一个问题：**这些东西按什么顺序被创建、被配置、被挂到 Rack 上**。一份 `bin/rails server` 背后发生的全部事情——识别 APP_PATH、`Bundler.require`、把 `Rails::Application` 的子类推出来、跑几百个 initializer、把 Zeitwerk 的 loader `setup`、把 `ActionDispatch::Executor` 压进中间件栈——代码都在这个 gem 里。想知道 `ActiveRecord::Base.connection` 到底哪一刻可用，只能在这里找答案。

它和 bundler / rack / zeitwerk 是三段接口关系。bundler 归 `config/boot.rb`（railties 只负责生成那三行模板），rack 归 `Rails::Engine#call` 加一层中间件栈（railties 决定 Executor、Reloader 插在第几个位置），zeitwerk 在 railties 眼里只是两个 `Zeitwerk::Loader` 实例（`main` 和 `once`），配置时机由 initializer 决定。三者都不属于 railties，但 railties 是唯一同时知道它们在启动序列里位置的地方。

所以读 Rails 要先读它：任何"这段代码假设应用已经初始化好了"的注释，答案都在 initializer 的名字、分组和 `before:` / `after:` 里。不读它，ActiveRecord 的连接池、ActionPack 的 `to_prepare`、第三方 gem 的 `initializer :xxx, after: :load_config_initializers` 全是黑盒。

读法上有一个判断：不要顺着 760 行的 `engine.rb` 从上往下读。按"一次 boot 的时间轴"读，每遇到一段逻辑就去 `initializers` 里找它的名字，再用 tsort 依赖把顺序还原；行号只在需要确认"这行是不是我想的那个方法"时才查。

对照版本：**Rails 8.1.3**，gem 路径 `~/.rbenv/versions/3.3.8/lib/ruby/gems/3.3.0/gems/railties-8.1.3`。下文 `path:line` 都相对该 gem 根目录，行号以此版本为准。

## 分章

1. **`bin/rails` 到 `config/application.rb`** — binstub 第一行把 `APP_PATH` 算成 `config/application`，`rails/cli.rb` 先试 `AppLoader.exec_app`（把自己 `exec` 成应用目录里真正的 binstub），转交不了才进 `Rails::Command` 按 `*_command.rb` 命名约定在 `$LOAD_PATH` 里 `require` 命令类，`find_by_namespace` 命中就 `perform`，命不中就整条命令落到 rake 上。这一段是所有命令的公共入口，也是唯一能解释"为什么在子目录里也能跑 `rails s`"的地方。（[已发布：bin/rails 做了什么](/posts/railties-bin-rails-command/)）
   源码入口：`railties/lib/rails/generators/rails/app/templates/bin/rails.tt:1`、`railties/lib/rails/cli.rb:7`、`railties/lib/rails/app_loader.rb:53`、`railties/lib/rails/command.rb:61`

2. **`Rails::Application#initialize!` 与 initializer 系统** — `initialize!` 只做四件事：拒绝重复初始化、`run_initializers(group, self)`、置 `@initialized`、返回 self；而 initializer 全集是 `Bootstrap` + 每个 railtie 自己的 + `Finisher` 三段拼起来的，`run_initializers` 用 TSort 拓扑排序遍历，`before:` / `after:` 只是往 `Collection` 的边表里各加一条边。两个坑：`@ran` 让 initializer 在一个进程里只跑一次（第一次 `initialize!(:_)` 就定格，之后再 `initialize!` 只是把 `@initialized` 置真），`group: :all` 的 initializer 在任何 group 下都会命中。（[已发布：Rails 怎么启动](/posts/rails-boot-initializers/)）
   源码入口：`railties/lib/rails/application.rb:440`、`railties/lib/rails/application.rb:447`、`railties/lib/rails/initializable.rb:100`、`railties/lib/rails/initializable.rb:63`

3. **`config.*` 的落点** — 绝大多数 `config.foo` 是 `Application::Configuration` 上的 `attr_accessor`，默认值全部在 `initialize` 里逐行硬写，`load_defaults` 只是再覆盖一遍；`config.x.anything` 走 `Custom#method_missing`：带 `=` 存 hash，不带就取或懒建一个 `OrderedOptions`。判断：`config.x` 没有 schema，拼错既不报错也不警告，所以不该拿它装关键配置。（[已发布：config.foo 的三种落点](/posts/railties-config-landing-points/)）
   源码入口：`railties/lib/rails/application/configuration.rb:71`、`railties/lib/rails/application/configuration.rb:625`、`railties/lib/rails/application.rb:453`、`railties/lib/rails/engine.rb:552`

4. **`Rails::Engine`** — Engine 就是"多带一批 initializer 的 Railtie"：`initializer` 注册在类上，宿主 boot 时由 `railties_initializers` 把每个 railtie 的 initializer 插进同一条链，所以 `before: :bootstrap_hook`、`after: :set_eager_load_paths` 这种名字是跨 gem 的插槽，不是本地顺序。gem 里的 `engine.rb` 通常只做三件事：把 paths 挂上（`set_autoload_paths` 等）、把 `config/routes.rb` 和 `routes` 塞进 `app.routes_reloader`、最后用 `:engines_blank_point` 标一个"所有 engine 的 initializer 都跑完了"的空位。（[已发布：Engine](/posts/railties-engine/)）
   源码入口：`railties/lib/rails/engine.rb:439`、`railties/lib/rails/engine.rb:577`、`railties/lib/rails/engine.rb:594`、`railties/lib/rails/engine.rb:655`

5. **Zeitwerk** — `Rails::Autoloaders` 在 `Rails::Application#initialize` 里就把两个 loader new 出来（`main` 带 `tag = "rails.main"`，`once` 带 `rails.once`），`once` 在 bootstrap 段的 `:setup_once_autoloader` 就 `setup`，这样 initializer 里就能用 autoload_once 路径下的常量；`main` 要等到 finisher 段的 `:setup_main_autoloader`，把 `autoload_paths` 逐个 `push_dir` 之后才 `setup`。eager_load 是单独一个 initializer（受 `config.eager_load` 管），`config.to_prepare_blocks` 则被搬进 `app.reloader.to_prepare`，在 `:run_prepare_callbacks` 里第一次执行。（[已发布：两个 Zeitwerk loader](/posts/railties-zeitwerk-autoloaders/)）
   源码入口：`railties/lib/rails/autoloaders.rb:22`、`railties/lib/rails/application/finisher.rb:17`、`railties/lib/rails/application/finisher.rb:64`、`railties/lib/rails/application/finisher.rb:76`

6. **executor 与 reloader** — `Rails.application.executor` 是 boot 时 new 的一个 `ActiveSupport::Executor` 匿名子类（reloader 同法，并且 `reloader.executor = executor`），但真正把 state 包到请求上的不是它自己，而是默认中间件栈里的 `ActionDispatch::Executor`：位置在 `Rack::Lock` 之后、`ServerTiming`/`Logger` 之前，也就是除了极少数前置中间件之外全在 executor 里跑。reloader 更严格，只有 `config.reloading_enabled?` 才把 `ActionDispatch::Reloader` 压栈；`:configure_executor_for_concurrency` 则决定要不要再加 `InterlockHook` 或 `MonitorHook`。（[已发布：executor 与 reloader](/posts/railties-executor-reloader/)）
   源码入口：`railties/lib/rails/application.rb:120`、`railties/lib/rails/application/default_middleware_stack.rb:49`、`railties/lib/rails/application/default_middleware_stack.rb:70`、`railties/lib/rails/application/finisher.rb:120`

7. **`Rails::Command` / generators** — 命令侧是 Thor：`Rails::Command::Base < Thor`，任何一个子类被继承就自动进 `Rails::Command.subclasses`，所以 `find_by_namespace` 查的就是这张注册表。`rails g` 是 `GenerateCommand#perform`：先 `boot_application!`（这会真的把应用初始化起来）+ `load_generators`，再把剩余 argv 交给 `Rails::Generators.invoke`。generator 侧换了基类：`Rails::Generators::Base < Thor::Group`，语义从"派发子命令"变成"按声明顺序一次跑完所有步骤"，这也是为什么 generator 里写 `say`/`create_file` 不需要 `no_commands`。（[已发布：Generators](/posts/railties-generators/)）
   源码入口：`railties/lib/rails/command/base.rb:12`、`railties/lib/rails/command/base.rb:57`、`railties/lib/rails/generators/base.rb:17`、`railties/lib/rails/commands/generate/generate_command.rb:26`

8. **启动时序总表** — 把 1-7 压成一条时间轴：binstub 算 `APP_PATH` → `config/boot.rb` 的 `bundler/setup` → `config/application.rb` 定义子类（`inherited` 里设 `Rails.app_class`、把 `lib` 塞进 `$LOAD_PATH`、跑 `before_configuration` 钩子）→ 命令层 `require APP_PATH` → `config/environment.rb` 的 `initialize!` → bootstrap 段 → 各 railtie 段（load_path、autoload_paths、`config/initializers`、routes、engines_blank_point）→ finisher 段（main autoloader、middleware stack、to_prepare、eager_load、`after_initialize`）。`rails s` 与 `rails runner` 的差异出现在最后一格：server 命令只 `require APP_PATH`，真正 boot 交给 config.ru 里的 `require_relative "config/environment"` + `run Rails.application`，让 Rackup 先定好环境（模板还会补一句 `Rails.application.load_server`）；runner 自己 `boot_application!`，然后用 `Rails.application.executor.wrap` 把要执行的代码包住（`--skip-executor` 可以关掉），所以 runner 里的 `ActiveRecord` 连接与 `to_prepare` 回调时序和请求内一致。（[已发布：启动时序总表](/posts/railties-boot-timeline/)）
   源码入口：`railties/lib/rails/commands/server/server_command.rb:139`、`railties/lib/rails/commands/runner/runner_command.rb:30`、`railties/lib/rails/commands/runner/runner_command.rb:70`、`railties/lib/rails/command/actions.rb:27`

## 阅读顺序

依赖是单向的：**1 → 2** 是主干，1 给你入口（APP_PATH、命令查找），2 给你排序机制（tsort、三段拼接、group）。**3** 只依赖 2（config 在 initializer 里被读），可以插在 2 后面单独看。**4** 是 2 的多实例版本——Engine 没有新机制，只是多份 initializer 共享一条链，先看懂 2 再看 4，`engines_blank_point` 才有意义。**5** 由 2 的 bootstrap / finisher 两段驱动，也依赖 4（`autoload_paths` 大半是 engine 塞进来的），顺序上必须在 4 之后。**6** 依赖 5（reloader 要能 unload 才谈得上 reload）和 4（中间件栈是 engine 的 `app_middleware` 拼出来的）。**7** 只需要 1，可以随时跳读，但读完 7 会反过来解释 1 里 `invoke_rake` 那条兜底路径。**8** 最后读，读完再回头扫一遍 2 的 initializer 名字，看能不能把时间轴背出来。

一条自检命令，读完 2 之后就该跑得动，输出就是 8 章里反复出现的那些名字：

```bash
bin/rails runner 'puts Rails.application.initializers.map(&:name)'
```

排不出来就说明 2 还没读透；能排出来但对不上 4 里的 engine initializer 位置，就回去看 4。

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（Rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 引用位置 | 源码 |
| --- | --- | --- |
| `railties/lib/rails/cli.rb` | L7 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/cli.rb#L7) |
| `railties/lib/rails/app_loader.rb` | L53 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/app_loader.rb#L53) |
| `railties/lib/rails/command.rb` | L61 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/command.rb#L61) |
| `railties/lib/rails/application.rb` | L120、L440、L447、L453 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application.rb#L120) |
| `railties/lib/rails/initializable.rb` | L63、L100 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/initializable.rb#L63) |
| `railties/lib/rails/application/configuration.rb` | L71、L625 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/configuration.rb#L71) |
| `railties/lib/rails/engine.rb` | L439、L552、L577、L594、L655 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/engine.rb#L439) |
| `railties/lib/rails/autoloaders.rb` | L22 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/autoloaders.rb#L22) |
| `railties/lib/rails/application/finisher.rb` | L17、L64、L76、L120 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/finisher.rb#L17) |
| `railties/lib/rails/application/default_middleware_stack.rb` | L49、L70 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/application/default_middleware_stack.rb#L49) |
| `railties/lib/rails/command/base.rb` | L12、L57 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/command/base.rb#L12) |
| `railties/lib/rails/generators/base.rb` | L17 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/generators/base.rb#L17) |
| `railties/lib/rails/commands/generate/generate_command.rb` | L26 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/commands/generate/generate_command.rb#L26) |
| `railties/lib/rails/commands/server/server_command.rb` | L139 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/commands/server/server_command.rb#L139) |
| `railties/lib/rails/commands/runner/runner_command.rb` | L30、L70 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/commands/runner/runner_command.rb#L30) |
| `railties/lib/rails/command/actions.rb` | L27 | [查看](https://github.com/rails/rails/blob/v8.1.3/railties/lib/rails/command/actions.rb#L27) |

<!-- source-index:end -->
