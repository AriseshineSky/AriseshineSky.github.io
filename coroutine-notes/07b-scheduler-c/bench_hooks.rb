# 量一次钩子让出比裸 Fiber 切换贵多少
#
# 运行：ruby coroutine-notes/07b-scheduler-c/bench_hooks.rb
# 本机（ruby 3.3.8 / arm64 macOS）参考值：24.4 / 91.1 / 166.9 / 75.8 ns
def now = Process.clock_gettime(Process::CLOCK_MONOTONIC)

N = 200_000

# 1) 钩子本身就是 rb_funcall，用普通方法调用估个量级
class Noop
  def kernel_sleep(_d = nil) = true
end
noop = Noop.new
t = now; N.times { noop.kernel_sleep(0) }; base_call = (now - t) * 1e9 / N

# 2) 裸 Fiber.yield / resume
f = Fiber.new { loop { Fiber.yield } }
t = now; N.times { f.resume }; raw_switch = (now - t) * 1e9 / N

# 3) 经过 kernel_sleep 钩子的 sleep(0)：每次 = rb_funcall + 2 次切换
class CountingScheduler
  attr_reader :calls
  def initialize = @calls = 0
  def fiber(&b) = Fiber.new(blocking: false, &b)
  def io_wait(io, ev, t = nil) = (io.wait(ev, t); ev)
  def block(*) = true
  def unblock(*) = true
  def close = true
  def kernel_sleep(_d = nil) = (@calls += 1; Fiber.yield; true)
end
s = CountingScheduler.new
Fiber.set_scheduler(s)
g = Fiber.new(blocking: false) { loop { sleep 0 } }
t = now; N.times { g.resume }; hooked = (now - t) * 1e9 / N
Fiber.set_scheduler(nil)

printf("plain method call      %7.1f ns\n", base_call)
printf("raw Fiber.yield/resume %7.1f ns\n", raw_switch)
printf("sleep(0) via hook      %7.1f ns  (hook calls: %d)\n", hooked, s.calls)
printf("hook overhead          %7.1f ns  (= hooked - raw switch)\n", hooked - raw_switch)
