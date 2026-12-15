#!/usr/bin/env ruby
# frozen_string_literal: true

# 只读队列探针：只发 INFO / TYPE / GET / LLEN / LINDEX / ZCARD / SMEMBERS /
# SSCAN / HGETALL，不写任何 key，可以放心在生产里跑。
#
#   REDIS_URL=redis://... ruby queue_probe.rb
#
# 在读不到 REDIS_URL 的机器上，把它塞进 worker 进程里跑（gem 依赖现成的）：
#
#   kubectl -n <ns> exec -i <pod> -- bundle exec ruby - < queue_probe.rb
#
# 想知道「新来的 job 要排多久」，跑两次对比 oldest_age 的增量或队列长度的增量；
# 单次快照只能给出「此刻最老的 job 已经等了多久」。

require "redis"
require "json"
require "time"

URL = ENV["REDIS_URL"].to_s
abort "REDIS_URL 未设置" if URL.empty?

def section(title)
  puts "\n== #{title} =="
end

def safe(label)
  yield
rescue StandardError => e
  puts "#{label}: ERROR #{e.class}: #{e.message}"
  nil
end

r = Redis.new(url: URL, timeout: 5, reconnect_attempts: 1)
puts "REDIS_URL=#{URL.sub(%r{(://[^:]*:)[^@]*@}, '\1***@')}"

section "server"
info = safe("INFO") { r.info } || {}
%w[redis_version used_memory_human maxmemory_human maxmemory_policy
   connected_clients blocked_clients instantaneous_ops_per_sec
   keyspace_hits keyspace_misses evicted_keys rejected_connections].each do |k|
  puts format("  %-28s %s", k, info[k]) if info[k]
end

section "counters"
%w[stat:processed stat:failed].each do |k|
  puts format("  %-28s %s", k, safe(k) { r.get(k) })
end
{ "retry" => :zset, "schedule" => :zset, "dead" => :zset, "processes" => :set }.each do |key, kind|
  size = safe(key) { kind == :zset ? r.zcard(key) : r.scard(key) }
  puts format("  %-28s %s", "#{key} (size)", size)
end

section "queues"
queues = safe("queues") { r.smembers("queues") } || []
now = Time.now.to_f
queues.sort.each do |q|
  rname = "queue:#{q}"
  len = safe(rname) { r.llen(rname) }.to_i
  oldest = len.positive? ? safe(rname) { r.lindex(rname, -1) } : nil
  next if oldest.nil?

  job = (JSON.parse(oldest) rescue nil) || {}
  # 右端（-1）是最先入队的：client 用 LPUSH，fetcher 用 BRPOP 从右侧取。
  age = job["enqueued_at"] ? (now - job["enqueued_at"].to_f) : nil
  puts format("  %-34s len=%-6d oldest_age=%-9s class=%s",
              q, len, age ? format("%.1fs", age) : "n/a", job["wrapped"] || job["class"])
end

section "processes"
ids = safe("processes") { r.smembers("processes") } || []
puts "  registered: #{ids.size}"
ids.sort.each do |id|
  h = safe(id) { r.hgetall(id) } || {}
  meta = (JSON.parse(h["info"].to_s) rescue nil) || {}
  beat = h["beat"].to_f
  beat_age = beat.positive? ? format("%.1fs", Time.now.to_f - beat) : "?"
  # 两个 capsule 就是两段并发：业务队列 + 存活探针各自的池。
  puts format("  %-52s busy=%-4s concurrency=%-3s beat_ago=%-8s capsules=%s",
              id, h["busy"], meta["concurrency"], beat_age, (meta["weights"] || {}).size)
  puts format("      queues=%s", Array(meta["queues"]).join(","))
end

section "cron"
# sidekiq-cron 2.x 把作业存在 hash 里（namespaced 时是 cron_jobs:default），
# 老版本是 set；两种都试一下，拿不到就算了。
cron = safe("cron") { r.hgetall("cron_jobs") }
if cron.is_a?(Hash)
  cron.each do |name, payload|
    j = (JSON.parse(payload) rescue nil) || {}
    puts format("  %-40s %s", name, j["cron"])
  end
elsif cron.is_a?(Array)
  cron.each { |entry| puts "  #{entry}" }
end
