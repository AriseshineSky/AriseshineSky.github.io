target = ARGV[0] == "lean" ? "./sidekiq_boot.rb" : "./config/environment"
t0 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
require target
t1 = Process.clock_gettime(Process::CLOCK_MONOTONIC)
st = File.read("/proc/self/status")
hwm = st[/VmHWM:\s+(\d+)/, 1].to_i / 1024
rss = st[/VmRSS:\s+(\d+)/, 1].to_i / 1024
GC.start
st2 = File.read("/proc/self/status")
rss2 = st2[/VmRSS:\s+(\d+)/, 1].to_i / 1024
puts format("boot=%5.2fs  VmHWM=%4d MB  RSS_after_GC=%4d MB  threads=%d  gems=%d",
            t1 - t0, hwm, rss2, Thread.list.size, Gem.loaded_specs.size)
