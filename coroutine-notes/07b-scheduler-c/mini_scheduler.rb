# 最小 Fiber::Scheduler：只为观察 C 层钩子被谁调用
#
# 配套文章：/posts/ruby-fiber-scheduler-c-internals/
# 运行：ruby coroutine-notes/07b-scheduler-c/mini_scheduler.rb
#
# 只实现 io_wait / kernel_sleep（block/unblock 仅为通过 Fiber.set_scheduler 的校验）。
# C 侧的必选清单见 scheduler.c:409；每个钩子在那里都是一次 rb_funcall。
class MiniScheduler
  attr_reader :log

  def initialize
    @log = Hash.new(0)
    @ready = []     # 可立即 resume 的 fiber
    @waiting = []   # [fiber, io, events, deadline]
  end

  def fiber(&blk)
    @log[:fiber] += 1
    f = Fiber.new(blocking: false, &blk)
    @ready << f
    f
  end

  def io_wait(io, events, timeout = nil)
    @log[:io_wait] += 1
    @waiting << [Fiber.current, io, events, timeout && now + timeout]
    Fiber.yield
    events
  end

  def kernel_sleep(duration = nil)
    @log[:kernel_sleep] += 1
    @waiting << [Fiber.current, nil, 0, duration && now + duration]
    Fiber.yield
    true
  end

  # 仅为通过 verify_interface；真实调度器要在这里挂起/唤醒 fiber
  def block(*) = (@log[:block] += 1; true)
  def unblock(*) = (@log[:unblock] += 1; true)
  def close = @log[:close] += 1

  def run
    loop do
      while (f = @ready.shift) do f.resume if f.alive? end
      break if @waiting.empty?

      deadline = @waiting.map { |w| w[3] }.compact.min
      timeout = deadline ? [deadline - now, 0].max : nil
      readers = @waiting.select { |w| w[1] && (w[2] & IO::READABLE) != 0 }.map { |w| w[1] }
      writers = @waiting.select { |w| w[1] && (w[2] & IO::WRITABLE) != 0 }.map { |w| w[1] }
      ready = (readers.any? || writers.any?) ? IO.select(readers, writers, nil, timeout) : (sleep(timeout || 0.001); nil)

      t = now
      due = []
      @waiting = @waiting.reject do |f, io, ev, d|
        hit = (io && ready && ((ready[0] || []).include?(io) || (ready[1] || []).include?(io))) ||
              (d && d <= t)
        due << f if hit
        hit
      end
      due.each { |f| @ready << f if f.alive? }
    end
  end

  private

  def now = Process.clock_gettime(Process::CLOCK_MONOTONIC)
end

if __FILE__ == $PROGRAM_NAME
  scheduler = MiniScheduler.new
  Fiber.set_scheduler(scheduler)

  r, w = IO.pipe
  Fiber.schedule do
    Thread.new { sleep 0.01; w.write("hello") }
    raise "bad" unless r.read(5) == "hello"
    sleep 0.01
  end

  scheduler.run
  Fiber.set_scheduler(nil)
  p scheduler.log   # => {:fiber=>1, :io_wait=>1, :kernel_sleep=>1, :close=>1}
end
