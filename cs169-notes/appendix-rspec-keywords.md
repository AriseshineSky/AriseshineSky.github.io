# 附录 · `describe` / `let` / `it` / `double` 从哪里来

**一句话：** 这些关键词没有 ISO 或 RFC 意义上的标准，它们是 **BDD 的词汇**（Dan North 2003）加上 **xUnit 的测试替身分类**（Meszaros 2007）被 RSpec 固化成 DSL 之后的既成事实；其他框架跟着抄，于是看起来像通用规范。

> 相关章节：[08 · 测试驱动开发：RSpec 与 Red–Green–Refactor](./08-tdd-rspec.md)、[07 · 需求：BDD 与用户故事](./07-bdd-user-stories.md)。

## 1. 谱系：两棵不同的树

```
SUnit（Kent Beck, 1989, Smalltalk）
   └──► JUnit（1997, Beck & Gamma）
           └──► xUnit 家族：NUnit、pytest、Minitest::Test ...
                    │
                    │  命名被吐槽：testFooBar 只在描述"有个方法要测"，
                    │  不描述"系统应该有什么行为"
                    ▼
              BDD（Dan North, 2003–2006）
              "Introducing BDD"
                    │
                    ▼
              RSpec（2005, Steven Baker；David Chelimsky 接手设计）
              describe / context / it / before / let / subject
              expect(...).to + matchers
              double / allow / expect(...).to receive
                    │
        ┌───────────┼──────────────────────┐
        ▼           ▼                      ▼
  Minitest::Spec  Jasmine (2010, Pivotal)  Mocha / Jest (JS)
  （Ruby 标准库自带）  describe/it/beforeEach   describe/it/beforeEach
```

两条根要分开看：

- **结构词（`describe`、`context`、`it`）来自 BDD。** Dan North 觉得 xUnit 的 `testFooBar` 把注意力引向"测试某个方法"，于是把 `TestCase` 改叫 specification，测试方法改叫 `should_...`，把测试重新表述成"从外部描述系统行为"。RSpec 是第一个把这套词汇直接做成 DSL 的库——`describe` 开一个 example group，`it` 就是一条行为。
- **替身词（`double`、`stub`、`mock`）来自 Gerard Meszaros 的 *xUnit Test Patterns*（2007）。** "test double" 这个词和它的分类（dummy / stub / spy / mock / fake）都是他定义的；Martin Fowler 同年的 <https://martinfowler.com/articles/mocksArentStubs.html> 区分了 mockist 与 classicist。RSpec 的 `double` 就是字面意思：一个不绑定任何真实类的替身对象。

所以 Mocha、Jest 也用 `describe` / `it`，是因为它们抄了 RSpec 的 DSL；而 pytest、Go 的 `TestXxx` 完全不长这样，也照样是主流。**这是约定，不是标准。**

## 2. 每个词在 Ruby 里由哪个 gem 实现

RSpec 不是一个 gem，拆成三块，查文档时要找对地方：

| 关键词 | 所属 gem | 作用 |
|--------|----------|------|
| `describe`、`context` | `rspec-core` | 开一个 **example group**。`context` 只是 `describe` 的别名；约定是 `describe` 写被测对象，`context` 写分支/状态。example group 本质是 `RSpec::Core::ExampleGroup` 的子类，嵌套就是类嵌套。 |
| `it`、`specify`、`example` | `rspec-core` | 一条 **example**：一个行为、一次 Arrange–Act–Assert。 |
| `before`、`after`、`around` | `rspec-core` | 钩子。`before(:each)` 每条 example 前跑；`before(:all)` / `:context` 每组只跑一次（破坏 FIRST 的 Independence，尽量别用）。 |
| `let`、`let!`、`subject`、`subject!` | `rspec-core` | 按 example 缓存、**惰性求值**的辅助方法。`let` 只在第一次被引用时执行；`let!` 提前到 `before` 钩子里执行；`subject` 就是一个叫 subject 的 `let`。 |
| `expect(...).to`、matcher | `rspec-expectations` | 断言语法：`eq`、`raise_error`、`change { }`、`have_http_status`。旧的 `should` 语法在 RSpec 3 默认关闭。 |
| `double`、`allow`、`expect(...).to receive` | `rspec-mocks` | 替身与消息期望。`double` 是裸替身；`instance_double(User, ...)`、`class_double`、`object_double` 是 **verifying double**，会校验方法在真实类上确实存在；`spy` 允许未预设的消息。 |

命名约定（不是语义）：`spec/` 目录、`*_spec.rb` 后缀、`rails_helper.rb` / `spec_helper.rb`、`spec/models/user_spec.rb` 对应 `app/models/user.rb`。RSpec 本身能跑任意文件名；是 `rspec-rails` 和生成器把目录结构当成了约定，`config.infer_spec_type_from_file_location!` 再把目录翻译成 spec type（`model` / `request` / `system` / `job`），于是请求测试里才有 `get`、`post`，响应断言才有 `have_http_status`。

## 3. Rails 里的实际情况

先澄清一个常见误解：**原生 Rails 不用 RSpec。** `rails new` 给的是 **Minitest** + `test/` 目录 + fixtures，跑 `rails test`。Minitest 一个 gem 里同时提供两种风格：

```ruby
# Minitest::Test —— xUnit 风格
class UserTest < ActiveSupport::TestCase
  test "normalizes email" do
    assert_equal "a@b.com", users(:alice).normalized_email
  end
end

# Minitest::Spec —— 借了 RSpec 的词汇，环境是 Minitest 自己带的
describe User do
  let(:user) { users(:alice) }
  it "normalizes email" do
    _(user.normalized_email).must_equal "a@b.com"
  end
end
```

