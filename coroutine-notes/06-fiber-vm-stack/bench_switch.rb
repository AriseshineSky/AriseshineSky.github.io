# frozen_string_literal: true

# 一次上下文切换的成本：Fiber resume/yield、Fiber transfer、Thread 交接
#   ruby bench_switch.rb            # 默认 50 万次
#   N=2000000 ruby bench_switch.rb

N = (ENV["N"] || 500_000).to_i

def bench(label, switches)
  GC.start
  t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  yield
  t1 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  puts format("%-30s %10.1f ns/switch", label, (t1 - t0) / switches * 1e9)
end

# 1) Fiber#resume / Fiber.yield：一次 resume 就是一次切换
f = Fiber.new { loop { Fiber.yield } }
f.resume
bench("Fiber resume/yield", N) do
  i = 0
  while i < N
    f.resume
    i += 1
  end
end

# 2) Fiber#transfer（对称）：main -> g -> main，一来一回算 2 次切换
main = Fiber.current
g = Fiber.new { loop { main.transfer } }
bench("Fiber transfer (2 per round)", 2 * N) do
  i = 0
  while i < N
    g.transfer
    i += 1
  end
end

# 3) Thread 交接：两个线程用 Queue 对打（含 mutex + condvar，是"线程切换"的真实价格）
a = Queue.new
b = Queue.new
t = Thread.new { loop { a.pop; b.push(:x) } }
bench("Thread handoff (Queue)", 2 * N) do
  i = 0
  while i < N
    a.push(:x)
    b.pop
    i += 1
  end
end
t.kill
