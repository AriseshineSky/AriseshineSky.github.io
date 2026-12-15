---
title: "has_one_attached 宏生成了什么：3 个方法、2 个关联、1 个 scope、2 个回调"
date: 2026-12-14 17:55:00 -0600
categories: [rails, internals]
tags: [rails, activestorage, has-one-attached, reflection, callbacks, preload, attachment-changes]
description: >-
  has_one_attached 不是魔法：它 class_eval 出 reader/writer、建两个 has_one 关联、加一个 with_attached_ 预加载 scope，
  再用 after_save 存 attachment、after_commit 才上传。理解这四块，就能解释"附件什么时候真的上传"。
---

> 素材：`activestorage` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[三张表与直传](/posts/activestorage-blob-attachment-variant/)（数据形状）、[路由与清理](/posts/activestorage-routes-cleanup/)（dependent 与 purge）。

`has_one_attached :avatar` 一行声明，背后是 **`class_eval` 拼出来的代码 + 两个关联 + 一个 scope + 两个回调 + 一条 reflection**。
其中最容易被误解的是"上传到底发生在哪一刻"——答案不是赋值时，而是**提交之后**。

## TL;DR

- `has_one_attached`（`activestorage/lib/active_storage/attached/model.rb:108`）用 `generated_association_methods.class_eval` 定义两个方法：`avatar`（懒建 `Attached::One`）、`avatar=`（**只记一条 change**，不碰存储）。
- 建两个关联：`has_one :avatar_attachment`（`where(name:)`）与 `has_one :avatar_blob through:`。
- 加 `scope :with_attached_avatar`：预加载 attachment + blob（`track_variants` 时连变体一起）。
- 两个回调：**`after_save` 保存 change**（写 `active_storage_attachments` 行），**`after_commit(on: create/update)` 才上传**（`change.upload`）。
- `change` 有三种：`CreateOne`（赋值）、`DeleteOne`（赋 nil/空串）、`CreateMany`（`has_many_attached`）。
- 最后 `ActiveRecord::Reflection.create(:has_one_attached, ...)`——所以它能被 `reflect_on_all_attachments` 之类 API 枚举。

<details>
<summary>English</summary>

`has_one_attached` class-evals a reader and a writer that only record a change object, defines two associations (`*_attachment` scoped by name, and `*_blob` through it), adds a `with_attached_*` preload scope, and registers two callbacks: `after_save` persists the change, `after_commit` performs the upload. Finally it creates an ActiveRecord reflection so attachments are enumerable.

</details>

## 一、两个方法：读是懒建，写是记账

```ruby
# activestorage/lib/active_storage/attached/model.rb:111-129
def #{name}
  @active_storage_attached ||= {}
  @active_storage_attached[:#{name}] ||= ActiveStorage::Attached::One.new("#{name}", self)
end

def #{name}=(attachable)
  attachment_changes["#{name}"] =
    if attachable.nil? || attachable == ""
      ActiveStorage::Attached::Changes::DeleteOne.new("#{name}", self)
    else
      ActiveStorage::Attached::Changes::CreateOne.new("#{name}", self, attachable)
    end
end
```

源码：`activestorage/lib/active_storage/attached/model.rb:111-129`。

三个要点：

1. **reader 懒建并缓存**（`@active_storage_attached`）：同一实例多次读拿到同一个 `Attached::One`；
2. **writer 不写文件、不建行**：只在 `attachment_changes` 里放一个 change 对象；
3. **`nil` 与 `""` 都表示删除**（`DeleteOne`）——这和 `has_secure_password` 的"空串不清空"正好相反，别混。

`has_many_attached`（`:210`）形态相同，只是用 `Changes::CreateMany` 与 `Attached::Many`。

<details markdown="1">
<summary>English</summary>

The reader memoises an `Attached::One`, and the writer only records a change (`CreateOne` or `DeleteOne`, where nil and "" both mean delete). No file or row is touched yet.

</details>

## 二、两个关联与一个 scope

```ruby
# :131-146
has_one :"#{name}_attachment", -> { where(name: name) }, class_name: "ActiveStorage::Attachment", as: :record, inverse_of: :record, dependent: :destroy, strict_loading: strict_loading
has_one :"#{name}_blob", through: :"#{name}_attachment", class_name: "ActiveStorage::Blob", source: :blob, strict_loading: strict_loading

scope :"with_attached_#{name}", -> {
  if ActiveStorage.track_variants
    includes("#{name}_attachment": { blob: { ... } })
  else
    includes("#{name}_attachment": :blob)
  end
}
```

源码：`activestorage/lib/active_storage/attached/model.rb:131-146`。

| 产物 | 用途 |
| --- | --- |
| `avatar_attachment` | 只取 `name: "avatar"` 的那条 attachment（多附件位时必需） |
| `avatar_blob` | `through` 直接拿 blob，少写一次 join |
| `with_attached_avatar` | 预加载，避免 N+1；`track_variants` 时连变体记录一起 |

注意 `dependent: :destroy` 在 `*_attachment` 关联上——**destroy 记录时删 attachment 行**，而 blob 的清理靠 `has_one_attached` 传入的 `dependent: :purge_later`（[清理那篇](/posts/activestorage-routes-cleanup/)）。

