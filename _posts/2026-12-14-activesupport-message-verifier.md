---
title: "MessageVerifier：签名、purpose 与轮换，signed_id 的底座"
date: 2026-12-14 11:05:00 -0600
categories: [rails, internals]
tags: [rails, activesupport, message-verifier, signed-id, cookies, secret-key-base, key-rotation, security]
description: >-
  generate 是"序列化 → 编码 → 加签名"，verify 是反过来的三步；verified 与 verify 的差别只在失败时返回 nil 还是抛异常。
  purpose 与过期时间被塞进 metadata 信封，signed_id 就是这套机制的一个命名实例。
---

> 素材：`activesupport` 8.1.3、`activerecord` 8.1.3（本机 gem）。行号以 **rails 8.1.3** 为准。
> 前置：[Cache 的 fetch](/posts/activesupport-cache-fetch/)（同一层的工具类）、[CurrentAttributes](/posts/activesupport-current-attributes/)。

`cookies.signed`、`dom_id` 之外的 `signed_id`、密码重置 token——都走 `ActiveSupport::MessageVerifier`。
它只做一件事：**让客户端拿到的字符串无法被伪造，但内容仍然可读**（要保密用 `MessageEncryptor`）。
读它的价值在于三个具体问题：签名怎么算、`purpose` 存在哪、换密钥时旧值怎么办。

## TL;DR

- `generate` = `serialize_with_metadata` → `encode` → `sign_encoded`（摘要追加在分隔符后）。
- `verify` = `extract_encoded`（拆出数据与摘要、校验长度与匹配）→ `decode` → `deserialize_with_metadata`。
- `verified` 与 `verify` 读的是同一个 `read_message`，区别只是**异常处理**：`verified` 把格式/内容错误吞成 `nil`，`verify` 抛 `InvalidSignature`。
- `purpose` / `expires_in` / `expires_at` 被写进 **metadata 信封**，所以它们受签名保护，但**内容仍可读**。
- 轮换靠 `Messages::Rotator#rotate`：新 verifier 先试，失败再回退到旧 verifier，`on_rotation` 回调可用来重写旧值。
- `ActiveRecord::Base#signed_id` 就是一个命名 verifier：`message_verifiers["active_record/signed_id"]`。

<details markdown="1">
<summary>English</summary>

`MessageVerifier` makes client-held strings unforgeable while keeping them readable (use `MessageEncryptor` for secrecy). `generate` is serialize-with-metadata → encode → append digest; `verify` extracts and checks the digest, decodes, then deserialises. `verified` and `verify` share `read_message` and differ only in failure behaviour (nil versus `InvalidSignature`). `purpose` and expiry live in a **signed metadata envelope**, so they are tamper-proof but still readable. Rotation goes through `Messages::Rotator`, and `signed_id` is just a named verifier instance.

</details>

## 一、generate 与 verify 的三步

```ruby
# activesupport/lib/active_support/message_verifier.rb:306-316
def generate(value, **options)
  create_message(value, **options)
end

def create_message(value, **options) # :nodoc:
  sign_encoded(encode(serialize_with_metadata(value, **options)))
end

def read_message(message, **options) # :nodoc:
  deserialize_with_metadata(decode(extract_encoded(message)), **options)
end
```

源码：`activesupport/lib/active_support/message_verifier.rb:306-316`。

两侧正好对称：

| 方向 | 三步 |
| --- | --- |
| 生成 | `serialize_with_metadata`（值 + metadata）→ `encode`（Base64 / URL-safe）→ `sign_encoded`（追加摘要） |
| 读取 | `extract_encoded`（拆数据/摘要并校验）→ `decode` → `deserialize_with_metadata`（取出值 + 校验 purpose/过期） |

`sign_encoded` 只有三行，摘要直接拼在分隔符后：

```ruby
# :330-333
def sign_encoded(encoded)
  digest = generate_digest(encoded)
  encoded << SEPARATOR << digest
end
```

所以签名不是"包一层"，而是**把摘要接在字符串尾部**——这也是为什么改一个字符就会整串失效。

<details markdown="1">
<summary>English</summary>

`generate` and `verify` are mirror images: serialize-with-metadata, encode, append digest on the way out; extract-and-check, decode, deserialise-and-validate on the way back. The digest is appended after a separator rather than wrapped around the payload, which is why a single flipped character invalidates the whole string.

</details>

## 二、verified vs verify：同一段代码，两种失败策略

