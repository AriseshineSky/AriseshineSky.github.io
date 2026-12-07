# 17 · 快捷键、主题与终端体验

> 对照 `docs/keybindings.md`、`docs/themes.md`、`docs/terminal-setup.md`、`docs/tmux.md`。
> 这三件事共同决定"用起来顺不顺手"，而且都不需要写代码。

## 1. 快捷键：一切都是命名动作

pi 的按键不是硬编码的，而是"动作 ID → 键位"的映射，所以你能改、也能给默认没绑的动作绑键。

```json
// ~/.pi/agent/keybindings.json
{
  "$schema": "https://pi.dev/schemas/keybindings.schema.json",
  "app.session.resume": ["ctrl+y"],
  "app.session.tree": ["ctrl+shift+t", "f6"],
  "app.session.fork": ["ctrl+shift+y"],
  "app.model.select": ["ctrl+l"],
  "app.thinking.cycle": ["shift+tab"],
  "tui.altScreen.search": ["ctrl+shift+f", "f6"]
}
```

规则几条就够：

- **键位语法**：`ctrl` / `shift` / `alt` / `super` + 键名；键名可以是 `a-z`、`0-9`、`f1`-`f12`、
  `escape`/`enter`/`tab`/`space`/`pageUp`/`pageDown`/方向键，或符号（`` ` ``, `-`, `=`, `[`, `/`…）。
- **一个动作可以绑多个键**（数组）；**空数组 = 禁用**该动作的快捷键。
- 配置值**替换**默认值，不是追加；改完 `/reload` 生效。
- `/hotkeys` 看当前生效的映射——排查"按了没反应"的第一站。
- `super` 需要终端支持 Kitty 键盘协议，否则收不到。

## 2. 值得改的几个动作

默认值其实够用，但下面这些"默认没绑"的动作值得考虑（本机就把 resume 绑到了 `ctrl+y`）：

| 动作 ID | 默认 | 为什么值得绑 |
| --- | --- | --- |
| `app.session.resume` | 无 | 一天里最高频的"回到那个会话" |
| `app.session.tree` | 无 | 在分支间跳转，比 `/tree` 打命令快 |
| `app.session.fork` | 无 | 分叉做实验（配合 L1 手工 sub-agent 流程） |
| `app.editor.external` | `ctrl+g` | 长 prompt 在 `$EDITOR` 里写 |
| `app.thinking.toggle` | `ctrl+t` | 折叠/展开思考块，阅读时省屏幕 |
| `app.clipboard.pasteImage` | `ctrl+v` | macOS 贴文件、其他平台贴图 |

**别动的**：`escape`（中断）、`ctrl+c`（清空/退出）、`ctrl+d`（退出）——肌肉记忆一旦改，
紧急中止会按错。

## 3. 主题：默认 `system` 会跟着终端走

- `system`（默认）从终端的 **16 个 ANSI 色 + 前景/背景**推导调色板，正文保持 ≥ 4.5:1 对比度，
  终端切浅色/深色时会重新取色；终端不报告颜色时退回 ANSI 索引。
- 内置还有 `dark` / `light`；也可以在 `themes/` 放自定义 JSON（主题包里常见）。
- 设置在 `/settings` → Theme，落盘就是 `"theme": "..."`；可以给浅色/深色各配一个。
- 自定义主题**不能叫 `system`**（保留名，会被忽略）。主题同时影响 HTML 导出与 `/export`。
- 装主题最省事的方式是用包（本机就是 `git:github.com/otahontas/pi-coding-agent-catppuccin`）。

## 4. 终端能力的显式覆盖

自动探测在 tmux/SSH/终端复用器后面经常失准，这时用环境变量或 settings 覆盖：

| 现象 | 覆盖 |
| --- | --- |
| 图片不显示 / 显示错乱 | `PI_IMAGE_PROTOCOL=kitty\|iterm2\|none` 或 `terminal.images` |
| 颜色发灰（256 色） | `PI_TRUE_COLOR=1`；screen 需要 `truecolor on` |
| 链接不可点 | `PI_HYPERLINKS=1\|0\|auto` |
| SSH 下 `Alt+x` 被当成 Esc | 调大 `PI_TUI_ESC_TIMEOUT`（默认 SSH 100 ms，本地 10 ms） |
| 复制到远端剪贴板 | `PI_CLIPBOARD_OSC52=1` |
| 终端重启后想恢复会话 | 支持 OSC 7577 的终端会自动拿到 resume 命令 |

一个常见组合（tmux 里跑 pi）：

```bash
export PI_TRUE_COLOR=1
export PI_IMAGE_PROTOCOL=none        # tmux 里插图通常没有意义
export PI_TUI_ESC_TIMEOUT=150
```

## 5. 键位与 tmux 的关系

pi 在 tmux 里跑会遇到两层按键：**tmux 前缀**先截获一部分组合。两条实用规则：

1. 用 `prefix` + 键进入 pi 之后，`ctrl+b` 这类会被 tmux 吃掉——别把 pi 动作绑在 `ctrl+b` 上；
2. 需要频繁在"多个 pi 实例"之间切换时，让 tmux 管窗口、让 pi 管会话：
   一个窗口一个任务，配合 `app.session.resume` 在窗口内找回历史。

`docs/tmux.md` 给了推荐的 tmux 配置（truecolor、focus-events、历史行数），值得直接抄。

## 6. 排版类小设置（提升阅读密度）

| 设置 | 默认 | 建议 |
| --- | --- | --- |
| `outputPad` | `1` | `0` 让输出更紧凑 |
| `editorPaddingX` | `0` | 宽屏可以设 `1` |
| `hideThinkingBlock` | `false` | 长会话里折叠思考，翻记录更快 |
| `markdown.mermaid` | `"streaming"` | 终端不支持就关掉，省重绘 |
| `quietStartup` | `false` | `true` 或 `"header"` 跳过资源清单 |

## 7. 验收与回滚

```bash
/hotkeys                 # 当前映射（改完必看）
/reload                  # 应用 keybindings（也可用于主题）
pi config                # 确认 themes/ 被加载
```

改坏的代价很低：`keybindings.json` 是纯映射，删掉对应条目就回到默认；主题删掉条目就回 `system`。
把它和 `settings.json` 一起放进同步仓库（第 16 篇），换机器时体验就是一致的。

## 8. 练习

1. 把"切模型"和"切思考级别"都绑到单手可达的键上，写出 `keybindings.json` 并说明为什么不选
   `ctrl+p`（默认已被占用）。
2. tmux 里图片不显示、颜色发灰、`Alt` 键失灵，分别对应哪三个变量/settings？
3. 为什么 `system` 主题比固定 `dark` 更适合"白天/晚上都开着终端"的人？