也就是说，装不装 RSpec，`describe` / `it` / `let` 都在，因为 Minitest 自己抄了这套词。Minitest 没有内置的 `double` / `allow`，要 mock 得加 `minitest/mock`（API 小得多），或者干脆用真实对象加 fixtures。

换成 `rspec-rails`，同一个行为：

```ruby
# spec/models/user_spec.rb
RSpec.describe User, type: :model do
  describe "#normalized_email" do
    let(:user) { build(:user, email: "  A@B.com ") }

    it "downcases and strips" do
      expect(user.normalized_email).to eq("a@b.com")
    end
  end
end

# spec/requests/sessions_spec.rb
RSpec.describe "Sessions", type: :request do
  context "when credentials are wrong" do
    it "redirects back to sign-in" do
      post session_path, params: { email: "a@b.com", password: "wrong" }
      expect(response).to redirect_to(new_session_path)
    end
  end

  context "when the mailer is unavailable" do
    it "still signs the user in" do
      allow(Notifier).to receive(:welcome).and_raise(Net::SMTPError)
      post session_path, params: { email: "a@b.com", password: "secret" }
      expect(response).to redirect_to(root_path)
    end
  end
end
```

`double` 用在没有值得实例化的协作者上：

```ruby
mailer = double("mailer", deliver_now: true)
allow(Notifier).to receive(:welcome).and_return(mailer)
```

但 Rails 里更该写 `instance_double(Notifier)`：裸 `double` 会默默接受拼错的方法名，测试全绿而线上 `NoMethodError`。rspec-rails 生成的 `spec_helper.rb` 默认打开 `config.mock_with(:rspec) { |m| m.verify_partial_doubles = true }`，就是为了防这类事。

## 4. 哪些是通用的，哪些只是某个框架的约定

- **跨框架稳定的部分**：测试替身的分类（Meszaros 的 dummy / stub / spy / mock / fake），以及"分组 → 用例 → 钩子 → 断言"这个骨架（来自 BDD）。Jest、Mocha、Minitest::Spec、RSpec 的 `describe` / `it` 意思一样，是因为同源，不是因为有委员会。
- **框架私有、不能想当然的部分**：`let` 的惰性与缓存语义、`context` 只是别名、`before(:all)` 的作用域、RSpec 3 默认禁用 `should` 语法、`double` 严格程度的默认值。这些在 Minitest 和 RSpec 之间、甚至 RSpec 的不同大版本之间都不一样。
- **Rails 特有约定**：目录到 spec type 的推断、`spec/factories`（FactoryBot）替代 fixtures、`rails_helper` 与 `spec_helper` 的分工（后者保持能脱离 Rails 跑）。
- **完全不是约定的部分**：文件命名细节、写 `RSpec.describe` 还是裸 `describe`（裸写要 `config.expose_dsl_globally`，RSpec 不推荐）、用不用 `subject`、用不用 `context`。

## 5. 该去哪里读一手来源

- Dan North, *Introducing BDD*：<https://dannorth.net/introducing-bdd/>（词汇的出处）
- RSpec 文档：<https://rspec.info/documentation/>（`rspec-core` 管 describe/it/let，`rspec-expectations` 管 matcher，`rspec-mocks` 管 double）
- rspec-rails：<https://github.com/rspec/rspec-rails>（目录映射、type 推断、生成器）
- Minitest：<https://github.com/minitest/minitest>（`Minitest::Test` 与 `Minitest::Spec`、`minitest/mock`）
- Meszaros, *xUnit Test Patterns*（2007）；Fowler, *Mocks Aren't Stubs*：<https://martinfowler.com/articles/mocksArentStubs.html>
- Rails Guides, *Testing Rails Applications*：<https://guides.rubyonrails.org/testing.html>（`rails new` 真正给你的那套）

## 常见坑

| 现象 | 原因 | 正确做法 |
|------|------|----------|
| 把 `let` 当普通局部变量，以为定义了就执行 | `let` 惰性求值 | 需要前置就 `let!`，或直接写 `before`；但先想清楚是不是真的需要 |
| 以为 `context` 有独立语义 | 它只是 `describe` 的别名 | 用来分状态/分支，别用来做别的 |
| 用裸 `double` 测协作者 | 方法名拼错也不报错 | `instance_double` / `class_double`，并开启 `verify_partial_doubles` |
| 把 RSpec 的 `let!`、`subject!` 带进 Minitest::Spec | 词同源，语义不必相同 | 查对应框架文档，不要按另一个库的行为推 |
| 在 Minitest::Spec 里找 `double` | Minitest 没内置 | 用 `minitest/mock`（`stub` / `mock`）或真实对象 |

## 自测

1. `describe` 和 `context` 在 RSpec 里有什么区别？
   <details><summary>答案</summary>

   没有区别，`context` 是 `describe` 的别名。区别只在约定：`describe` 写被测的东西，`context` 写分支或状态。

   </details>

2. 为什么 JS 的 Jest 也用 `describe` / `it`，而 pytest 不用？这说明它是标准吗？
   <details><summary>答案</summary>

   不是标准。Jest 经由 Jasmine / Mocha 沿用了 RSpec 的 BDD DSL；pytest 沿用的是 xUnit 的 `def test_...` 传统。两边都是主流，说明这是约定而非规范。

   </details>

3. `double("mailer")` 和 `instance_double(Notifier)` 差在哪？
   <details><summary>答案</summary>

   前者是裸替身，对它的任何调用都会被接受（没预设就报 unexpected message，但拼错方法名时你只会以为自己在测一个不存在的方法）；后者拿真实类校验方法签名，签名不符会在定义时直接失败。

   </details>
