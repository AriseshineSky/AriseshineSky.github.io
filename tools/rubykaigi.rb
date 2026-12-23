#!/usr/bin/env ruby
# frozen_string_literal: true

# rubykaigi.rb — RubyKaigi 2023–2026 频道素材同步、字幕归档与覆盖度报表
#
# 数据流：
#   YouTube 播放列表 (yt-dlp) → _data/rubykaigi.yml（机械字段自动同步，人工字段保留）
#   字幕 → talks/rubykaigi/<year>/<id>.md（仓库 .gitignore 已排除，可再生）
#
# 用法：
#   ruby tools/rubykaigi.rb sync [--dry-run]       # 抓 4 届播放列表，合并进 _data/rubykaigi.yml
#   ruby tools/rubykaigi.rb fetch [--year 2026] [--id <id>] [--force]
#   ruby tools/rubykaigi.rb distill <video-id>     # 去时间戳纯文本
#   ruby tools/rubykaigi.rb status                 # 覆盖度报表
#
# 依赖：yt-dlp（路径可用 RUBYKAIGI_YTDLP 覆盖）；其余只用标准库。

require "yaml"
require "json"
require "open3"
require "fileutils"
require "optparse"
require "time"

ROOT = File.expand_path("..", __dir__)
REGISTRY = File.join(ROOT, "_data", "rubykaigi.yml")
TALKS_DIR = File.join(ROOT, "talks", "rubykaigi")
YTDLP = ENV.fetch("RUBYKAIGI_YTDLP") do
  ["~/.local/bin/yt-dlp", "~/.local/opt/yt-dlp/bin/yt-dlp"].map { |p| File.expand_path(p) }.find { |p| File.executable?(p) } || "yt-dlp"
end
MANUAL_KEYS = %w[topics status post takeaway summary_zh summary_en].freeze

def load_registry
  YAML.load_file(REGISTRY)
end

def save_registry(data)
  File.write(REGISTRY, YAML.dump(data))
end

def yt_dlp(args, timeout: 180)
  out, err, st = Open3.capture3(YTDLP, "--no-warnings", *args)
  [out, err, st.success?]
rescue StandardError => e
  ["", e.message, false]
end

def secs_to_dur(s)
  n = s.to_i
  return "" if n <= 0

  h = n / 3600
  m = (n % 3600) / 60
  sec = n % 60
  h.positive? ? format("%d:%02d:%02d", h, m, sec) : format("%d:%02d", m, sec)
end

def clean_yt_title(t)
  t.sub(/\A(?:\[(?:EN|JA|EN\/JA|Keynote)\]\s*)+/, "").strip
end

def parse_speakers(t)
  return [] unless t.include?(" / ")

  sp = t.rsplit(" / ", 2).last
  name = sp.gsub(/@[A-Za-z0-9_.-]+/, "").strip
  name.empty? ? [] : [name]
end

def auto_topics(title, abstract, yt)
  s = "#{title} #{abstract} #{yt}".downcase
  rules = {
    "jit-vm" => /\b(jit|yjit|zjit|rjit|bytecode|iseq|compiler|deoptimi|virtual machine|ast\b|my own ruby|invariants)\b/,
    "gc-memory" => /\b(gc\b|garbage|mmtk|allocat|memory|leak|stack scanning|write barrier|instance variable|object shape|red-black|string)\b/,
    "concurrency" => /\b(ractor|gvl|thread|fiber|scheduler|continuation|pidfd|async|concurren|namespace|box\b|multiverse|parallel)\b/,
    "parser-types" => /\b(parser|parsing|prism|lrama|grammar|lexer|syntax|regexp|regex|rbs|typeprof|steep|sorbet|type|typing|dsl|operator)\b/,
    "web-io" => /\b(http|socket|tcp|quic|falcon|rack|happy eyeballs|timeout|connection|cdn|network)\b/,
    "tooling" => /\b(profil|debug|rubocop|lsp|language server|index|test|build system|bazel|homebrew|benchmark|observab|tracepoint|documentation|repl|irb|require hook)\b/,
    "ecosystem" => /\b(bundler|rubygems|gem\b|release|sigstore|credential|secret|supply chain|fat gem|package manager|mcp|llm|ai\b|agent)\b/,
    "embedded-wasm" => /\b(picoruby|mruby|wasm|webassembly|microcontroller|esp32|z80|nes\b|snes|dreamcast|wii|edge|iot|mqtt|embedded|cygwin|doom|standalone|ffi|c extension|c\+\+|toolchain)\b/,
    "security" => /\b(security|redos|trojan|attack|vulnerab|encrypt|asan|memory safety)\b/
  }
  hits = rules.select { |_, re| s.match?(re) }.keys
  hits.empty? ? ["language"] : hits.first(3)
