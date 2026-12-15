---
title: "加密富文本：encrypts :body 挂在模型类上，而不是属性声明上"
date: 2026-12-14 18:00:00 -0600
categories: [rails, internals]
tags: [rails, actiontext, encryption, encrypted-rich-text, rich-text, active-record-encryption]
description: >-
  has_rich_text :body, encrypted: true 只是把关联指向 ActionText::EncryptedRichText；真正的一行是那个类里的
  encrypts :body。于是加密策略、密钥与查询限制都由 ActiveRecord::Encryption 决定，而不是 Action Text。
---

> 素材：`actiontext` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[富文本与 sgid](/posts/actiontext-rich-text/)（RichText 关联）、[Content 的壳](/posts/actiontext-content/)（body 是什么）。

"加密富文本"最容易误解的一点是：**它不是 Action Text 的功能，而是 Active Record 加密的应用**。
`has_rich_text encrypted: true` 只做了一件事——把关联指向另一个子类；加密本身完全在 `EncryptedRichText` 的那一行里。

## TL;DR

- `has_rich_text(name, encrypted: false, ...)`（`attribute.rb:53`）根据 `encrypted` 选类：
  `encrypted ? "ActionText::EncryptedRichText" : "ActionText::RichText"`（`:85`）。
- `EncryptedRichText < RichText`，类体里只有一句 **`encrypts :body`**（`encrypted_rich_text.rb:6-7`）。
- 所以加密由 `ActiveRecord::Encryption` 的密钥、deterministic/non-deterministic 配置决定，Action Text 不参与。
- `ActionText::Encryption`（`lib/action_text/encryption.rb`）只是给**加密相关的迁移/任务**用的辅助：
  RichText 表可能同时有明文与密文行。
- 代价：**密文不能模糊查询**，`body` 的 SQL 侧筛选失效；`to_plain_text` 仍可用（在 Ruby 侧解密后转换）。
- 已存在的明文行不会自动加密——需要加密任务或重写。

<details>
<summary>English</summary>

`encrypted: true` only switches the association's class to `ActionText::EncryptedRichText`, whose entire body is `encrypts :body`. Keys, determinism and query limitations come from Active Record Encryption, not Action Text; plaintext rows are not converted automatically.

</details>

## 一、选类的那一行

```ruby
# actiontext/lib/action_text/attribute.rb:53 / :85
def has_rich_text(name, encrypted: false, strict_loading: strict_loading_by_default, store_if_blank: true)
...
rich_text_class_name = encrypted ? "ActionText::EncryptedRichText" : "ActionText::RichText"
```

源码：`actiontext/lib/action_text/attribute.rb:53`。

`has_rich_text` 生成的是 `has_one :rich_text, class_name: rich_text_class_name, ...`（带 `autosave`、`dependent`）。
所以"加密"在关联层就定型了：**同一个模型的不同富文本属性可以混用加密与明文**（一个 `has_rich_text :notes, encrypted: true`、一个不加密）。

<details markdown="1">
<summary>English</summary>

The macro builds a `has_one` with the chosen class, so encryption is decided per attribute — one model can have both encrypted and plaintext rich text.

</details>

## 二、EncryptedRichText 的全部内容

```ruby
# actiontext/app/models/action_text/encrypted_rich_text.rb:6-7
class EncryptedRichText < RichText
  encrypts :body
```

源码：`actiontext/app/models/action_text/encrypted_rich_text.rb:6-7`。

就这两行（类名 + 一行宏）。但它把整条链路都交给了 `ActiveRecord::Encryption`：

| 关注点 | 归属 |
| --- | --- |
| 密钥（`primary_key`/`deterministic_key`/`key_derivation_salt`） | `config.active_record.encryption` |
| 是否确定性加密 | `encrypts :body, deterministic: true`（默认 false） |
| 序列化器 | `ActiveRecord::Encryption::MessageSerializer` |
| 加密/解密的时机 | 属性写入/读取，与普通加密属性一致 |

因此 **RichText 的 `body` 列在数据库里是密文**——这也解释了为什么"直接查库看不到正文"。

<details markdown="1">
<summary>English</summary>

