---
title: "has_secure_password：空字符串不覆盖密码，authenticate 返回 self"
date: 2026-12-14 15:15:00 -0600
categories: [rails, internals]
tags: [rails, activemodel, secure-password, bcrypt, authentication, validations]
description: >-
  has_secure_password 生成的 setter 有三个分支：nil 清空、空串什么都不做、非空才 BCrypt 加密。
  authenticate 返回 self 或 false（不是布尔），并且只在 digest 存在时才做恒定时间比较。
---

> 素材：`activemodel` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 相关：[ActiveModel::Model](/posts/activemodel-model-api/)（它常与 `has_secure_password` 一起用）、[Errors 对象](/posts/activemodel-errors/)（密码校验错误怎么加）。

`has_secure_password` 是最"看起来简单、细节很多"的宏之一。三个分支的 setter 与"返回 self"的 `authenticate`
合起来解释了几件常见困惑：为什么改资料时留空密码不会清空、为什么 `if user.authenticate(pw)` 能直接当成功判断。

## TL;DR

- `has_secure_password`（`secure_password.rb:125`）生成：`password=`、`password_confirmation`、`authenticate_password`（别名 `authenticate`）、可选 `*_reset_token`。
- setter 三个分支：**`nil` → 同时清空 `@password` 与 `*_digest`**；**空字符串 → 什么都不做**（保留旧密码）；**非空 → 记下明文并 `BCrypt::Password.create`**。
- 成本由 `ActiveModel::SecurePassword.min_cost` 决定：测试里通常设 true，用 `BCrypt::Engine::MIN_COST`。
- `authenticate_password` 的实现是 `digest.present? && BCrypt::Password.new(digest).is_password?(pw) && self`——所以**成功返回 self，失败返回 false**。
- `has_secure_password validations: false` 关掉内置校验（密码存在性、确认一致、长度上限 72 字节）。
- `reset_token: false` 关掉 `password_reset_token`（8.x 新增，基于 `generate_token_for`）。

<details markdown="1">
<summary>English</summary>

`has_secure_password` generates the setter, the confirmation accessor, `authenticate_password` (aliased to `authenticate`) and an optional reset token. The setter has three branches: nil clears both the plaintext and the digest, an empty string does nothing (keeping the old password), and anything else stores the plaintext and creates a BCrypt digest at `SecurePassword.min_cost`. `authenticate` returns self on success and false otherwise, and only compares when a digest exists.

</details>

## 一、setter 的三个分支

```ruby
# activemodel/lib/active_model/secure_password.rb:200-209
define_method("#{attribute}=") do |unencrypted_password|
  if unencrypted_password.nil?
    instance_variable_set("@#{attribute}", nil)
    self.public_send("#{attribute}_digest=", nil)
  elsif !unencrypted_password.empty?
    instance_variable_set("@#{attribute}", unencrypted_password)
    cost = ActiveModel::SecurePassword.min_cost ? BCrypt::Engine::MIN_COST : BCrypt::Engine.cost
    self.public_send("#{attribute}_digest=", BCrypt::Password.create(unencrypted_password, cost: cost))
  end
end
```

源码：`activemodel/lib/active_model/secure_password.rb:200-209`。

三个分支对应三种真实场景：

| 传值 | 行为 | 场景 |
| --- | --- | --- |
| `nil` | 清空明文与 digest | 显式删除密码 |
| `""` | **什么都不做** | 编辑表单里"密码留空表示不改" |
| 非空 | 加密并写 digest | 注册 / 改密码 |

第二条是这个宏最实用的设计：**表单不填密码就不会误清空**。反过来说，如果你想清空密码，必须传 `nil`，不能传空字符串。

`min_cost` 是类级开关（`ActiveModel::SecurePassword.min_cost = true`），测试里打开可以让 BCrypt 从数百毫秒降到毫秒级。

<details markdown="1">
<summary>English</summary>

nil clears both fields, an empty string leaves the old password intact (the "leave blank to keep current" pattern), and a non-empty value hashes. Clearing a password therefore requires nil, not an empty string, and `min_cost` exists so tests don't pay full BCrypt cost.

</details>

## 二、authenticate：返回 self 或 false

```ruby
# :223-227
define_method("authenticate_#{attribute}") do |unencrypted_password|
  attribute_digest = public_send("#{attribute}_digest")
  attribute_digest.present? && BCrypt::Password.new(attribute_digest).is_password?(unencrypted_password) && self
end

# :229
alias_method :authenticate, :authenticate_password if attribute == :password
```

源码：`activemodel/lib/active_model/secure_password.rb:223-227`。

三个要点：