end

def cmd_sync(dry_run: false)
  data = load_registry
  existing = data["talks"].to_h { |t| [t["id"], t] }
  changed = 0
  data["playlists"].each do |pl|
    out, err, ok = yt_dlp(["--flat-playlist", "--print", "%(id)s\t%(duration)s\t%(title)s",
                           "https://www.youtube.com/playlist?list=#{pl['id']}"])
    unless ok
      warn "playlist #{pl['slug']} 同步失败: #{err.lines.first&.strip}"
      next
    end
    rows = out.lines.map { |l| l.chomp.split("\t", 3) }.select { |r| r.size == 3 }
    pl["videos"] = rows.size
    rows.each do |vid, dur, yt_title|
      old = existing[vid]
      if old
        new_dur = secs_to_dur(dur)
        if old["duration"] != new_dur
          old["duration"] = new_dur
          changed += 1
        end
        next
      end
      keynote = yt_title.include?("[Keynote]")
      title = clean_yt_title(yt_title)
      t = {
        "id" => vid, "playlist" => pl["slug"], "year" => pl["year"],
        "kind" => title.include?("Lightning Talks") ? "lightning" : (keynote ? "keynote" : "talk"),
        "title" => title,
        "speakers" => parse_speakers(yt_title),
        "duration" => secs_to_dur(dur),
        "language" => yt_title.include?("[JA]") ? "JA" : "EN",
        "url" => nil, "video" => "https://www.youtube.com/watch?v=#{vid}",
        "slides" => [], "abstract" => "",
        "topics" => auto_topics(title, "", yt_title),
        "status" => "todo",
        "transcript" => "talks/rubykaigi/#{pl['year']}/#{vid}.md"
      }
      t["keynote"] = true if keynote
      data["talks"] << t
      existing[vid] = t
      changed += 1
    end
  end
  data["talks"].sort_by! { |t| [-t["year"].to_i, t["playlist"]] }
  if dry_run
    puts "dry-run: #{changed} 处机械字段会更新"
  else
    save_registry(data)
    puts "已更新 #{REGISTRY}：#{changed} 处变更，共 #{data['talks'].size} 条"
  end
end

def vtt_to_lines(vtt)
  lines = []
  last = nil
  vtt.each_line do |raw|
    if (m = raw.match(/\A(\d{2}):(\d{2}):(\d{2})\.\d+ -->/))
      lines << [m[1].to_i * 3600 + m[2].to_i * 60 + m[3].to_i, nil]
    elsif !raw.strip.empty? && !raw.start_with?("WEBVTT", "Kind:", "Language:", "NOTE") && !raw.include?("-->")
      text = raw.gsub(/<[^>]+>/, "").gsub("&amp;", "&").gsub("&#39;", "'").gsub("&quot;", '"').strip
      next if text.empty? || text == last

      last = text
      if lines.last && lines.last[1].nil?
        lines.last[1] = text
      else
        lines << [nil, text]
      end
    end
  end
  out = []
  cur = 0
  lines.each do |secs, text|
    next unless text

    cur = secs if secs
    h = cur / 3600
    m = (cur % 3600) / 60
    s = cur % 60
    out << (h.positive? ? format("[%d:%02d:%02d] %s", h, m, s, text) : format("[%d:%02d] %s", m, s, text))
  end
  out.empty? ? nil : out.join("\n")
end

def fetch_transcript(vid, lang)
  dir = File.join(Dir.tmpdir, "rubykaigi-#{vid}-#{Process.pid}")
  FileUtils.mkdir_p(dir)
  args = [YTDLP, "--skip-download", "--write-subs", "--write-auto-subs", "--sub-langs", lang,
          "--sub-format", "vtt/best", "--ignore-no-formats-error", "--no-warnings",
          "--socket-timeout", "15", "--extractor-args", "youtube:player_client=ios,web_embedded",
          "--output", File.join(dir, "%(id)s"), "https://www.youtube.com/watch?v=#{vid}"]
  out, err, ok = yt_dlp(args, timeout: 90)
  path = Dir[File.join(dir, "*.vtt")].first
  return [:ok, File.read(path)] if path

  return [:rate_limited, nil] if (out + err).match?(/429|Too Many Requests|not a bot/i)

  [:none, nil]
