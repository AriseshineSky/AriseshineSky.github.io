# Sky's Notes

个人技术博客：<https://kakeyaconjecture.top>

主要记录 GitLab 架构、Ruby / Rails、Sidekiq、CRuby GC、内存与分配器、Linux 系统与工程实践相关内容。

## 技术栈

- **Jekyll 4.4** + **Chirpy** 主题（`jekyll-theme-chirpy ~> 7.5`）
- **GitHub Actions** 构建并部署到 GitHub Pages
- **Ruby 3.3.8**（本地，见 `.ruby-version`）；CI 使用 3.4
- 评论系统：giscus

## 本地开发

```bash
bundle install          # 首次或 Gemfile 变化后运行
bundle exec jekyll s -l # http://127.0.0.1:4000，带 LiveReload
```

也可以使用脚本：

```bash
bash tools/run.sh              # 监听 127.0.0.1:4000
bash tools/run.sh -H 0.0.0.0   # 监听所有网卡
bash tools/run.sh -p           # 生产模式（JEKYLL_ENV=production）
```

## 构建与测试

```bash
bundle exec jekyll b   # 构建到 _site/
bash tools/test.sh     # 生产构建 + html-proofer（禁用外链检查）
```

## 仓库结构

| 路径 | 内容 |
| --- | --- |
| `_config.yml` | 站点配置（标题、域名、社交链接、评论、集合等） |
| `_posts/` | 已发布文章，文件名格式 `YYYY-MM-DD-title.md` |
| `_tabs/` | 顶部导航页面（关于、归档、分类、标签、学习专题等） |
| `_learning/` | 各学习专栏的索引页 |
| `_data/` | 站点 YAML 数据（作者、联系、分享、演讲与专栏登记等） |
| `_plugins/` | 自定义 Jekyll 插件（旧 URL 跳转、文章更新日期等） |
| `assets/` | 图片、样式与静态资源 |
| `tools/` | 本地运行、测试与源码索引生成脚本 |
| `*-notes/` | 学习专题的源笔记与实验代码 |
| `_site/` | 构建产物（自动生成，不手动修改） |

## 文章约定

- 文章放在 `_posts/`，使用 `YYYY-MM-DD-title.md` 命名；布局、目录与评论等由 `_config.yml` 的 defaults 提供。
- 引用真实源码时，正文使用纯文本 ``path:line``，文首注明精确版本或 commit，文末用 `tools/source_index.py` 生成固定 permalink 的「源码索引」表。
- 部分专栏采用中文正文 + 每节末尾 `<details><summary>English</summary>` 英文折叠对照。

## 专题

- **Rails 源码**：Action Pack、Active Record、Active Job、Railties 等
- **Ruby 与运行时**：CRuby GC、Fiber / Thread、Ractor、线程安全
- **Sidekiq**：架构、可靠性、内存与队列取证
- **系统与性能**：jemalloc、glibc malloc、Linux 内存与 cgroup
- **工程与阅读笔记**：GitLab、分布式、编译器、CSAPP、CMU 15-445 等

完整专栏入口见 <https://kakeyaconjecture.top/learning/>。

## 主题与许可

- 站点使用 [Chirpy](https://github.com/cotes2020/jekyll-theme-chirpy) 主题。
- 主题与代码的许可信息见仓库中的 [LICENSE](./LICENSE)。
- 除另有说明外，本站文章采用 [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) 许可协议。

## 联系

- GitHub：[AriseshineSky](https://github.com/AriseshineSky)
- Email：[newkbsky@gmail.com](mailto:newkbsky@gmail.com)
