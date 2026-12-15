---
title: "附件替换：sgid 怎样变回对象，以及四种兜底"
date: 2026-12-14 16:35:00 -0600
categories: [rails, internals]
tags: [rails, actiontext, attachable, sgid, globalid, attachment, fallback]
description: >-
  Content#attachables 逐个节点调 Attachable.from_node，而它是四级回退：sgid → ContentAttachment →
  RemoteImage → MissingAttachable。理解这四级，才知道"附件消失"与"附件类型不认识"是两种不同的失败。
---

> 素材：`actiontext` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[Content 的壳](/posts/actiontext-content/)（fragment 与 attachables）、[富文本与 sgid](/posts/actiontext-rich-text/)（为什么要 sgid）。

HTML 里的附件只是一个空标签：`<action-text-attachment sgid="...">`。它凭什么变回 `User` 或 `ActiveStorage::Blob`？
答案是一段**四级回退**的判断，而每一级对应一种真实场景——搞清顺序，就知道附件渲染为空是"签名失效"还是"类型不支持"。

## TL;DR

- 入口是 `Content#attachables`（`actiontext/lib/action_text/content.rb:87`）：对每个 `<action-text-attachment>` 节点调 `Attachable.from_node`。
- `from_node`（`actiontext/lib/action_text/attachable.rb:31`）按顺序试四种：
  1. **`sgid` 解析**（`from_attachable_sgid` → `GlobalID::Locator.locate_signed`）；
  2. **`ActionText::Attachables::ContentAttachment`**（纯 HTML 内容附件）；
  3. **`ActionText::Attachables::RemoteImage`**（外链图片）；
  4. **`MissingAttachable`**（占位对象，带 sgid，渲染成"附件已删除"）。
- `sgid` 解析失败会 `rescue ActiveRecord::RecordNotFound` 返回 nil，于是落到下一级——**不抛错**。
- `attachable_sgid`（`:79`）由 `Attachable` 的类方法生成，走的是 GlobalID 的 signed locator（`LOCATOR_NAME`）。
- `Attachment.from_node`（`actiontext/lib/action_text/attachment.rb:31`）是另一层：它构造的是"附件包装对象"（带 caption/filename 等属性），`Attachable` 才是被引用的记录。

<details markdown="1">
<summary>English</summary>

`Content#attachables` asks `Attachable.from_node` for each attachment node, which tries four things in order: signed GlobalID resolution, an HTML `ContentAttachment`, a `RemoteImage`, then a `MissingAttachable` placeholder. A missing record is rescued into nil and falls through, so failures degrade rather than raise. `Attachment.from_node` wraps the node's attributes; `Attachable` is the referenced record itself.

</details>

## 一、四级回退

```ruby
# actiontext/lib/action_text/attachable.rb:31-42
def from_node(node)
  if attachable = attachable_from_sgid(node["sgid"])
    attachable
  elsif attachable = ActionText::Attachables::ContentAttachment.from_node(node)
    attachable
  elsif attachable = ActionText::Attachables::RemoteImage.from_node(node)
    attachable
  else
    ActionText::Attachables::MissingAttachable.new(node["sgid"])
  end
end
```

源码：`actiontext/lib/action_text/attachable.rb:31-42`。

| 顺序 | 尝试 | 命中条件 | 失败后果 |
| --- | --- | --- | --- |
| 1 | sgid → 记录 | 签名有效且记录存在 | 静默返回 nil，继续 |
| 2 | 内容附件 | 节点里有 `content` 属性 | 继续 |
| 3 | 远程图片 | 节点里有 `url` 且非 sgid | 继续 |
| 4 | 占位 | 以上都不是 | 渲染"缺失"partial |

第 1 步的 rescue 很关键：

```ruby
# :55-60
def attachable_from_sgid(sgid)
  from_attachable_sgid(sgid)
rescue ActiveRecord::RecordNotFound
  nil
end
```

源码：`actiontext/lib/action_text/attachable.rb:55-60`。

所以**记录被删除**不会让整段正文报错，只是这个附件变成占位。这也解释了为什么"附件显示为已删除"而不是 500。

<details markdown="1">
<summary>English</summary>

Four attempts: sgid lookup (rescuing a missing record into nil), an inline content attachment, a remote image, and finally a placeholder. A deleted record therefore degrades to the placeholder instead of raising.

</details>

## 二、sgid 怎么解

```ruby
# :43-48
def from_attachable_sgid(sgid, options = {})
  method = sgid.is_a?(Array) ? :locate_many_signed : :locate_signed
  record = GlobalID::Locator.public_send(method, sgid, options.merge(for: LOCATOR_NAME))
  record || raise(ActiveRecord::RecordNotFound)
end
```

源码：`actiontext/lib/action_text/attachable.rb:43-48`。

三个细节：