The subclass adds only `encrypts :body`, delegating keys, determinism and serialisation to Active Record Encryption; accordingly the `body` column holds ciphertext.

</details>

## 三、查询与迁移的代价

| 能力 | 明文 RichText | 加密 RichText |
| --- | --- | --- |
| `body` 精确匹配（确定性加密） | ✅ | 需要 `deterministic: true` |
| `body LIKE '%x%'` | ✅ | ❌（密文无法模糊匹配） |
| `to_plain_text` | ✅ | ✅（Ruby 侧解密后转换） |
| 数据库侧 grep | ✅ | ❌ |

所以**搜索索引必须落库成另一列**（或外部索引），不能在加密列上做 SQL 过滤。

迁移方面，`ActionText::Encryption`（`lib/action_text/encryption.rb`）提供了 `encrypt_rich_texts` / `decrypt_rich_texts` 的封装：
它遍历"可加密的 rich texts"逐个 `encrypt`/`decrypt`，用于"把历史明文行转成密文"这类任务。注意它在事务里跑——
大批量时要分批，否则长事务会锁表。

<details markdown="1">
<summary>English</summary>

Deterministic encryption allows equality but never LIKE; search must be indexed elsewhere. The `Encryption` helper wraps encrypt/decrypt loops for migrating existing rows, and large batches should be chunked to avoid long transactions.

</details>

## 四、验证

```ruby
# encrypted_rich_probe.rb —— bin/rails runner
post = SecretNote.create!(body: "<div>top secret</div>")

puts post.body.class                        # ActionText::RichText（实际是 EncryptedRichText）
puts post.body.class.name                   # "ActionText::EncryptedRichText"
puts post.body.to_plain_text                # "top secret"（Ruby 侧解密）

raw = SecretNote.connection.select_value(
  "SELECT body FROM action_text_rich_texts WHERE record_id = #{post.id}"
)
puts raw.to_s.include?("top secret")        # false（库里是密文）
```

最后一行是"加密是否真的生效"的直接证据：**数据库里看不到明文**。

<details>
<summary>English</summary>

The probe confirms the subclass, that plain text still works in Ruby, and that the column holds ciphertext.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 库里能读到明文 | 没加密（或历史行） | 确认 `encrypted: true`，跑加密任务 |
| `body LIKE` 查不到 | 密文不可模糊匹配 | 建独立搜索列/索引 |
| 解密报错 | 密钥变更/缺失 | 检查 `active_record.encryption` 配置 |
| 加密任务锁表 | 单事务全表 | 分批（`in_batches`） |
| 同一模型另一个富文本没加密 | 逐个属性的选项 | 分别声明 |

<details>
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Plaintext visible in the DB | Not encrypted, or legacy rows | Verify the option and run the task |
| `LIKE` finds nothing | Ciphertext can't be fuzzy matched | Add a search column |
| Decryption errors | Key changed or missing | Check encryption config |
| Encryption task locks the table | One big transaction | Batch it |
| The other rich text isn't encrypted | Per-attribute option | Declare separately |

</details>

## 参考

- `actiontext` 8.1.3：`lib/action_text/attribute.rb`（`has_rich_text` 的 `encrypted:` 分支）、`app/models/action_text/encrypted_rich_text.rb`（`encrypts :body`）、`lib/action_text/encryption.rb`。
- [富文本与 sgid](/posts/actiontext-rich-text/) · [Content 的壳](/posts/actiontext-content/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `attribute.rb` | L53 | [查看](https://github.com/rails/rails/blob/v8.1.3/attribute.rb#L53) |
| `encrypted_rich_text.rb` | L6-L7 | [查看](https://github.com/rails/rails/blob/v8.1.3/encrypted_rich_text.rb#L6-L7) |
| `actiontext/lib/action_text/attribute.rb` | L53 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/lib/action_text/attribute.rb#L53) |
| `actiontext/app/models/action_text/encrypted_rich_text.rb` | L6-L7 | [查看](https://github.com/rails/rails/blob/v8.1.3/actiontext/app/models/action_text/encrypted_rich_text.rb#L6-L7) |

<!-- source-index:end -->
