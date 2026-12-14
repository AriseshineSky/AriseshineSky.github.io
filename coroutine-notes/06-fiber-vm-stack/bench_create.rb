# frozen_string_literal: true

# 创建成本：Fiber.new（未 resume，不碰栈池）vs Fiber.new + 跑完结束 vs Thread.new + join
#   ruby bench_create.rb

N = (ENV["N"] || 20_000).to_i

def bench(label, n)
  GC.start
  t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  yield
  t1 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  puts format("%-30s %10.2f us/个", label, (t1 - t0) / n * 1e6)
end

bench("Fiber.new  (未 resume)", N) do
  i = 0
  ary = []
  while i < N
    ary << Fiber.new { 1 }
    i += 1
  end
  ary.clear
end

bench("Fiber.new + resume + 结束", N) do
  i = 0
  while i < N
    Fiber.new { 1 }.resume
    i += 1
  end
end

bench("Thread.new + join", N / 20) do
  i = 0
  while i < N / 20
    Thread.new { 1 }.join
    i += 1
  end
end
