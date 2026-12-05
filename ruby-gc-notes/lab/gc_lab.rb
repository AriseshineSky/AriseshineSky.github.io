#!/usr/bin/env ruby
# frozen_string_literal: true
#
# gc_lab —— 用用户态 API 观察 CRuby GC 的真实行为（Ruby 3.x，本机 3.3.8 验证）
#
#   ruby gc_lab.rb size        # 字符串长度 → slot 分档（size pool / malloc）
#   ruby gc_lab.rb trigger     # 四条触发线里的两条：短命对象 / oldmalloc
#   ruby gc_lab.rb aging       # 晋升到底由 minor 还是所有 GC 推动
#   ruby gc_lab.rb sweep       # 惰性清扫 vs 立即清扫（要撑大堆才看得出）
#   ruby gc_lab.rb fragment    # 碎片与 GC.compact / verify_compaction_references
#   ruby gc_lab.rb profiler    # 每次 GC 的耗时表 + 累计时间
#   ruby gc_lab.rb hotspot     # 分配热点（按 文件:行号）
#   ruby gc_lab.rb stat        # 日常该看的 12 个 GC.stat 键
require 'objspace'
require 'json'

def st(*keys) = keys.to_h { |k| [k, GC.stat[k]] }
def rss_kb = File.read('/proc/self/status')[/VmRSS:\s+(\d+)/, 1].to_i

def size
  puts '字符串长度 → slot 分档（本机实测）'
  [15, 16, 55, 56, 150, 200, 201, 601, 620].each do |n|
    d = JSON.parse(ObjectSpace.dump('x' * n))
    printf("  len=%-4d slot_size=%-4d embedded=%s\n", n, d['slot_size'], d['embedded'] ? 'true' : 'false (malloc)')
  end
  puts '  规律：≤15 → 40 B；16–55 → 80 B；56–149 → 160 B；150–200 → 320 B；'
  puts '        201–~610 → 640 B；再大就 embedded=false，载荷搬到 malloc'
end

def trigger
  b = st(:minor_gc_count, :major_gc_count)
  100_000.times { Object.new }
  a = st(:minor_gc_count, :major_gc_count)
  puts "10 万个短命 Object.new：minor +#{a[:minor_gc_count] - b[:minor_gc_count]}, major +#{a[:major_gc_count] - b[:major_gc_count]}"

  b = st(:minor_gc_count, :major_gc_count)
  keep = []
  6_000.times { keep << ('z' * 10_000) }
  a = st(:minor_gc_count, :major_gc_count)
  puts "6000 个 10 KB 存活字符串（≈60 MB）：minor +#{a[:minor_gc_count] - b[:minor_gc_count]}, major +#{a[:major_gc_count] - b[:major_gc_count]}"
  puts "  上一轮 major 的原因: #{GC.latest_gc_info[:major_by]}   ← 应为 :oldmalloc"
  keep.clear
end

def aging
  o = Object.new
  flags = -> { JSON.parse(ObjectSpace.dump(o))['flags'] }
  3.times { GC.start(full_mark: true) }
  puts "3 次 major 之后:     #{flags.call}"
  3.times { GC.start(full_mark: false) }
  puts "再 3 次 minor 之后:  #{flags.call}"
  puts '结论：晋升由「被标记过几次」决定，minor 与 major 都会让 age+1'
end

def sweep
  a = []
  2_000_000.times { a << Object.new }
  a.clear
  b = st(:heap_free_slots)
  GC.start(immediate_sweep: false)
  c = st(:heap_free_slots)
  j = []
  1000.times { j << Object.new }
  d = st(:heap_free_slots)
  puts "GC 前 free=#{b[:heap_free_slots]}"
  puts "惰性 GC 后 free=#{c[:heap_free_slots]}        ← 只扫了一部分"
  puts "再分配 1000 个后 free=#{d[:heap_free_slots]}  ← 清扫在分配路径上推进"
end

def fragment
  parts = []
  300_000.times { parts << ('x' * 200) }
  keep = parts.each_slice(2).map(&:first)
  parts = nil
  GC.start
  b = st(:heap_eden_pages, :heap_tomb_pages, :heap_free_slots)
  r1 = rss_kb
  moved_before = GC.stat[:total_moved_objects]
  GC.compact
  a = st(:heap_eden_pages, :heap_tomb_pages, :heap_free_slots)
  r2 = rss_kb
  puts "compact 前: eden=#{b[:heap_eden_pages]} free=#{b[:heap_free_slots]} rss=#{r1} KB"
  puts "compact 后: eden=#{a[:heap_eden_pages]} free=#{a[:heap_free_slots]} rss=#{r2} KB  moved=#{GC.stat[:total_moved_objects] - moved_before}"
  if GC.respond_to?(:verify_compaction_references)
    r = GC.verify_compaction_references(expand_heap: true, toward: :empty)
    puts "verify: 考虑 #{r[:considered].values.sum} 个，移动 #{r[:moved].values.sum} 个（T_SYMBOL 等 pinned 动不了）"
  end
  keep.clear
end

def profiler
  GC::Profiler.enable
  10.times { 50_000.times { Object.new } }
  table = GC::Profiler.result.split("\n")
  puts table.first(8)
  puts "…"
  puts "GC.stat[:time] 累计 = #{GC.stat[:time]} ms，GC 次数 = #{GC.stat[:count]}"
  GC::Profiler.disable
end

def hotspot
  ObjectSpace.trace_object_allocations_start
  keep = []
  2_000.times { keep << ('x' * 50) }
  def noisy(arr) = 1_000.times { arr << ('y' * 50) }
  noisy(keep)
  ObjectSpace.trace_object_allocations_stop
  counts = Hash.new(0)
  keep.each do |s|
    f = ObjectSpace.allocation_sourcefile(s)
    l = ObjectSpace.allocation_sourceline(s)
    counts["#{File.basename(f)}:#{l}"] += 1 if f
  end
  counts.sort_by { |_, v| -v }.first(3).each { |k, c| puts "  #{k} → #{c} 个" }
  puts '  注意：这个 API 只能统计「还活着」的对象，早被回收的数不到'
end

def stat
  keys = %i[count minor_gc_count major_gc_count heap_live_slots old_objects
            heap_eden_pages heap_tomb_pages heap_free_slots
            malloc_increase_bytes oldmalloc_increase_bytes
            remembered_wb_unprotected_objects time marking_time]
  st(*keys).each { |k, v| printf("  %-36s %s\n", k, v) }
  puts "  latest_gc_info: #{GC.latest_gc_info.slice(:major_by, :gc_by)}"
end

case ARGV[0]
when 'size' then size
when 'trigger' then trigger
when 'aging' then aging
when 'sweep' then sweep
when 'fragment' then fragment
when 'profiler' then profiler
when 'hotspot' then hotspot
when 'stat' then stat
else
  puts <<~USAGE
    用法: ruby gc_lab.rb <size|trigger|aging|sweep|fragment|profiler|hotspot|stat>
      size      字符串长度 → slot 分档（40/80/160/320/640 或 malloc）
      trigger   短命对象与 oldmalloc 两条触发线，附 major_by
      aging     晋升由什么推动（3 次 major vs 3 次 minor）
      sweep     惰性清扫（2M 对象撑大堆）
      fragment  碎片与 GC.compact / verify_compaction_references
      profiler  每次 GC 的耗时表
      hotspot   分配热点（文件:行号）
      stat      日常该看的 GC.stat 键
  USAGE
end