```ruby
# :224-231
def verified(message, **options)
  catch_and_ignore :invalid_message_format do
    catch_and_raise :invalid_message_serialization do
      catch_and_ignore :invalid_message_content do
        read_message(message, **options)
      end
    end
  end
end

# :262-272
def verify(message, **options)
  catch_and_raise :invalid_message_format, as: InvalidSignature do
    catch_and_raise :invalid_message_serialization do
      catch_and_raise :invalid_message_content, as: InvalidSignature do
        read_message(message, **options)
      end
    end
  end
end
```

源码：`activesupport/lib/active_support/message_verifier.rb:224-231`。

两者都只是 `catch_and_*` 的包装，差别在失败时的行为：

| 失败类型 | `verified` | `verify` |
| --- | --- | --- |
| 格式错（不是合法编码/长度不对） | 返回 `nil` | 抛 `InvalidSignature` |
| 反序列化失败 | **抛异常** | 抛异常 |
| 内容校验失败（purpose 不符、已过期） | 返回 `nil` | 抛 `InvalidSignature` |

注意中间那一行：**反序列化失败在两种方法里都会抛**——因为那通常意味着"数据被签名过但不是我们序列化的东西"，
属于配置或版本错误，不该被当成"未登录"吞掉。这个区分很实用：用 `verified` 处理"用户可能拿了个旧 cookie"，用 `verify` 处理"这里必须有合法值"。

<details markdown="1">
<summary>English</summary>

Both methods wrap the same `read_message` in `catch_and_*`; the difference is failure behaviour. Format and content failures become `nil` in `verified` and `InvalidSignature` in `verify`, but **deserialisation failures raise in both** — that signals a version/config mismatch rather than "no session", so it shouldn't be swallowed. Use `verified` where an old cookie is acceptable; use `verify` where a valid value is required.

</details>

## 三、purpose 与过期：写进 metadata 信封

```ruby
# activesupport/lib/active_support/messages/metadata.rb:29-38
def serialize_with_metadata(data, **metadata)
  has_metadata = metadata.any? { |k, v| v }
  if has_metadata && !use_message_serializer_for_metadata?
    data_string = serialize_to_json_safe_string(data)
    envelope = wrap_in_metadata_legacy_envelope({ "message" => data_string }, **metadata)
    serialize_to_json(envelope)
  else
    data = wrap_in_metadata_envelope({ "data" => data }, **metadata) if has_metadata
    serialize(data)
  end
```

源码：`activesupport/lib/active_support/messages/metadata.rb:29-38`。

要点：

1. **有 metadata 才套信封**，没有就走普通序列化（所以简单 `generate("x")` 的输出更短）；
2. `purpose`、`expires_in`/`expires_at` 都在信封里，**受签名保护**——改了就校验不过；
3. 但信封是**可读的**（JSON 或 message pack），所以别把秘密当 `purpose`；
4. 两套信封（legacy 与新的 `wrap_in_metadata_envelope`）是为了兼容旧数据，升级时两种都要能读。

<details markdown="1">
<summary>English</summary>

Metadata is only wrapped when present, so a plain `generate("x")` is shorter. `purpose` and expiry live in the signed envelope — tamper-proof but readable, so they are not for secrets. The two envelope shapes exist for backward compatibility, and an upgrade must read both.

</details>

## 四、轮换：先试新的，再回退旧的

```ruby
# activesupport/lib/active_support/messages/rotator.rb:14-16
def rotate(*args, **options)
  fall_back_to build_rotation(*args, **options)
end
```

源码：`activesupport/lib/active_support/messages/rotator.rb:14-16`。

`Rotator` 的语义是"**当前 verifier 优先，失败再依次试旧的**"。真正落地到 Rails 应用是 `message_verifiers` 配置：

```ruby
# config/application.rb
config.active_support.message_serializer = :json
config.active_record.message_verifiers["active_record/signed_id"] =
  ActiveSupport::MessageVerifier.new(ENV["SECRET"], digest: "SHA256")
```

`ActiveRecord::SignedId` 读的就是这张表：

```ruby
# activerecord/lib/active_record/signed_id.rb:111-115
if ActiveRecord.message_verifiers.nil?
  raise "You must set ActiveRecord.message_verifiers to use signed IDs"
end
ActiveRecord.message_verifiers["active_record/signed_id"]
```

源码：`activerecord/lib/active_record/signed_id.rb:111-115`。

`signed_id` 与 `find_signed`（`:33`/`:68`）就是"用命名 verifier 签名主键，再反查"。所以换密钥的正确姿势是：