<details markdown="1">
<summary>English</summary>

Two associations (a name-scoped attachment and a blob through it) plus a preload scope; attachment rows are destroyed with the record, while blob purging depends on the `dependent:` option.

</details>

## 三、两个回调：先存行，后上传

```ruby
# :148-150
after_save { attachment_changes[name.to_s]&.save }
after_commit(on: %i[ create update ]) { attachment_changes.delete(name.to_s).try(:upload) }
```

源码：`activestorage/lib/active_storage/attached/model.rb:148-150`。

| 回调 | 动作 | 失败后果 |
| --- | --- | --- |
| `after_save` | `change.save`：建 attachment 行、关联 blob | 行在，文件还没传 |
| `after_commit` | `change.upload`：真正上传字节 | 行在，文件缺失（需重试/清理） |

这解释了三件事：

1. **事务回滚时不会上传**：`after_commit` 不触发，`CreateOne` 可能已建 blob 行但文件没传——所以"回滚后留下空 blob"是预期；
2. **上传发生在提交之后**，所以在 `after_save` 里读 `avatar.download` 可能失败（文件还没到）；
3. `after_commit on: create/update` 意味着**destroy 不触发上传**（也不会误上传已删记录）。

<details markdown="1">
<summary>English</summary>

`after_save` persists the change (row + blob), `after_commit` uploads bytes. A rollback therefore leaves rows without files, and reading the file inside `after_save` may fail.

</details>

## 四、reflection：让附件可枚举

```ruby
# :152-158
reflection = ActiveRecord::Reflection.create(
  :has_one_attached,
  name,
  nil,
  { dependent: dependent, service_name: service },
```

源码：`activestorage/lib/active_storage/attached/model.rb:152-158`。

`ActiveStorage::Reflection::HasAttachedReflection`（[reflection.rb 讲解](/posts/activestorage-blob-attachment-variant/) 里出过场）就是这条 reflection 的类型。
它的实用价值：**可以在运行时列出某个模型有哪些附件位**（做通用后台、导出、审计时有用），
也能挂 `variant(name, transformations)` 这种命名变体声明。

<details markdown="1">
<summary>English</summary>

The reflection makes attachments enumerable at runtime and is where named variants (`variant(name, transformations)`) are declared.

</details>

## 五、验证

```ruby
# attached_probe.rb —— bin/rails runner
class Post < ApplicationRecord
  has_one_attached :image
end

p1 = Post.new
puts p1.image.class                        # ActiveStorage::Attached::One
puts p1.respond_to?(:image=)               # true
puts Post.reflect_on_all_attachments.map(&:name).inspect   # [:image]

# 赋值只记账
p1.image = StringIO.new("x")
puts p1.attachment_changes.keys.inspect    # ["image"]
puts p1.image.blob.persisted?              # false（还没保存）

p1.save!
puts p1.image.attached?                    # 提交后才有 attachment 行
```

第四行与第五行是核心：**赋值 ≠ 上传**，中间隔着一次 `save` 与一次 `after_commit`。

<details markdown="1">
<summary>English</summary>

The probe shows the lazy attached object, the enumerable reflection, that assignment only records a change, and that attachment appears after save.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 赋值后 `attached?` 为 false | 还没 `save` | 保存后再判断 |
| 事务回滚留下空 blob | `after_commit` 未触发 | 定期清理 `unattached` |
| 列表页 N+1 | 没预加载 | 用 `with_attached_image` |
| 赋 `""` 把附件删了 | 空串等于删除 | 想保留就别赋值 |
| `avatar_attachment` 取到别的附件 | 多附件位共表 | 用 `where(name:)`（宏已带） |

<details>
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| `attached?` false right after assignment | Not saved yet | Check after save |
| Empty blobs after rollback | `after_commit` didn't fire | Sweep `unattached` |
| N+1 in listings | No preload | Use `with_attached_image` |
| Assigning "" removed the file | Empty string means delete | Don't assign |
| Wrong attachment via `*_attachment` | Shared table | The macro already scopes by name |

</details>

## 参考

- `activestorage` 8.1.3：`lib/active_storage/attached/model.rb`（`has_one_attached`、`has_many_attached`、两个关联、`with_attached_*`、回调、reflection）、`lib/active_storage/reflection.rb`、`lib/active_storage/attached/changes/*`。
- [三张表与直传](/posts/activestorage-blob-attachment-variant/) · [路由与清理](/posts/activestorage-routes-cleanup/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activestorage/lib/active_storage/attached/model.rb` | L108 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/attached/model.rb#L108) |
| `activestorage/lib/active_storage/attached/model.rb` | L111-L129 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/attached/model.rb#L111-L129) |
| `activestorage/lib/active_storage/attached/model.rb` | L131-L146 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/attached/model.rb#L131-L146) |
| `activestorage/lib/active_storage/attached/model.rb` | L148-L150 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/attached/model.rb#L148-L150) |
| `activestorage/lib/active_storage/attached/model.rb` | L152-L158 | [查看](https://github.com/rails/rails/blob/v8.1.3/activestorage/lib/active_storage/attached/model.rb#L152-L158) |

<!-- source-index:end -->
