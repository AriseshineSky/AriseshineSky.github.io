# fork 之后 COW 到底共享了多少？四种情形对比。
# 用法：RAILS_ENV=production ruby cow_lab.rb
FIELDS = %w[Rss Pss Shared_Clean Shared_Dirty Private_Dirty]

def rollup(pid)
  h = Hash.new(0)
  File.readlines("/proc/#{pid}/smaps_rollup").each do |l|
    h[$1] = $2.to_i if l =~ /^(#{FIELDS.join("|")}):\s+(\d+) kB/
  end
  h
end

def fmt(h) = FIELDS.map { |f| "#{f}=#{h[f] / 1024}MB" }.join(" ")

t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
require "./config/environment"
puts format("parent after boot: %s  (boot %.2fs)", fmt(rollup(Process.pid)),
            Process.clock_gettime(Process::CLOCK_MONOTONIC) - t0)

def run_case(name, n: 4, pre_fork_gc: false, child_gc: false)
  if pre_fork_gc
    4.times { GC.start(full_mark: true, immediate_sweep: true) }
    GC.compact
  end
  pids = n.times.map do
    fork do
      if child_gc
        4.times { GC.start(full_mark: true, immediate_sweep: true) }
        GC.compact
      end
      sleep 60
    end
  end
  sleep 1.5
  sums = pids.map { |p| rollup(p) }.reduce(Hash.new(0)) { |a, h| a.merge(h) { |_, x, y| x + y } }
  puts format("%-26s children=%d  ΣRss=%4d MB  ΣPss=%4d MB  ΣPrivate_Dirty=%4d MB",
              name, n, sums["Rss"] / 1024, sums["Pss"] / 1024, sums["Private_Dirty"] / 1024)
ensure
  Array(pids).each { |p| Process.kill("KILL", p) rescue nil }
  Array(pids).each { |p| Process.wait(p) rescue nil }
end

run_case("fork, no GC", child_gc: false, pre_fork_gc: false)
run_case("fork, GC in each child", child_gc: true, pre_fork_gc: false)
run_case("GC.compact -> fork, no GC", child_gc: false, pre_fork_gc: true)
run_case("GC.compact -> fork, GC in child", child_gc: true, pre_fork_gc: true)