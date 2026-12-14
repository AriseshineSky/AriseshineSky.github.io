# frozen_string_literal: true

# 每个 fiber / thread 吃多少地址空间与 RSS（读 /proc/self/statm）
#   ruby bench_memory.rb

PAGE = 4096

def statm
  v, r = File.read("/proc/self/statm").split.map(&:to_i)
  [(v * PAGE) / 1024.0 / 1024, (r * PAGE) / 1024.0 / 1024] # MiB
end

def report(label, n)
  before_v, before_r = statm
  keep = yield
  after_v, after_r = statm
  dv = after_v - before_v
  dr = after_r - before_r
  puts format("%-34s n=%-7d VmSize %+9.1f MiB  RSS %+8.1f MiB  每个 RSS %6.1f KiB",
              label, n, dv, dr, dr * 1024 / n)
ensure
  keep = nil
  GC.start
end

n1 = 100_000
report("Fiber.new（不 resume）", n1) do
  Array.new(n1) { Fiber.new { Fiber.yield } }
end

report("Fiber#resume 后停在 yield", n1) do
  Array.new(n1) { Fiber.new { Fiber.yield }.tap(&:resume) }
end

n2 = 2_000
report("Thread.new（都活着）", n2) do
  Array.new(n2) { Thread.new { Queue.new.pop } }
end