1. 新 verifier 作为当前值，旧的 `rotate` 进去；
2. 读的时候新旧都能过；
3. 观察一段时间后再删旧密钥——此时旧链接自然失效。

<details markdown="1">
<summary>English</summary>

Rotation means "current verifier first, older ones on failure". Rails wires this through `message_verifiers`, and `SignedId` raises if that table is missing. `signed_id`/`find_signed` are just "sign the primary key with a named verifier, look it up later", so key rotation is: register the new verifier, rotate the old one in, then drop the old key after the observation window.

</details>

## 五、验证

```ruby
# verifier_probe.rb —— bin/rails runner
v = ActiveSupport::MessageVerifier.new("s" * 32)
msg = v.generate(42, purpose: "unlock", expires_in: 60)

puts v.verify(msg, purpose: "unlock")            # 42
puts v.verified(msg, purpose: "other").inspect   # nil（purpose 不符）
begin
  v.verify(msg, purpose: "other")
rescue ActiveSupport::MessageVerifier::InvalidSignature
  puts "raises InvalidSignature"
end

tampered = msg.sub(/.$/) { |c| c == "A" ? "B" : "A" }
puts v.verified(tampered).inspect                # nil（签名不匹配）
```

三行输出对应三个结论：**purpose 参与校验、`verified` 吞成 nil、改一个字符就失效**。

<details markdown="1">
<summary>English</summary>

The probe shows purpose participating in verification, `verified` returning nil on a purpose mismatch, `verify` raising, and a single-character change invalidating the signature.

</details>

## 要做什么

| 症状 | 原因 | 动作 |
| --- | --- | --- |
| 用户升级后旧 cookie 全失效 | 换了 `secret_key_base` 且没有轮换 | 新 verifier + `rotate` 旧密钥，跑一个过渡期 |
| `verified` 返回 nil 但没报错 | purpose/过期不符 | 检查生成时的 `purpose:` 与 `expires_in:` |
| 反序列化异常冒到用户 | `serialize` 配置变了（json ↔ marshal） | 统一 `message_serializer`，或轮换期两种都读 |
| `signed_id` 报配置缺失 | 没设 `message_verifiers` | 在 initializer 里配 `active_record/signed_id` |
| 想把敏感数据放进去 | 信封只签名不加密 | 改用 `MessageEncryptor` / `cookies.encrypted` |

<details markdown="1">
<summary>English</summary>

| Symptom | Cause | Action |
| --- | --- | --- |
| Old cookies die after a deploy | `secret_key_base` rotated without fallback | Add the new verifier, rotate the old one, run a window |
| `verified` returns nil silently | Purpose or expiry mismatch | Check the `purpose:`/`expires_in:` used at generation |
| Deserialisation errors reach users | `message_serializer` changed | Standardise it, or read both during rotation |
| `signed_id` raises about configuration | No `message_verifiers` | Configure `active_record/signed_id` |
| Want to hide the payload | The envelope only signs | Use `MessageEncryptor` / `cookies.encrypted` |

</details>

## 参考

- `activesupport` 8.1.3：`lib/active_support/message_verifier.rb`（`generate`、`verified`、`verify`、`sign_encoded`、`extract_encoded`）、`lib/active_support/messages/metadata.rb`（信封）、`lib/active_support/messages/rotator.rb`（`rotate`）。
- `activerecord` 8.1.3：`lib/active_record/signed_id.rb`（`signed_id_verifier`、`find_signed`）。
- [Cache 的 fetch](/posts/activesupport-cache-fetch/) · [ActiveSupport 源码研究](/learning/rails-activesupport/)

<!-- source-index:begin -->

## 源码索引

对照版本：[`rails/rails@v8.1.3`](https://github.com/rails/rails/tree/v8.1.3)（rails 8.1.3）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `activesupport/lib/active_support/message_verifier.rb` | L224-L231 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/message_verifier.rb#L224-L231) |
| `activesupport/lib/active_support/message_verifier.rb` | L306-L316 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/message_verifier.rb#L306-L316) |
| `activesupport/lib/active_support/messages/metadata.rb` | L29-L38 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/messages/metadata.rb#L29-L38) |
| `activesupport/lib/active_support/messages/rotator.rb` | L14-L16 | [查看](https://github.com/rails/rails/blob/v8.1.3/activesupport/lib/active_support/messages/rotator.rb#L14-L16) |
| `activerecord/lib/active_record/signed_id.rb` | L111-L115 | [查看](https://github.com/rails/rails/blob/v8.1.3/activerecord/lib/active_record/signed_id.rb#L111-L115) |

<!-- source-index:end -->