1. **`digest.present?` 先短路**：没有密码的账号不会进入 BCrypt 比较，避免异常；
2. **`is_password?` 是 BCrypt 的恒定时间比较**（不要在应用里自己 `==` 比较 digest）；
3. **返回 `self`**：所以 `if user.authenticate(pw)` 与 `user.authenticate(pw).present?` 都成立，但 `user.authenticate(pw) == true` 是 false。

这也解释了一个常见误用：`user.authenticate(pw) == false` 看起来在判断失败，实际成功时返回的是 user 对象。
稳妥写法是 `unless user.authenticate(pw)` 或 `user.authenticate(pw).present?`。

<details markdown="1">
<summary>English</summary>

It short-circuits on a missing digest, uses BCrypt's constant-time `is_password?`, and returns self — so truthiness works but `== true` does not, and comparing with `== false` is a bug.

</details>

## 三、校验与 reset token

```ruby
# :125
def has_secure_password(attribute = :password, validations: true, reset_token: true)
```

源码：`activemodel/lib/active_model/secure_password.rb:125`。

`validations: true`（默认）会加三条校验：密码存在（`on: :create`）、长度 ≤ 72 字节（BCrypt 上限）、确认值一致（若提供了 confirmation）。
这些校验走的是普通 `ActiveModel::Errors`，所以错误信息同样出现在 `errors[:password]`。

`reset_token`（默认 true）生成 `#{attribute}_reset_token`，内部是 `generate_token_for(:"#{attribute}_reset")`——
它是 [MessageVerifier](/posts/activesupport-message-verifier/) 那一套的应用层封装；不需要就传 `reset_token: false` 少一个方法。

<details markdown="1">
<summary>English</summary>

Validations cover presence on create, the 72-byte BCrypt limit and confirmation matching, producing ordinary errors. The reset token is built on `generate_token_for` (the signed-token layer) and can be disabled.

</details>

## 四、验证

```ruby
# secure_password_probe.rb —— bin/rails runner
ActiveModel::SecurePassword.min_cost = true

class Account
  include ActiveModel::Model
  include ActiveModel::SecurePassword
  attr_accessor :password_digest
  has_secure_password
end

a = Account.new(password: "vr00m")
puts a.password_digest[0, 7]         # "$2a$04$"（BCrypt 前缀，测试用最小 cost）
puts a.authenticate("vr00m").equal?(a)  # true（成功返回 self）
puts a.authenticate("nope").inspect     # false

# 空字符串不覆盖
old = a.password_digest
a.password = ""
puts a.password_digest == old          # true

# nil 才清空
a.password = nil
puts a.password_digest.inspect          # nil
```

四行结论：**加密前缀 / 成功返回 self / 空串无效 / nil 清空**。

<details markdown="1">
<summary>English</summary>

The probe shows the BCrypt prefix, `self` on success, false on failure, the empty-string no-op and nil clearing the digest.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 编辑资料后密码被清空 | 表单传了 `""`？不，`""` 不会清 | 检查是否传了 `nil` 或用了 `update_columns` |
| `authenticate` 判断失效 | 返回 self/false，不是 true/false | 用真值判断，别 `== true` |
| 账号没密码也对 | digest 为空时 `authenticate` 返回 false | 检查 `digest.present?` 前置是否有绕过 |
| 测试很慢 | BCrypt 全 cost | `ActiveModel::SecurePassword.min_cost = true` |
| 想禁掉内置校验 | — | `has_secure_password validations: false` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Password wiped on profile edit | Something passed nil, or a bulk write | Check the assignment path |
| `authenticate` checks misbehave | It returns self/false | Use truthiness |
| A passwordless account authenticates | Bypassed digest check | Verify the guard |
| Tests are slow | Full BCrypt cost | Set `min_cost = true` |
| Don't want built-in validations | — | `validations: false` |

</details>

## 参考

- `activemodel` 8.1.3：`lib/active_model/secure_password.rb`（`has_secure_password`、setter、`authenticate_password`、`min_cost`、reset token）。
- [ActiveModel::Model](/posts/activemodel-model-api/) · [Errors 对象](/posts/activemodel-errors/) · [MessageVerifier](/posts/activesupport-message-verifier/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `secure_password.rb` | L125 | [查看](https://github.com/rails/rails/blob/v8.1.3/secure_password.rb#L125) |
| `activemodel/lib/active_model/secure_password.rb` | L125 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/secure_password.rb#L125) |
| `activemodel/lib/active_model/secure_password.rb` | L200-L209 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/secure_password.rb#L200-L209) |
| `activemodel/lib/active_model/secure_password.rb` | L223-L227 | [查看](https://github.com/rails/rails/blob/v8.1.3/activemodel/lib/active_model/secure_password.rb#L223-L227) |

<!-- source-index:end -->
