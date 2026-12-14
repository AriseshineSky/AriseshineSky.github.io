# frozen_string_literal: true

# 调度权归谁：fiber 只能协作让出，thread 由 VM 抢占；以及"谁来并行"（GVL / Ractor）
#   ruby bench_preempt.rb

def spin(n)
  i = 0
  x = 0
  while i < n
    x += i
    i += 1
  end
  x
end

def timed
  s = Process.clock_gettime(Process::CLOCK_MONOTONIC)
  yield
  Process.clock_gettime(Process::CLOCK_MONOTONIC) - s
end

N = (ENV["N"] || 20_000_000).to_i # 太小会被 Ractor 启动成本淹没，第 4 节尤其明显

puts "== 1. 不让出的 fiber：主 fiber 只能等它跑完 =="
order = []
f = Fiber.new { spin(N); order << "fiber 跑完" }
f.resume
order << "main 恢复"
puts order.join(" -> ")

puts "\n== 2. 不让出的 thread：主线程照样往下走 =="
stop = Queue.new
t = Thread.new { loop { break unless stop.empty?; spin(100_000) } }
puts "thread alive=#{t.alive?}，主线程在它被叫停之前就已经打印了这一行"
stop << :stop
t.join

puts "\n== 3. CPU 密集：2 个线程各干 N 次 vs 1 个线程干 2N 次 =="
serial = timed { spin(2 * N) }
parallel = timed do
  [Thread.new { spin(N) }, Thread.new { spin(N) }].each(&:join)
end
puts format("1 thread  x %-10d %.3f s", 2 * N, serial)
puts format("2 threads x %-10d %.3f s   ratio %.2f（≈1 说明没有并行）", N, parallel, parallel / serial)

puts "\n== 4. 同样的活交给 2 个 Ractor：换隔离单位才能并行 =="
ractor = timed do
  rs = [Ractor.new(N) { |m| spin(m) }, Ractor.new(N) { |m| spin(m) }]
  rs.each { |r| r.respond_to?(:value) ? r.value : r.take } # 4.x 是 value，3.x 是 take
end
puts format("2 Ractors x %-10d %.3f s   ratio %.2f", N, ractor, ractor / serial)

puts "\n== 5. fiber 不能跨线程 =="
cross = Fiber.new { Fiber.yield }
t2 = Thread.new do
  begin
    cross.resume
  rescue FiberError => e
    puts "Thread 里 resume 别的线程的 fiber -> #{e.class}: #{e.message}"
  end
end
t2.join
