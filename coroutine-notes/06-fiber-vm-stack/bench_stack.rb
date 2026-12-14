# frozen_string_literal: true

# 递归深度 → 两种栈各自的边界：
#   - 纯 Ruby 调用只吃 VM 栈（控制帧）
#   - 穿过 C 函数（Array#each 的 block 调用）还要吃机器栈
# 三处对照：root fiber（线程主栈）、新建 Fiber、新建 Thread
#   ruby bench_stack.rb

def probe(ruby_only:)
  depth = 0
  f = nil
  f = if ruby_only
        ->(n) { depth = n; f.call(n + 1) }
      else
        ->(n) { depth = n; [n].each { f.call(n + 1) } }
      end
  begin
    f.call(0)
  rescue SystemStackError
  end
  depth
end

def inside_fiber
  Fiber.new { yield }.resume
end

def inside_thread
  Thread.new { yield }.value
end

rows = []
rows << ["main fiber（root）", probe(ruby_only: true), probe(ruby_only: false)]
rows << ["Fiber.new", inside_fiber { probe(ruby_only: true) }, inside_fiber { probe(ruby_only: false) }]
rows << ["Thread.new", inside_thread { probe(ruby_only: true) }, inside_thread { probe(ruby_only: false) }]

puts format("%-22s %14s %14s", "", "纯 Ruby 递归", "穿过 C 递归")
rows.each { |name, a, b| puts format("%-22s %14d %14d", name, a, b) }
