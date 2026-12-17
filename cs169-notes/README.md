# UC Berkeley CS169：软件工程课程笔记

UC Berkeley **CS169A: Introduction to Software Engineering**（2026 秋季）的中文学习笔记。教材是 Armando Fox 与 David Patterson 的 [*Engineering Software as a Service: An Agile Approach Using Cloud Computing*](https://saasbook.info/)（2nd ed.）。目标是把 12 章压成可复习的一页：这一章在生命周期的哪一段、解决什么问题、代码长什么样、坑在哪里。

- 课程站：[cs169.org/fa26](https://cs169.org/fa26/)
- 教材分章 PDF（官方免费）：[cs169.org/fa26/textbook](https://cs169.org/fa26/textbook/)
- 在线版 beta：[e.saasbook.info](https://e.saasbook.info/)

## 这些笔记的来源

笔记以教材 **12 章 PDF** 为骨架，逐章对照写成：

- 小节号、代码示例、调研数字和结论都尽量回指教材；教材没写而结论需要成立的地方，用 Ruby/Rails/RSpec 的标准行为补足；
- 代码块按教材原意重排，修正了 PDF 抽取造成的断行与空格错位，保证可以照抄运行；
- 课程结构（12 modules、11 个 CHIPS、CHIP 10.5 三个 iteration、5 次 quiz）来自课程站与公开 syllabus，不编造未公开的作业、评分细节或教师原话；
- **没有做视频逐字转写**：Kaltura 录像需要 Berkeley 身份。笔记按教材与模块页的章节结构组织，不假装复述课堂原话。

第 6 章（JavaScript）的教材仍是 beta 稿，章节号后续可能移动。

## 目录

| 文档 | 内容 |
|------|------|
| [01-saas-agile-cloud.md](./01-saas-agile-cloud.md) | Plan-and-Document vs Agile/XP、HealthCare.gov、verification/validation、SaaS/SOA、云的成本结构、beautiful vs legacy code |
| [02-ruby.md](./02-ruby.md) | 学新语言的清单、结对编程、Ruby 对象模型与 accessor、诗歌模式、block/Enumerable、duck typing、gem 与 Bundler |
| [03-rest-http-api.md](./03-rest-http-api.md) | 客户端-服务器、HTTP 路由、SOA/微服务、REST 资源与 CRUDI、状态码、JSON API、curl 调试 |
| [04-rails-mvc.md](./04-rails-mvc.md) | MVC 三角、Active Record 约定与迁移、七条 REST 路由、控制器/ERB/layout、表单与 strong parameters、TIDE 调试 |
| [05-rails-advanced.md](./05-rails-advanced.md) | partial/validation/before-filter、OmniAuth 第三方登录、外键与关联方法、through 关联、嵌套路由 |
| [06-javascript-client.md](./06-javascript-client.md) | npm/构建工具、ECMAScript 基础、DOM 与事件、闭包/Promise/async、AJAX（fetch/XHR）、客户端架构、Jasmine 测试 |
| [07-bdd-user-stories.md](./07-bdd-user-stories.md) | BDD、Connextra 故事、SMART、lo-fi 草图与 storyboard、points/velocity/planning poker、Cucumber 与 Gherkin |
| [08-tdd-rspec.md](./08-tdd-rspec.md) | Red–Green–Refactor、FIRST、AAA、RSpec、double/stub/mock、fixtures/factories、覆盖率与 70-20-10 |
| [09-legacy-refactoring.md](./09-legacy-refactoring.md) | legacy 的定义、探索代码库、characterization test、注释与 commit、reek/flog 与 SOFA、seam、持续重构 |
| [10-agile-teams.md](./10-agile-teams.md) | two-pizza team、Scrum/XP 实践、velocity 与可持续节奏、回顾会、分支/PR/rebase、CI 与 staging、五 R |
| [11-design-patterns.md](./11-design-patterns.md) | 模式的代价（viscosity/immobility/repetition/complexity）、SOLID、Extract Class、Template Method/Strategy/Decorator、DIP、Observer、何时不该用模式 |
| [12-devops.md](./12-devops.md) | PaaS/IaaS、操作指标、三层扩容、缓存与索引、N+1、CI/CD 与环境、feature flag、回滚、应用层安全、监控 |
| [appendix-rspec-keywords.md](./appendix-rspec-keywords.md) | `describe`/`let`/`it`/`double` 的谱系：BDD、xUnit、Meszaros 替身分类；RSpec 三个 gem 的分工；Rails 里 Minitest 与 `rspec-rails` 的约定边界 |

## 按学习目标走的路线

1. **补工程方法**：01 → 07 → 08 → 09 → 10。敏捷、需求、测试、重构、团队一条线；Rails 细节可跳。
2. **搭一个真服务**：01 → 03 → 04 → 05 → 06 → 12。从 HTTP/REST 到 Rails，再到部署与安全清单。
3. **接手遗留系统**：09 → 08 → 11。先用表征测试建立 ground truth，再重构，最后才谈模式。
4. **做团队项目**：07 → 10 → 08。故事、估点、迭代节奏与测试纪律先立起来，再进项目。

## 常用命令（本专栏各章验证时用的同一套）

```bash
# Rails 应用
bundle install
bin/rails db:migrate
bin/rails server
bin/rails console

# 测试
bundle exec rspec                    # 全部
bundle exec rspec spec/models        # 只跑模型
bundle exec cucumber                 # 验收测试

# API 调试
curl -i -H "Accept: application/json" http://localhost:3000/movies
```

## 相关

- 专栏导航页：[UC Berkeley CS169 · 软件工程](/learning/cs169/)
- 博客导读：[从需求到部署的软件工程闭环](/posts/cs169-software-engineering-notes/)
- 另一门工程课：[jyy 操作系统原理 2026](/learning/jyy-os/)
- 真实大型 Rails 代码库：[GitLab 学习笔记](/learning/gitlab/)
