FIELDS = %w[Rss Pss Private_Dirty]
def rollup(pid)
  h = Hash.new(0)
  File.readlines("/proc/#{pid}/smaps_rollup").each { |l| h[$1] = $2.to_i if l =~ /^(#{FIELDS.join("|")}):\s+(\d+) kB/ }
  h
end
def fmt(h) = FIELDS.map { |f| "#{f}=#{h[f] / 1024}MB" }.join(" ")

# 1) 50 个线程的代价（VM 栈预留 1MB/线程）
require "./config/environment"
st = ->(k) { File.read("/proc/self/status")[/#{k}:\s+(\d+)/, 1].to_i / 1024 }
rss0, vm0 = st.("VmRSS"), st.("VmSize")
ts = 50.times.map { Thread.new { sleep 60 } }
sleep 0.3
rss1, vm1 = st.("VmRSS"), st.("VmSize")
puts format("threads:       50 个线程  RSS %+d MB  VmSize %+d MB  (每线程 VmSize %+.1f MB)", rss1 - rss0, vm1 - vm0, (vm1 - vm0) / 50.0)
ts.each(&:kill)

# 2) 四个独立 exec：没有共享
pids = 4.times.map { Process.spawn({ "RAILS_ENV" => "production" }, RbConfig.ruby, "hold.rb", chdir: __dir__) }
sleep 6
sums = pids.map { |p| rollup(p) }.reduce(Hash.new(0)) { |a, h| a.merge(h) { |_, x, y| x + y } }
puts format("4 exec:        跟 Rss=%4d MB  Pss=%4d MB  Private_Dirty=%4d MB", sums["Rss"]/1024, sums["Pss"]/1024, sums["Private_Dirty"]/1024)
pids.each { |p| Process.kill("KILL", p) rescue nil; Process.wait(p) rescue nil }

# 3) 四个 fork（不 GC）：共享
pids = 4.times.map { fork { sleep 60 } }
sleep 1.5
sums = pids.map { |p| rollup(p) }.reduce(Hash.new(0)) { |a, h| a.merge(h) { |_, x, y| x + y } }
puts format("4 fork no-GC:  跟 Rss=%4d MB  Pss=%4d MB  Private_Dirty=%4d MB", sums["Rss"]/1024, sums["Pss"]/1024, sums["Private_Dirty"]/1024)
pids.each { |p| Process.kill("KILL", p) rescue nil; Process.wait(p) rescue nil }