1. **支持数组**（`locate_many_signed`）：一次解析多个附件，避免 N 次查询；
2. **`for: LOCATOR_NAME`**：把 locator 的用途限定为 Action Text（防止同一个 sgid 被别处复用时的歧义）；
3. **`record || raise`**：没找到就抛 `RecordNotFound`，由上层 rescue 成 nil。

`attachable_sgid`（`:79`）生成时同样带 `for:`，所以"生成"与"解析"两边必须用同一个 locator——这是**跨版本升级时最容易踩的一处**。

<details markdown="1">
<summary>English</summary>

Signed lookup supports arrays, scopes the locator to Action Text via `for:`, and raises when nothing is found. Generation and parsing must share the locator name.

</details>

## 三、Attachment 与 Attachable 的区别

| 对象 | 是什么 | 谁用 |
| --- | --- | --- |
| `ActionText::Attachment` | 节点属性的包装（caption、filename、sgid、content-type） | 渲染 partial、`render_attachments` |
| `ActionText::Attachable` | 被引用的**记录**（User、Blob…） | 业务逻辑、权限检查 |

```ruby
# attachment.rb:31 / :45
def from_node(node, attachable = nil)
def from_attributes(attributes, attachable = nil)
```

`Attachment.from_node` 会把节点上的 `caption`/`filename`/`sgid` 读进包装对象，并把 `attachable` 挂上去。
所以"改 caption"改的是 Attachment，不影响记录本身——这也是为什么同一个 blob 在两处正文里可以有不同 caption。

<details markdown="1">
<summary>English</summary>

`Attachment` wraps node attributes (caption, filename, sgid) and holds the `Attachable`; editing a caption changes the wrapper, not the record.

</details>

## 四、验证

```ruby
# attachable_probe.rb —— bin/rails runner
user = User.create!(name: "x")
html = %(<div><action-text-attachment sgid="#{user.attachable_sgid}"></action-text-attachment></div>)
c = ActionText::Content.new(html)

puts c.attachables.map(&:class).inspect        # [User]
puts c.attachables.first.name

# 删除记录后变成占位
user.destroy
c2 = ActionText::Content.new(html)
puts c2.attachables.map(&:class).inspect        # [ActionText::Attachables::MissingAttachable]

# 非 sgid 的附件（内容附件）
c3 = ActionText::Content.new(%(<action-text-attachment content="<b>hi</b>"></action-text-attachment>))
puts c3.attachables.map(&:class).inspect        # [ActionText::Attachables::ContentAttachment]
```

三段输出对应三级回退：**正常解析 / 记录消失后的占位 / 内容附件**。

<details markdown="1">
<summary>English</summary>

The probe shows a normal resolution, the placeholder after deletion, and the content-attachment branch.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 附件显示"已删除" | 记录被删或 sgid 失效 | 检查签名密钥轮换与删除策略 |
| 附件报 500 | 绕过了 rescue（自定义解析） | 用 `Attachable.from_node`，别自己 locate |
| 外链图片不显示 | 节点没有 `url` 或走错分支 | 检查生成的标签属性 |
| 升级后旧附件全失效 | locator `for:` 变了 | 保持 `LOCATOR_NAME` 一致 |
| 多个附件查询慢 | 逐个解析 | 一次传数组用 `locate_many_signed` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| "Deleted" attachments | Record removed or invalid sgid | Check key rotation and deletes |
| 500 on attachments | A custom resolution bypassed the rescue | Use `Attachable.from_node` |
| Remote images missing | Node lacks `url` | Inspect the generated tag |
| Everything breaks after upgrade | Locator `for:` changed | Keep `LOCATOR_NAME` stable |
| Slow multi-attachment parses | One-by-one lookup | Pass an array |

</details>

## 参考

- `actiontext` 8.1.3：`lib/action_text/attachable.rb`（`from_node`、`from_attachable_sgid`、`attachable_sgid`）、`lib/action_text/attachment.rb`（`from_node`、`from_attributes`）、`lib/action_text/attachables/{content_attachment,remote_image,missing_attachable}.rb`。
- [Content 的壳](/posts/actiontext-content/) · [富文本与 sgid](/posts/actiontext-rich-text/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `actiontext/lib/action_text/content.rb` | L87 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/content.rb#L87) |
| `actiontext/lib/action_text/attachable.rb` | L31 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/attachable.rb#L31) |
| `actiontext/lib/action_text/attachable.rb` | L31-L42 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/attachable.rb#L31-L42) |
| `actiontext/lib/action_text/attachable.rb` | L43-L48 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/attachable.rb#L43-L48) |
| `actiontext/lib/action_text/attachable.rb` | L55-L60 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/attachable.rb#L55-L60) |
| `actiontext/lib/action_text/attachment.rb` | L31 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/attachment.rb#L31) |

<!-- source-index:end -->
