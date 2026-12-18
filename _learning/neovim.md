---
title: Neovim 高级操作手册
icon: fas fa-keyboard
blurb: 四篇把 Neovim 的内置能力用成批处理工具：空启动为什么不能保存、缓冲区/窗口/文件的分工，`:g` / `:normal` / 宏 / `argdo` / `bufdo` / `cdo` 四层批量编辑，Ex 范围与 `\zs` / submatch 替换，以及 marks、quickfix、LSP、terminal、session 的导航与工作流。
order: 37
group: tools
---

这份专栏不讲插件推荐，只讲**编辑器本身就有的操作**：空 `nvim` 里打完字为什么 `:w` 会报 E32；
`argdo` / `bufdo` / `cdo` 到底各管哪一层；一条 `:g/pat/normal! ...` 怎么替代一堆手动查找替换；
`\zs`、`\ze`、`\=submatch()` 分别适合什么替换场景。每个结论都在 **Neovim 0.12.0** 上跑过，
正文给 `:help` 主题与官方文档 URL，不抄插件配置。

## 版本基线

| 项目 | 值 |
| --- | --- |
| 实测版本 | `NVIM v0.12.0`（2026-12-18，`-u NONE`） |
| `hidden` 默认 | 开启（切换缓冲区时保留未保存的修改） |
| `undofile` 默认 | 关闭（跨会话 undo 需手动开启） |
| `swapfile` 默认 | 开启 |
| `virtualedit` 默认 | 空（块选择超出列需 `virtualedit=block`） |

## 分章

{% assign nv = site.data.neovim %}
{% assign chapters = nv.chapters | sort: "order" %}

| 章 | 标题 | 读完能做到 | 状态 |
| --- | --- | --- | --- |
{% for c in chapters %}| {{ c.order }} | {% if c.post %}[{{ c.title }}]({{ c.post | relative_url }}){% else %}{{ c.title }}{% endif %} | {{ c.goal }} | {% if c.status == "done" %}已写成{% else %}待整理{% endif %} |
{% endfor %}

## 四章分别解决什么

1. **文件与缓冲区**：`nvim` 空启动创建的是没有名字的 buffer，`:w` 没有目标可用；`nvim notes.md`
   一开始就有名字；`:w path` 与 `:saveas path` 的差别；`E13` / `E45` / `E212` / `E21` / `E325`
   逐条修法；`:ls`、`:bd`、`:bw`、`:bunload` 与窗口/标签页的关系。
2. **批量编辑**：先选对迭代层——当前行的 `:g` / `:normal`，整个数组的 `:argdo`，所有缓冲区的
   `:bufdo`，窗口的 `:windo`，quickfix 的 `:cdo` / `:cfdo`；为什么脚本里要用 `:normal!`、`update`
   与 `:s/.../ge`；视觉块 `Ctrl-v` 与宏 `qa` / `@a` 的组合方式。
3. **Ex 与替换**：范围语法、`:s` 的 flags、`\v` / `\zs` / `\ze` / 环视、`\=submatch()` 表达式替换、
   `&` / `:&` / `g&`、`:%!sort -u` 这类外部过滤器，以及如何用 `inccommand` 与 `n` flag 先预览再落盘。
4. **导航与工作流**：marks 与 jump list、寄存器的分类与 `"=` / `"_`、quickfix 与 `:make`、
   内置 LSP 的命令和默认映射、`:terminal` 与 `Ctrl-\ Ctrl-n`、undo tree 与 `:mksession`，以及
   `--startuptime` / `:profile` / `:verbose` 三种排查方式。

## 怎么读

- 只想解决"空 nvim 怎么保存、保存报错怎么修"：读第 1 章。
- 要一次改几十个文件 / 删除匹配行 / 批量加后缀：先读第 2 章的四层模型，再按需查表。
- 正则替换写不对、需要捕获组或只替换匹配的一部分：读第 3 章。
- 想把日常跳转、LSP 与终端串起来：读第 4 章。

## 怎么加一篇

和第 [Vite 从入门到精通](/learning/vite/) 专栏是同一套机制：

1. **登记** —— `_data/neovim.yml` 的 `chapters` 里把对应章节 `status` 改 `done`、填 `post: /posts/<slug>/`。
2. **写文章** —— 照 [`docs/bilingual-post-template.md`](https://github.com/AriseshineSky/AriseshineSky.github.io/blob/master/docs/bilingual-post-template.md)
   写 `_posts/YYYY-MM-DD-<slug>.md`，`categories: [neovim, <topic>]`，topic 见 `_data/columns.yml` 的 `neovim` 段。

引官方文档给 **URL + 访问日期**，不写行号；手册页本身以 `:help <topic>` 为准。

## 相关专栏

- [Pi 学习笔记](/learning/pi/) —— 同一组工具里的另一件：把 agent 用成系统。
- [Git 原理与实战](/learning/git/) —— 批量改完之后用 `git diff` / `reflog` 验证与回滚。
- [工具链与环境](/categories/tooling/) —— shell、容器与本地环境的其它工具文章。