ensure
  FileUtils.rm_rf(dir) if dir
end

def cmd_fetch(year: nil, id: nil, force: false)
  data = load_registry
  talks = data["talks"]
  talks = talks.select { |t| t["year"].to_i == year } if year
  talks = talks.select { |t| t["id"].start_with?(id) } if id
  talks = talks.select { |t| force || !File.exist?(File.join(ROOT, t["transcript"].to_s)) }
  abort "没有需要抓的字幕" if talks.empty?

  done = 0
  talks.each_with_index do |t, i|
    langs = t["language"] == "JA" ? %w[ja en] : %w[en-orig en]
    body = nil
    used = nil
    langs.each do |lang|
      status, raw = fetch_transcript(t["id"], lang)
      if status == :ok
        body = vtt_to_lines(raw)
        used = lang if body
        break if body
      elsif status == :rate_limited
        puts "  [#{i + 1}/#{talks.size}] 限流，跳过 #{t['id']}"
        sleep 15
        break
      end
    end
    unless body
      puts "  [#{i + 1}/#{talks.size}] 无字幕 #{t['id']}"
      next
    end
    path = File.join(ROOT, t["transcript"].to_s)
    FileUtils.mkdir_p(File.dirname(path))
    File.write(path, <<~MD)
      <!-- rubykaigi transcript
      video: #{t['id']}
      title: #{t['title']}
      playlist: #{t['playlist']}
      url: #{t['video']}
      captions: #{used}
      fetched: #{Time.now.strftime('%Y-%m-%d')}
      -->

      # #{t['title']}

      #{body}
    MD
    done += 1
    puts "  [#{i + 1}/#{talks.size}] OK #{t['id']} (#{used}, #{body.lines.size} 行)"
    sleep 2
  end
  puts "完成：新增 #{done}/#{talks.size} 份字幕"
end

def cmd_distill(id)
  data = load_registry
  t = data["talks"].find { |x| x["id"].start_with?(id) } or abort "未知 id: #{id}"
  path = File.join(ROOT, t["transcript"].to_s)
  abort "还没有字幕：ruby tools/rubykaigi.rb fetch --id #{t['id']}" unless File.exist?(path)
  text = File.read(path).sub(/<!--.*?-->/m, "").sub(/\A# .*\n/, "")
  puts text.lines.map { |l| l.sub(/\A\[\d+:\d{2}(?::\d{2})?\]\s*/, "").strip }.reject(&:empty?).join(" ")
end

def cmd_status
  data = load_registry
  talks = data["talks"]
  puts "RubyKaigi 专栏素材：#{talks.size} 条"
  puts format("%-6s %5s %5s %6s %8s %6s", "year", "talks", "read", "post", "transcript", "take")
  data["playlists"].sort_by { |p| -p["year"].to_i }.each do |pl|
    list = talks.select { |t| t["playlist"] == pl["slug"] }
    tr = list.count { |t| File.exist?(File.join(ROOT, t["transcript"].to_s)) }
    puts format("%-6d %5d %5d %6d %8d %6d", pl["year"], list.size,
                list.count { |t| t["status"] == "read" }, list.count { |t| t["status"] == "post" },
                tr, list.count { |t| !t["takeaway"].to_s.empty? })
  end
end

cmd = ARGV.shift
case cmd
when "sync"
  dry = ARGV.delete("--dry-run")
  cmd_sync(dry_run: !dry.nil?)
when "fetch"
  opts = { year: nil, id: nil, force: false }
  OptionParser.new do |o|
    o.on("--year YEAR", Integer) { |v| opts[:year] = v }
    o.on("--id ID") { |v| opts[:id] = v }
    o.on("--force") { opts[:force] = true }
  end.parse!(ARGV)
  cmd_fetch(**opts)
when "distill"
  cmd_distill(ARGV.shift || abort("用法: ruby tools/rubykaigi.rb distill <video-id>"))
when "status"
  cmd_status
else
  abort "用法: ruby tools/rubykaigi.rb sync|fetch|distill|status"
end
