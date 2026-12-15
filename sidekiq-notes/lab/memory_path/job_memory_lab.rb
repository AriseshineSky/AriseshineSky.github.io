#!/usr/bin/env ruby
# frozen_string_literal: true

# 一个最小 job 的内存取用/释放观察脚本（Ruby 3.3.8 / Linux）。
#
#   ruby sidekiq-notes/lab/memory_path/job_memory_lab.rb
#
# 场景 1 模拟 Sidekiq server 拿到一条 job JSON 后的全部动作：
#   BRPOP 返回的 JSON 字符串 → JSON.parse → 作业对象 → 作业体分配
#   （2000 个小 Hash/字符串 + 100 个 2 KiB 字符串 + 1 个 40 MiB 大字符串）
#   → 丢掉引用 → GC。
# 场景 2 分配大量短命对象，观察 Ruby 堆页什么时候真的还回内核（tomb → munmap）。
#
# 注意：40 MiB 字符串超过 glibc 32 MiB 的 max mmap threshold，保证走 mmap，
# 这样 free 时能立刻 munmap；2 KiB 字符串留在 arena 里，用来对比"小块不还"。

require "json"
require "objspace"

$stdout.sync = true

def rss_kb
  File.read("/proc/self/status")[/VmRSS:\s+(\d+)/, 1].to_i
end

KEYS = %i[
  heap_live_slots heap_free_slots heap_allocated_pages
  heap_eden_pages heap_tomb_pages malloc_increase_bytes
  total_allocated_objects minor_gc_count major_gc_count
].freeze

def snap(label)
  s = GC.stat
  body = KEYS.map { |k| "#{k}=#{s[k]}" }.join(" ")
  puts format("%-26s rss=%6d KB  %s", label, rss_kb, body)
end

def quiet_gc(n = 1)
  n.times { GC.start(full_mark: true, immediate_sweep: true) }
end

class HeavyJob
  attr_accessor :jid, :_context

  def perform(args)
    rows = Array.new(2000) { |i| {"id" => i, "name" => "row-#{i}" + "x" * 40} }
    blobs = Array.new(100) { |i| ("b" * 2048) + i.to_s }
    huge = "z" * 40_000_000
    rows.sum { |r| r["name"].bytesize } + blobs.sum(&:bytesize) + huge.bytesize + args.size
  end
end

def run_one(jobstr)
  job_hash = JSON.parse(jobstr)
  klass = Object.const_get(job_hash["class"])
  instance = klass.new
  instance.jid = job_hash["jid"]
  instance.perform(job_hash["args"])
  nil
end

def make_garbage
  Array.new(800_000) { Object.new }
end

payload = {
  "class" => "HeavyJob",
  "jid" => "0123456789abcdef01234567",
  "queue" => "default",
  "args" => 30.times.map { |i| {"id" => i, "email" => "user#{i}@example.com", "note" => "n" * 60} },
  "retry" => true,
  "created_at" => 1_700_000_000_000
}
jobstr = JSON.generate(payload)

quiet_gc(2)
GC.compact
quiet_gc(1)

puts "== 场景 1：一条 job 的申请与释放 =="
puts "jobstr bytes=#{jobstr.bytesize} memsize=#{ObjectSpace.memsize_of(jobstr)}"
snap("baseline")
run_one(jobstr)
snap("after job (before GC)")
quiet_gc(3)
snap("after GC.start x3")
GC.compact
snap("after GC.compact")

puts
puts "== 场景 2：80 万短命对象，观察堆页归还 =="
snap("baseline")
make_garbage
snap("after 800k Object.new")
quiet_gc(3)
snap("after GC.start x3")
