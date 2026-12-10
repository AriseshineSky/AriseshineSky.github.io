#!/usr/bin/env ruby
# frozen_string_literal: true

# rails_talks.rb — @railsofficial 频道素材同步、字幕归档与覆盖度报表
#
# 这个脚本只做“机械劳动”：抓频道里的播放列表、每场 talk 的元数据、把字幕存进仓库。
# 归纳与判断留给文章。除标准库外不依赖任何东西；抓字幕复用 pi 的 youtube-transcript
# skill（node），可用环境变量 RAILS_TALKS_TRANSCRIPT_JS 指向别的实现。
#
# 素材来源（见 SOURCES）：
#   official  —— @railsofficial：Rails World 2023–2026、Rails in Focus、On Rails Podcast、教程
#   confreaks —— @confreaks：RailsConf 存档（2012–2025），同一播放列表里常混着别的会议，按会议名剔除
#
# 用法：
#   ruby tools/rails_talks.rb sync                 # 抓官方频道 → 更新 _data/rails_talks.yml（保留人工字段）
#   ruby tools/rails_talks.rb sync --source confreaks --year 2016   # 只同步 Confreaks 的 RailsConf 2016
#   ruby tools/rails_talks.rb sync --playlist railsconf-2016        # 只同步一个播放列表（slug/id/URL）
#   ruby tools/rails_talks.rb sync --source official --source confreaks
#   ruby tools/rails_talks.rb sync --dry-run       # 只看会有什么变化，不写文件
#   ruby tools/rails_talks.rb sync --no-describe   # 不访问视频页，讲者只按标题猜
#   ruby tools/rails_talks.rb fetch --year 2026    # 抓某一年的字幕到 talks/<year>/<id>.md
#   ruby tools/rails_talks.rb fetch --missing      # 只抓还没归档的字幕（默认）
#   ruby tools/rails_talks.rb fetch --id vDjW_dRyKXY --force
#   ruby tools/rails_talks.rb distill <video-id>   # 去掉时间戳的纯文本，方便阅读/喂给模型
#   ruby tools/rails_talks.rb status               # 覆盖度报表：每年多少场、多少已归档、多少已成篇
#   ruby tools/rails_talks.rb set --json u.json     # 回填 status / post / takeaway 等人工字段
#   ruby tools/rails_talks.rb describe             # 先抓官方元数据（发布日期/讲者/摘要）到 .cache
#
# 数据流：
#   频道页/播放列表页（HTML + Innertube continuation）
#     → _data/rails_talks.yml（唯一事实来源，专栏首页和文章都从这里读）
#     → talks/<year>/<video-id>.md（字幕归档，_config.yml 里已排除，不进站点）

require "json"
require "cgi"
require "net/http"
require "uri"
require "yaml"
require "rexml/document"
require "fileutils"
require "time"
require "optparse"
require "tmpdir"

ROOT = File.expand_path("..", __dir__)
REGISTRY = File.join(ROOT, "_data", "rails_talks.yml")
TALKS_DIR = File.join(ROOT, "talks")
CACHE_DIR = File.join(ROOT, ".cache", "rails_talks")

# 每个来源 = 一个频道 + 一个播放列表过滤器。
# match 为 nil 表示整个频道都算（官方频道只有 8 个播放列表）；confreaks 有 349 个，
# 只取 RailsConf 系列，否则会把 DjangoCon、PowerShell Summit 全抓进来。
SOURCES = {
  "official" => {
    "label" => "@railsofficial",
    "channel" => "https://www.youtube.com/@railsofficial",
    "match" => nil
  },
  "confreaks" => {
    "label" => "@confreaks",
    "channel" => "https://www.youtube.com/@confreaks",
    "match" => /rails ?conf/i
  }
}.freeze
CHANNEL = SOURCES["official"]["channel"]
UA = "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 " \
     "(KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36"
# 新客户端版本的 continuation 请求要带上 clientVersion，否则返回空
CLIENT_VERSION = "2.20240903.00.00"
# 工具路径允许几个常见安装位置（机器换过目录，写死一个会直接 abort）
def first_existing(*paths)
  paths.map { |p| File.expand_path(p) }.find { |p| File.exist?(p) }
end

TRANSCRIPT_JS = ENV.fetch("RAILS_TALKS_TRANSCRIPT_JS") do
  first_existing("~/.pi/agent/skills/youtube-transcript/transcript.js",
                 "~/.pi/agent/skills/pi-skills/youtube-transcript/transcript.js") ||
    File.expand_path("~/.pi/agent/skills/youtube-transcript/transcript.js")
end
# 字幕有两个后端：
#   ytdlp —— 推荐。走 iOS/web_embedded player client 拿 caption track，自己解 VTT。
#            2026-12 起纯网页/innertube 抓字幕会被 bot 检查拦，node 实现经常直接失败。
#   node  —— pi 的 youtube-transcript skill（youtube-transcript-plus）。
YTDLP = ENV.fetch("RAILS_TALKS_YTDLP") do
  first_existing("~/.local/bin/yt-dlp", "~/.local/opt/yt-dlp/bin/yt-dlp") ||
    File.expand_path("~/.local/bin/yt-dlp")
end
FETCHER = ENV.fetch("RAILS_TALKS_FETCHER") do
  File.exist?(YTDLP) ? "ytdlp" : "node"
end

# 人工字段：sync 时不覆盖
MANUAL_KEYS = %w[topics status post takeaway summary_zh summary_en speakers_locked role].freeze

# 话题自动归类（只做第一遍建议，人工可改；topics 一旦手改就由 speakers_locked 之外的
# topics_locked 保护，见 merge_talk）
TOPIC_RULES = {
  "rails-core" => /active ?record|framework|railtie|engine|generator|action ?(view|text|mailer|storage|cable)|rails 8|rails 1\.0|erb|routes|migration/i,
  "hotwire"   => /hotwire|turbo|stimulus|native|offline|service worker|frontend|front-end/i,
  "runtime"   => /ruby (?:vm|internal|stability|3\.|jit|ractor|yjit)|gc\b|garbage|byter?code|parser|compiler|matz/i,
  "deployment" => /kamal|deploy|docker|container|scaling|scale|throughput|infra|ops\b|shard|replica|sqlite|production|unicorn|puma|solid (?:queue|cache|cable)/i,
  "data"      => /database|postgres|mysql|sql|index|query|schema|multi-tenant|migration|beamer/i,
  "quality"   => /test|rspec|minitest|debug|profil|slow|performance|security|passkey|encrypt|review|codebase|cop\b|rubocop|sorbet|type/i,
  "ai"        => /\bai\b|\bllm\b|agent|mcp|prompt|model context|embedding|sidekick/i,
  "ecosystem" => /rubygems|bundler|gem\b|gemfile|compact index|supply chain|maintainer|open source|community|career|team|onboarding|startup|business/i
}.freeze

module Http
  module_function

  def get(url, tries: 3, accept: "*/*")
    uri = URI(url)
    tries.times do |i|
      begin
        res = Net::HTTP.start(uri.host, uri.port, use_ssl: uri.scheme == "https",
                                               open_timeout: 20, read_timeout: 40) do |http|
          req = Net::HTTP::Get.new(uri)
          req["User-Agent"] = UA
          req["Accept"] = accept
          req["Accept-Language"] = "en-US,en;q=0.9"
          req["Accept-Encoding"] = "identity"
          req["Cookie"] = "SOCS=CAI; CONSENT=YES+1"
          http.request(req)
        end
        return res.body.to_s if res.is_a?(Net::HTTPSuccess) || res.is_a?(Net::HTTPRedirection)

        sleep(0.5 * (i + 1))
      rescue StandardError
        sleep(0.5 * (i + 1))
      end
    end
    ""
  end

  def post_json(url, payload)
    uri = URI(url)
    res = Net::HTTP.start(uri.host, uri.port, use_ssl: uri.scheme == "https",
                                           open_timeout: 20, read_timeout: 40) do |http|
      req = Net::HTTP::Post.new(uri)
      req["User-Agent"] = UA
      req["Content-Type"] = "application/json"
      req["Accept-Encoding"] = "identity"
      req.body = JSON.generate(payload)
      http.request(req)
    end
    res.is_a?(Net::HTTPSuccess) ? res.body.to_s : ""
  rescue StandardError
    ""
  end

  def initial_data(html)
    m = html.match(/var ytInitialData = (\{.*?\});<\/script>/m)
    return nil unless m

    JSON.parse(m[1])
  rescue StandardError
    nil
  end

  def player_response(html)
    m = html.match(/ytInitialPlayerResponse\s*=\s*(\{.*?\});\s*(?:var |<\/script>)/m)
    return nil unless m

    JSON.parse(m[1])
  rescue StandardError
    nil
  end

  # 深度优先找所有满足条件的节点（YouTube 的数据结构嵌套很深，且会变）
  def find_all(node, out = [], depth = 0, &pred)
    return out if depth > 30

    case node
    when Hash
      out << node if pred.call(node)
      node.each_value { |v| find_all(v, out, depth + 1, &pred) }
    when Array
      node.each { |v| find_all(v, out, depth + 1, &pred) }
    end
    out
  end

  def dig_path(hash, *keys)
    keys.reduce(hash) do |acc, k|
      return nil unless acc.is_a?(Hash) || acc.is_a?(Array)

      acc.is_a?(Array) ? acc[k] : acc[k]
    end
  rescue StandardError
    nil
  end
end

module Crawl
  module_function

  # 频道 /playlists 页：拿全部播放列表
  def playlists(channel = CHANNEL)
    html = Http.get("#{channel}/playlists")
    data = Http.initial_data(html)
    return [] unless data

    found = []
    token = nil
    collect_playlists(data, found) { |t| token ||= t }
    guard = 0
    while token && guard < 40
      data = continuation(token)
      break unless data

      next_token = nil
      before = found.size
      collect_playlists(data, found) { |t| next_token ||= t }
      break if found.size == before

      token = next_token
      guard += 1
    end
    found.uniq { |p| p[:id] }
  end

  def collect_playlists(data, found, &blk)
    Http.find_all(data) do |n|
      n.key?("lockupViewModel") &&
        n["lockupViewModel"]["contentType"].to_s.start_with?("LOCKUP_CONTENT_TYPE_PLAYLIST", "LOCKUP_CONTENT_TYPE_PODCAST")
    end.each do |node|
      lockup = node["lockupViewModel"]
      title = Http.dig_path(lockup, "metadata", "lockupMetadataViewModel", "title", "content").to_s
      found << { id: lockup["contentId"], title: title, podcast: lockup["contentType"].to_s.include?("PODCAST") }
    end
    Http.find_all(data) do |n|
      n["continuationCommand"].is_a?(Hash) && n["continuationCommand"]["token"] && n["continuationCommand"]["token"] != ""
    end.each { |n| blk&.call(n["continuationCommand"]["token"]) }
  end

  def continuation(token)
    body = {
      context: { client: { clientName: "WEB", clientVersion: CLIENT_VERSION, hl: "en", gl: "US" } },
      continuation: token
    }
    raw = Http.post_json("https://www.youtube.com/youtubei/v1/browse?prettyPrint=false", body)
    raw.empty? ? nil : JSON.parse(raw)
  rescue StandardError
    nil
  end

  # 播放列表页：拿全部视频（含翻页）
  def playlist_videos(playlist_id)
    html = Http.get("https://www.youtube.com/playlist?list=#{playlist_id}")
    data = Http.initial_data(html)
    return [] unless data

    items, token = extract_videos(data)
    seen = items.map { |i| i[:id] }
    guard = 0
    while token && guard < 20
      data = continuation(token)
      break unless data

      more, token = extract_videos(data)
      fresh = more.reject { |i| seen.include?(i[:id]) }
      break if fresh.empty?

      seen.concat(fresh.map { |i| i[:id] })
      items.concat(fresh)
      guard += 1
    end
    items
  end

  def extract_videos(data)
    items = []
    # 老结构：playlistVideoRenderer
    Http.find_all(data) { |n| n["playlistVideoRenderer"].is_a?(Hash) }.each do |node|
      r = node["playlistVideoRenderer"]
      next unless r["videoId"]

      items << {
        id: r["videoId"],
        title: text_of(r["title"]),
        duration: Http.dig_path(r, "lengthText", "simpleText").to_s
      }
    end
    # 新结构：lockupViewModel（contentType video）
    Http.find_all(data) do |n|
      n["lockupViewModel"].is_a?(Hash) && n["lockupViewModel"]["contentType"] == "LOCKUP_CONTENT_TYPE_VIDEO"
    end.each do |node|
      l = node["lockupViewModel"]
      next unless l["contentId"]

      items << { id: l["contentId"], title: Http.dig_path(l, "metadata", "lockupMetadataViewModel", "title", "content").to_s,
                 duration: badge_duration(l) }
    end
    token = nil
    Http.find_all(data) { |n| n["continuationCommand"].is_a?(Hash) && n["continuationCommand"]["token"] }.each do |n|
      token ||= n["continuationCommand"]["token"]
    end
    [items.uniq { |i| i[:id] }, token]
  end

  def badge_duration(lockup)
    badges = Http.find_all(lockup) { |n| n["thumbnailBadgeViewModel"].is_a?(Hash) }
    badges.map { |b| b["thumbnailBadgeViewModel"]["text"].to_s }.find { |t| t.match?(/^\d+:\d{2}/) }.to_s
  end

  def text_of(field)
    return "" unless field.is_a?(Hash)

    (field["runs"] || []).map { |r| r["text"] }.join.then { |s| s.empty? ? field["simpleText"].to_s : s }
  end

  # 播放列表 RSS：能给到精确发布日期（只覆盖最近 15 条，够用；拿不到就留空）
  def published_dates(playlist_id)
    xml = Http.get("https://www.youtube.com/feeds/videos.xml?playlist_id=#{playlist_id}")
    return {} if xml.empty?

    doc = REXML::Document.new(xml)
    out = {}
    doc.elements.each("feed/entry") do |entry|
      id = entry.elements["yt:videoId"]&.text
      published = entry.elements["published"]&.text
      out[id] = published[0, 10] if id && published
    end
    out
  rescue StandardError
    {}
  end
end

module Describe
  CACHE = File.join(CACHE_DIR, "desc")

  module_function

  # 只读缓存，不访问网络（sync --no-describe 用）
  def cached(video_id)
    path = File.join(CACHE, "#{video_id}.json")
    return nil unless File.exist?(path)

    JSON.parse(File.read(path))
  rescue StandardError
    nil
  end

  # 单个视频页：精确发布日期、官方描述（含讲者与摘要）、时长
  def get(video_id, force: false)
    path = File.join(CACHE, "#{video_id}.json")
    if !force && File.exist?(path)
      begin
        return JSON.parse(File.read(path))
      rescue StandardError
        FileUtils.rm_f(path)
      end
    end

    html = Http.get("https://www.youtube.com/watch?v=#{video_id}")
    pr = Http.player_response(html) || player_api(video_id)
    return nil unless pr

    details = pr["videoDetails"] || {}
    micro = (pr["microformat"] || {})["playerMicroformatRenderer"] || {}
    info = {
      "id" => video_id,
      "title" => details["title"].to_s,
      "author" => details["author"].to_s,
      "length_seconds" => details["lengthSeconds"].to_i,
      "published" => micro["publishDate"].to_s[0, 10],
      "description" => details["shortDescription"].to_s
    }
    FileUtils.mkdir_p(CACHE)
    File.write(path, JSON.pretty_generate(info))
    info
  rescue StandardError
    nil
  end

  # 首页 HTML 可能被 bot 检查拦（返回 302 到 /sorry），innertube 的 player 接口
  # 仍会返回 videoDetails 与 microformat——不取流，只要元数据。
  def player_api(video_id)
    body = {
      context: { client: { clientName: "WEB", clientVersion: CLIENT_VERSION, hl: "en", gl: "US" } },
      videoId: video_id
    }
    raw = Http.post_json("https://www.youtube.com/youtubei/v1/player?prettyPrint=false", body)
    return nil if raw.empty?

    data = JSON.parse(raw)
    return nil if (data["videoDetails"] || {})["title"].to_s.empty?

    # 与 watch 页解析结果保持同一形状
    { "videoDetails" => data["videoDetails"], "microformat" => data["microformat"] }
  rescue StandardError
    nil
  end

  # 摘要：取描述里的前几段正文，滤掉链接、话题标签、赞助商段落
  def abstract(description)
    text = description.to_s.dup
    text = text.split(/\n\s*\n/).map(&:strip).reject do |para|
      para.empty? ||
        para.match?(/\A(?:https?:\/\/|#\w)/) ||
        para.match?(/\A(?:Subscribe|Follow|Join us|Thanks to|Sponsored|Recorded|Filmed)/i) ||
        para.match?(/thank you .* for sponsoring/i) ||
        para.match?(/\A[A-Za-z][\w'’-]+(?: [A-Za-z][\w'’-]+){0,5}:\s*\z/)
    end
    text = text.reject { |para| para.length < 40 }
    joined = text.first(3).join("\n\n")
    joined.gsub(/\(?https?:\/\/\S+\)?/, "").gsub(/[ \t]+/, " ").gsub(/\n{2,}/, "\n\n").strip[0, 900]
  end
end

module Classify
  KNOWN_HANDLES = %w[DHH dhh Matz matz tenderlove].freeze
  NAME = /\A[A-Z][\p{L}'’\-]*(?:\s+(?:[A-Z][\p{L}'’\-]*|de|da|van|von|del|la|di|bin|al|bin|y)){1,5}\z/

  module_function

  def playlist_slug(title)
    t = title.sub(/\s*\(.*?\)\s*/, " ").sub(/,.*\z/, "").strip
    # 会议录像：`RailsConf 2016`、`RailsConf 2020 CE`、`RubyConf 2024 (Chicago)`
    if (m = t.match(/\A((?:rails|ruby)\s?conf)\s+(20\d{2})\b(.*)\z/i))
      base = "#{m[1].downcase.gsub(/[^a-z0-9]+/, '')}-#{m[2]}"
      rest = m[3].downcase.gsub(/[^a-z0-9]+/, "-").gsub(/^-|-$/, "")
      return rest.empty? ? base : "#{base}-#{rest}"
    end

    t.downcase.gsub(/[^a-z0-9]+/, "-").gsub(/^-|-$/, "")
  end

  def playlist_kind(title, podcast)
    return "podcast" if podcast || title =~ /podcast/i
    return "tutorial" if title =~ /tutorial|unpacked|course/i

    title =~ /rails ?world|rails ?conf|ruby ?conf/i ? "conference" : "series"
  end

  # 播放列表标题里的会议前缀：`RailsConf 2016`、`Rails World 2026`。
  def conference_prefix(title)
    m = title.to_s.match(/\A(.{2,80}?\b(?:19|20)\d{2})\b/)
    m && m[1].strip
  end

  # 会议名归一化：`RailsConf` / `Rails Conf` / `!!Con US` → 小写紧凑串，用来比对
  def conference_base(title)
    m = title.to_s.match(/\A\s*([!&A-Za-z][A-Za-z!.&'\- ]{1,28}?)\s*((?:19|20)\d{2})\b/)
    m && m[1].downcase.gsub(/[^a-z0-9]+/, "")
  end

  # Confreaks 的会议播放列表里混着别的会议（`RailsConf 2016` 下挂了 6 条 `!!Con 2016`）。
  # 只剔除“标题带另一场会议名”的条目，不要求每条都带前缀——2012 那届大部分视频
  # （`RailsConf 2012 - ...`）带前缀，`Rails Conf 2012` 播放列表却一个视频都不带。
  def foreign_conference?(video_title, playlist_title)
    base = conference_base(playlist_title)
    return false unless base

    other = conference_base(video_title)
    !other.nil? && other != base
  end

  # `Rails Conf 2012` 要能匹配 `RailsConf 2012 - ...`
  def prefix_pattern(prefix)
    prefix.to_s.split(/\s+/).map { |w| Regexp.escape(w) }.join("\\s*")
  end

  def playlist_year(title, videos_with_dates)
    y = title[/\b(20\d{2})\b/, 1]
    return y.to_i if y

    videos_with_dates.map { |v| v[:published] }.compact.max&.then { |d| d[0, 4].to_i }
  end

  def video_kind(title, playlist_kind)
    return "episode" if playlist_kind == "podcast"
    return "lesson" if playlist_kind == "tutorial"
    return "explainer" if playlist_kind == "series"
    return "clip" if title.match?(/recap|highlights|advice for beginners|love language/i)

    case title
    when /keynote/i then "keynote"
    when /\bAMA\b/i then "ama"
    when /panel|chat with|a chat with|conversation|maintainers/i then "panel"
    else "talk"
    end
  end

  # 讲者：先洗掉会议前缀/播放列表后缀，再试 尾部 by / 尾部名字 / 头部名字 / 冒号名字。
  # 只求八成准；describe 拿到的官方 description 优先，冲突时人工 speakers_locked。
  def speakers(title, playlist_title)
    t = title.dup
    # `RailsConf 2016 - <title>`：Confreaks 的会议录像前缀
    if (prefix = conference_prefix(playlist_title))
      re = prefix_pattern(prefix)
      t = t.sub(/\A\s*#{re}\s*[-–:]\s*/i, "")
      t = t.sub(/\A\s*#{re}\s+/i, "")
    end
    t = t.sub(/\s*[-–]\s*#{Regexp.escape(playlist_title)}\s*\z/i, "")
    t = t.sub(/\s*[-–]\s*Rails World ['"]?\d{2,4}['"]?\s*\z/i, "")
    t = t.strip

    # `Title by Name`（Confreaks 的会议录像都是这个版式）
    if (m = t.match(/\s+by\s+([^:]{2,60})\z/i))
      names = split_names(m[1])
      return names unless names.empty?
    end

    # `Title - Name`（名字在尾部）
    if (m = t.match(/\A(.+?)\s+[-–]\s+([^-–]*)\z/))
      tail = m[2].strip
      return split_names(tail) if looks_like_names?(tail)
      head = m[1].strip
      return split_names(head) if looks_like_names?(head)
    end

    # 播客式 `Name: Title`
    if (m = t.match(/\A([^:]{2,70}?):\s+(.+)\z/))
      return split_names(m[1]) if looks_like_names?(m[1])
    end

    []
  end

  def name_token?(word)
    return true if KNOWN_HANDLES.include?(word)
    return false unless word.match?(/\A\p{Lu}/)

    word.match?(/\A\p{Lu}[\p{L}'’\-]*\z/)
  end

  def looks_like_name_part?(s)
    s = s.strip
    return false if s.empty? || s.length > 40 || s.match?(/\d/)
    return true if KNOWN_HANDLES.include?(s)
    return true if s.match?(NAME)

    # 全大写缩写（`DHH`、`JRF`）也算
    s.match?(/\A\p{Lu}{2,6}\z/)
  end

  def looks_like_names?(s)
    parts = split_loose(s)
    !parts.empty? && parts.any? { |p| looks_like_name_part?(p) }
  end

  def split_loose(s)
    s.split(/\s*(?:,|&|\band\b|\/|\+)\s*/).map(&:strip).reject(&:empty?)
  end

  def split_names(candidate)
    parts = split_loose(candidate).select { |p| looks_like_name_part?(p) }
    parts.empty? ? [] : parts
  end

  # description 里的官方署名：显式标签 > 追访句式 > 主持人句式
  def speakers_from_description(desc)
    text = desc.to_s
    return [] if text.empty?

    label = text.match(/^\s*(?:Speaker|Speakers|Presenter|Presenters|Presenter\(s\)|Talking|Host|Hosts|Guest|Guests|Featuring)\s*:\s*(.+)$/i)
    if label
      names = split_names(label[1].sub(/\s*[.。]\z/, ""))
      return names unless names.empty?
    end

    [
      /In this episode of [^,]+,?\s+([A-Z][^,@]{2,45}?)\s*(?:@\w+)?\s*(?:,|joins|explores|talks|returns|shares)/,
      /(?:caught up with|sat down with|sits down with|joined by|chats with|chat with)\s+([A-Z][\w.'’-]+(?:\s+[A-Z][\w.'’-]+){0,3})/,
      /\b[Hh]ost\s+([A-Z][\w.'’-]+(?:\s+[A-Z][\w.'’-]+){0,3})/
    ].each do |re|
      m = text.match(re)
      next unless m

      names = split_names(m[1])
      return names unless names.empty?
    end
    []
  end

  def topics(title, playlist_kind)
    hits = TOPIC_RULES.select { |_, re| title.match?(re) }.keys
    hits = [default_topic(playlist_kind)] if hits.empty?
    hits
  end

  def default_topic(playlist_kind)
    case playlist_kind
    when "podcast" then "ecosystem"
    when "tutorial" then "rails-core"
    else "rails-core"
    end
  end
end

# ---------------------------------------------------------------------------
# 注册表读写
# ---------------------------------------------------------------------------

def default_registry
  { "playlists" => [], "talks" => [] }
end

def load_registry
  return default_registry unless File.exist?(REGISTRY)

  data = YAML.safe_load(File.read(REGISTRY), permitted_classes: [Date, Time], aliases: true) || {}
  { "playlists" => data["playlists"] || [], "talks" => data["talks"] || [] }
end

def yaml_str(value)
  s = value.to_s
  return "null" if s.empty?

  %("#{s.gsub("\\", "\\\\\\\\").gsub('"', '\"')}")
end

def yaml_scalar(value)
  case value
  when nil then "null"
  when true, false then value.to_s
  when Integer, Float then value.to_s
  when Array then "[#{value.map { |v| yaml_inline(v) }.join(', ')}]"
  else yaml_str(value)
  end
end

def yaml_inline(value)
  value.is_a?(String) ? yaml_str(value) : yaml_scalar(value)
end

TALK_KEY_ORDER = %w[id playlist also_in year kind title speakers duration published segment topics
                    status transcript post takeaway abstract].freeze

# 多行字符串用块标量；双引号里塞裸换行会让 YAML 变脆
def emit_field(lines, key, value, first)
  prefix = first ? "  - " : "    "
  if value.is_a?(String) && value.include?("\n")
    lines << "#{prefix}#{key}: |-"
    value.split("\n").each { |l| lines << "      #{l.rstrip}" }
  else
    lines << "#{prefix}#{key}: #{yaml_scalar(value)}"
  end
end

def write_registry(playlists, talks)
  lines = []
  lines << "# @railsofficial 演讲 / 播客 / 教程的素材登记表"
  lines << "#"
  lines << "# 本文件由 `ruby tools/rails_talks.rb sync` 生成：playlists 与 talks 的机械字段"
  lines << "# （id / title / duration / published）由脚本维护，**人工只改下面这几项**，sync 会保留："
  lines << "#"
  lines << "#   playlists[].source    official（@railsofficial）/ confreaks（RailsConf 存档）"
  lines << "#   speakers_locked: true   讲者已被人工确认，sync 不再覆盖 speakers"
  lines << "#   speakers: [...]         讲者（人名原文，不翻译）"
  lines << "#   topics: [...]           子主题，见 _data/columns.yml 的 rails-talks.topics"
  lines << "#   status: todo|read|post  todo 待整理 / read 已读并摘录 / post 已成篇（需填 post）"
  lines << "#   post: /posts/<slug>/    对应文章"
  lines << "#   takeaway: \"...\"        一句话中文结论，专栏首页会显示"
  lines << "#   summary_zh / summary_en 该场的摘要（写年度合辑时用）"
  lines << "#"
  lines << "# 常用命令："
  lines << "#   ruby tools/rails_talks.rb sync          # 有新 talk 就重跑"
  lines << "#   ruby tools/rails_talks.rb fetch --year 2026"
  lines << "#   ruby tools/rails_talks.rb status"
  lines << ""
  lines << "playlists:"
  playlists.each do |p|
    lines << "  - slug: #{yaml_scalar(p['slug'])}"
    lines << "    title: #{yaml_scalar(p['title'])}"
    lines << "    id: #{yaml_scalar(p['id'])}"
    lines << "    source: #{yaml_scalar(p['source'])}" if p["source"]
    lines << "    kind: #{yaml_scalar(p['kind'])}"
    lines << "    year: #{yaml_scalar(p['year'])}"
    lines << "    videos: #{yaml_scalar(p['videos'])}"
  end
  lines << ""
  lines << "talks:"
  talks.each do |t|
    first = true
    TALK_KEY_ORDER.each do |key|
      next unless t.key?(key)

      val = t[key]
      next if val.nil? && %w[post takeaway transcript published duration].include?(key)

      emit_field(lines, key, val, first)
      first = false
    end
    (t.keys - TALK_KEY_ORDER).each do |key|
      emit_field(lines, key, t[key], false)
    end
  end
  lines << ""

  FileUtils.mkdir_p(File.dirname(REGISTRY))
  File.write(REGISTRY, lines.join("\n"))
end

# ---------------------------------------------------------------------------
# sync
# ---------------------------------------------------------------------------

SLUG_OVERRIDES = {
  "Rails New, a beginner's Ruby on Rails tutorial with Typecraft" => "rails-new",
  "Rails 8 Unpacked with Typecraft" => "rails-8-unpacked",
  "On Rails Podcast" => "on-rails-podcast",
  "Rails in Focus" => "rails-in-focus"
}.freeze

def cmd_sync(dry_run: false, describe: true, sources: [], playlist: nil, year: nil)
  registry = load_registry
  old_talks = registry["talks"].each_with_object({}) { |t, h| h[t["id"]] = t }
  old_playlists = registry["playlists"].each_with_object({}) { |p, h| h[p["slug"]] = p }

  targets =
    if playlist
      [resolve_playlist(playlist)]
    else
      names = sources.empty? ? ["official"] : sources
      names.flat_map { |name| crawl_source(name) }
    end
  targets = targets.select { |pl| pl[:title].to_s.include?(year.to_s) } if year
  abort "没抓到播放列表（频道结构变了？）" if targets.empty?

  puts "共 #{targets.size} 个播放列表待同步"

  out_playlists = []
  out_talks = []
  targets.each do |pl|
    slug = SLUG_OVERRIDES[pl[:title]] || Classify.playlist_slug(pl[:title])
    kind = Classify.playlist_kind(pl[:title], pl[:podcast])
    videos = Crawl.playlist_videos(pl[:id])
    if videos.empty? # 偶发的限流/瞬时失败：重试一次
      sleep 2
      videos = Crawl.playlist_videos(pl[:id])
    end
    dropped = 0
    # Confreaks 的会议播放列表里混着同年的别的会议，按“会议名”剔除。官方频道不筛。
    if pl[:source] == "confreaks" && Classify.conference_base(pl[:title])
      kept = videos.reject { |v| Classify.foreign_conference?(v[:title], pl[:title]) }
      dropped = videos.size - kept.size
      videos = kept
    end
    dates = Crawl.published_dates(pl[:id])
    pl_year = Classify.playlist_year(pl[:title], videos.map { |v| { published: dates[v[:id]] } })
    warn "  #{pl[:title]}: #{videos.size} 条"
    warn "  · #{pl[:title]}: 筛掉 #{dropped} 条不属于该会议的视频" if dropped.positive?
    warn "  ! #{pl[:title]} 抓到 0 条，上游结构可能变了" if videos.empty?

    out_playlists << {
      "slug" => slug, "title" => pl[:title], "id" => pl[:id], "source" => pl[:source],
      "kind" => kind, "year" => pl_year, "videos" => videos.size
    }

    videos.each_with_index do |v, idx|
      # 同一视频可能同时挂在会议播放列表和播客里（例如 Rails World 的 panel
      # 被 On Rails Podcast 收录）。以先爬到的为准（频道顺序里会议在前），
      # 其它归属记进 also_in，既不丢信息也不重复统计。
      if (first = out_talks.find { |t| t["id"] == v[:id] })
        (first["also_in"] ||= []) << slug unless first["also_in"].to_a.include?(slug)
        warn "  · 重复出现：#{v[:title][0, 50]}（#{slug}）"
        next
      end

      old = old_talks[v[:id]] || {}
      locked = old["speakers_locked"] == true
      # Describe.get 是 cache-first：命中缓存不访问网络，未命中才走 innertube
      info = describe ? Describe.get(v[:id]) : Describe.cached(v[:id])
      published = (info && info["published"]) || dates[v[:id]] || old["published"]
      published = published.to_s unless published.nil?
      talk_year = if kind == "conference" || kind == "series"
                    pl_year
                  else
                    (published ? published[0, 4].to_i : pl_year)
                  end
      talk_year ||= Date.today.year

      from_desc = info ? Classify.speakers_from_description(info["description"]) : []
      guessed = Classify.speakers(v[:title], pl[:title])
      speakers = if locked
                   old["speakers"] || []
                 elsif !from_desc.empty?
                   from_desc
                 else
                   guessed
                 end

      talk = {
        "id" => v[:id],
        "playlist" => slug,
        "year" => talk_year,
        "kind" => Classify.video_kind(v[:title], kind),
        "title" => v[:title],
        "speakers" => speakers,
        "duration" => v[:duration].to_s.empty? ? format_duration(info && info["length_seconds"]) : v[:duration],
        "published" => published,
        "segment" => pl[:title],
        "topics" => old["topics"] || Classify.topics(v[:title], kind),
        "status" => old["status"] || "todo",
        "transcript" => transcript_path(v[:id], talk_year, slug),
        "post" => old["post"],
        "takeaway" => old["takeaway"],
        "abstract" => info ? Describe.abstract(info["description"]) : old["abstract"]
      }
      talk.delete("abstract") if talk["abstract"].to_s.strip.empty?
      # 保留 sync 不认识的人工字段
      (old.keys - talk.keys).each { |k| talk[k] = old[k] }
      talk["order"] = idx
      out_talks << talk
    end
  end

  # 只同步了部分播放列表时，其余播放列表的条目原样保留（不做“上游已删”判定）
  crawled_slugs = out_playlists.map { |p| p["slug"] }
  crawled_ids = out_talks.map { |t| t["id"] }
  old_talks.each_value do |talk|
    next if crawled_slugs.include?(talk["playlist"]) || crawled_ids.include?(talk["id"])

    out_talks << talk
  end

  # 上游已删的条目：保留并标记，避免文章链接失效
  (old_talks.keys - crawled_ids).each do |id|
    talk = old_talks[id].dup
    next unless crawled_slugs.include?(talk["playlist"])

    talk["missing_upstream"] = true
    out_talks << talk
    warn "  ! 上游已不存在：#{talk['title']} (#{id})"
  end

  kept_playlists = old_playlists.values.reject { |p| crawled_slugs.include?(p["slug"]) }
  out_playlists = (out_playlists + kept_playlists).sort_by { |p| [-p["year"].to_i, p["slug"].to_s] }

  out_talks.sort_by! { |t| [-t["year"].to_i, t["playlist"].to_s, t["order"].to_i] }
  out_talks.each { |t| t.delete("order") }

  new_ids = out_talks.map { |t| t["id"] } - old_talks.keys
  puts "同步完成：#{out_talks.size} 条（新增 #{new_ids.size}）"
  new_ids.each { |id| puts "  + #{out_talks.find { |t| t['id'] == id }['title']}" }

  if dry_run
    puts "（--dry-run，未写入）"
  else
    write_registry(out_playlists, out_talks)
    puts "已写入 #{REGISTRY.sub(ROOT + '/', '')}"
  end
end

# 一个来源 = 一个频道 + 过滤器。confreaks 有 349 个播放列表，只留 RailsConf 系列。
def crawl_source(name)
  cfg = SOURCES[name]
  abort "未知来源：#{name}（可选：#{SOURCES.keys.join(', ')}）" unless cfg

  puts "抓 #{cfg['label']} 播放列表…"
  list = Crawl.playlists(cfg["channel"])
  list = list.select { |p| p[:title].match?(cfg["match"]) } if cfg["match"]
  list.each { |p| p[:source] = name }
  puts "  #{list.size} 个匹配的播放列表"
  list
end

# --playlist 支持 slug（railsconf-2016）/ 播放列表 ID / 完整 URL
def resolve_playlist(arg)
  known = load_registry["playlists"].find { |p| p["slug"] == arg }
  return { id: known["id"], title: known["title"], podcast: false, source: known["source"] || "official" } if known

  id = arg[/(?:\?|&)list=([\w-]+)/, 1] || arg[%r{/playlist/([\w-]+)}, 1] || arg
  html = Http.get("https://www.youtube.com/playlist?list=#{id}")
  title = CGI.unescapeHTML(html[/<meta property="og:title" content="([^"]*)"/, 1].to_s)
             .sub(/\s*-\s*YouTube\z/, "").strip
  abort "解析播放列表标题失败：#{id}" if title.empty?

  source = title.match?(/rails ?conf/i) ? "confreaks" : "official"
  { id: id, title: title, podcast: false, source: source }
end

def format_duration(seconds)
  secs = seconds.to_i
  return nil if secs <= 0

  format("%d:%02d", secs / 60, secs % 60)
end

def transcript_path(id, year, slug)
  _ = slug
  date_dir = File.join("talks", year.to_s)
  return nil unless year

  File.join(date_dir, "#{id}.md")
end

# ---------------------------------------------------------------------------
# describe
# ---------------------------------------------------------------------------

# 抓每个视频页的官方元数据（精确发布日期 + 讲者 + 摘要），缓存到 .cache 里。
# sync 会直接用缓存，所以网络只在 describe 这一步花。
def cmd_describe(force: false, max: nil)
  talks = load_registry["talks"]
  talks = talks.select { |t| force || !File.exist?(File.join(Describe::CACHE, "#{t['id']}.json")) }
  talks = talks.first(max) if max
  if talks.empty?
    puts "元数据已齐（.cache/rails_talks/desc）。--force 全部重抓。"
    return
  end

  puts "抓视频元数据 #{talks.size} 条…"
  ok = 0
  talks.each_with_index do |t, i|
    print "  [#{i + 1}/#{talks.size}] #{t['title'][0, 56]} … "
    info = Describe.get(t["id"], force: force)
    if info
      ok += 1
      puts "#{info['published']} · #{info['description'].to_s.length}字描述"
    else
      puts "失败"
    end
    sleep 0.3
  end
  puts "完成：#{ok}/#{talks.size}"
end

# ---------------------------------------------------------------------------
# fetch
# ---------------------------------------------------------------------------

def cmd_fetch(year: nil, playlist: nil, id: nil, all: false, force: false, max: nil, sleep_between: 3,
              cooldown: 600)
  registry = load_registry
  talks = registry["talks"]
  talks = talks.select { |t| t["year"].to_i == year } if year
  talks = talks.select { |t| t["playlist"] == playlist } if playlist
  talks = talks.select { |t| t["id"].start_with?(id) } if id
  talks = talks.select { |t| %w[talk keynote panel ama explainer].include?(t["kind"]) } unless all
  talks = talks.select { |t| !File.exist?(File.join(ROOT, t["transcript"].to_s)) } unless force
  talks = talks.first(max) if max
  abort "没有需要抓的字幕" if talks.empty?

  puts "抓字幕 #{talks.size} 条…"
  done = 0
  talks.each_with_index do |t, i|
    out = File.join(ROOT, t["transcript"].to_s)
    print "  [#{i + 1}/#{talks.size}] #{t['title'][0, 60]} … "
    body = fetch_transcript(t["id"])
    if body == :rate_limited
      # YouTube 的 timedtext 端点会成片封，逐条退避没意义：冷却一次再试，还不行就收工
      puts "限流"
      puts "冷却 #{cooldown / 60} 分钟后重试…"
      sleep cooldown
      print "  重试 … "
      body = fetch_transcript(t["id"])
      if body == :rate_limited
        puts "仍然 429，先停。已归档 #{done}/#{talks.size}。"
        puts "等一会儿重跑同一条命令（已归档的会跳过）："
        puts "  ruby tools/rails_talks.rb fetch --year #{year} --sleep #{sleep_between}"
        break
      end
    end
    if body.nil?
      puts "跳过（无字幕）"
      next
    end
    FileUtils.mkdir_p(File.dirname(out))
    File.write(out, transcript_file(t, body))
    done += 1
    puts "#{body.lines.size} 行"
    sleep sleep_between
  end
end

def fetch_transcript(video_id, retries: 2)
  case FETCHER
  when "ytdlp" then fetch_transcript_ytdlp(video_id, retries: retries)
  else fetch_transcript_node(video_id)
  end
end

# yt-dlp 拿 VTT：自动字幕是滚动式短句，去重后保留时间戳。
# 三种结果：字幕文本 / :rate_limited（429，由 cmd_fetch 统一冷却）/ nil（真的没字幕）。
# 只拉 en-orig（英文原声的自动字幕）；`en` 是机器翻译轨，请求它单条就会 429。
# en-orig 不存在时（作者上传了手写字幕）再退一步试 en。
def fetch_transcript_ytdlp(video_id, retries: 2)
  Dir.mktmpdir("rails-talks") do |dir|
    last_out = ""
    ["en-orig", "en"].each do |lang|
      args = [YTDLP,
              "--skip-download", "--write-auto-subs", "--sub-langs", lang,
              "--sub-format", "vtt/best", "--ignore-no-formats-error", "--no-warnings",
              "--extractor-args", "youtube:player_client=ios,web_embedded",
              "--sleep-subtitles", "1", "--sleep-requests", "1",
              "--output", File.join(dir, "%(id)s"),
              "https://www.youtube.com/watch?v=#{video_id}"]
      retries.times do |attempt|
        last_out = `#{args.map { |a| Shellwords.escape(a) }.join(' ')} 2>&1`
        path = Dir[File.join(dir, "*.vtt")].first
        return vtt_to_lines(File.read(path)) if path
        break unless last_out.match?(/429|Too Many Requests|not a bot|needs to be reloaded/i)

        sleep([45 * (attempt + 1), 120].min) # 单条重试：短退避
      end
      break if last_out.match?(/429|Too Many Requests/i) # 限流了，换语言轨也一样
    end
    # 拿到 429 不代表没字幕：先在只读的 --list-subs 上确认一次，
    # 否则“原本就没有字幕的片段”（Rails World 26 Recap）会白等一整轮冷却。
    return nil if no_subtitles_at_all?(video_id)
    return :rate_limited if last_out.match?(/429|Too Many Requests/i)

    nil
  end
end

# `--list-subs` 对无字幕视频会以 “<id> has no subtitles” 收尾；有余量时才调用
# （只在抓取失败后走这一步，不会给正常路径加请求）。
def no_subtitles_at_all?(video_id)
  url = "https://www.youtube.com/watch?v=#{video_id}"
  cmd = [YTDLP, "--list-subs", "--skip-download", "--no-warnings", url]
        .map { |a| Shellwords.escape(a) }.join(" ")
  out = `#{cmd} 2>&1`
  out.match?(/has no subtitles|There are no subtitles/i)
rescue StandardError
  false
end

def vtt_to_lines(vtt)
  lines = []
  last_text = nil
  vtt.split(/\r?\n/).each do |line|
    if (m = line.match(/\A(\d{2}):(\d{2}):(\d{2})\.\d+ -->/))
      secs = m[1].to_i * 3600 + m[2].to_i * 60 + m[3].to_i
      lines << [secs, nil]
    elsif !line.strip.empty? && !line.start_with?("WEBVTT", "Kind:", "Language:", "NOTE") && !line.include?("-->")
      text = line.gsub(/<[^>]+>/, "").gsub("&amp;", "&").gsub("&#39;", "'").gsub("&quot;", '"').strip
      next if text.empty? || text == last_text

      last_text = text
      if lines.last && lines.last[1].nil?
        lines.last[1] = text
      else
        lines << [nil, text]
      end
    end
  end
  lines = lines.select { |l| l[1] }
  return nil if lines.empty?

  # 时间戳按新增文本行进，缺失时沿用上一个
  out = []
  current = 0
  lines.each do |secs, text|
    current = secs if secs
    out << "[#{format_ts(current)}] #{text}"
  end
  out.join("\n")
end

def format_ts(secs)
  h = secs / 3600
  m = (secs % 3600) / 60
  s = secs % 60
  h.positive? ? format("%d:%02d:%02d", h, m, s) : format("%d:%02d", m, s)
end

def fetch_transcript_node(video_id)
  unless File.exist?(TRANSCRIPT_JS)
    abort "找不到 #{TRANSCRIPT_JS}，用 RAILS_TALKS_TRANSCRIPT_JS 指向 youtube-transcript skill 的 transcript.js"
  end
  raw = `node #{Shellwords.escape(TRANSCRIPT_JS)} #{Shellwords.escape(video_id)} 2>/dev/null`
  return nil if raw.strip.empty?

  raw.gsub("&#39;", "'").gsub("&quot;", '"').gsub("&amp;", "&")
     .gsub("&gt;", ">").gsub("&lt;", "<")
end

def transcript_file(talk, body)
  <<~MD
    <!-- rails-talks transcript
    video: #{talk['id']}
    title: #{talk['title']}
    playlist: #{talk['playlist']}
    url: https://www.youtube.com/watch?v=#{talk['id']}
    captions: auto-generated (en)
    fetched: #{Time.now.strftime('%Y-%m-%d')}
    -->

    # #{talk['title']}

    #{body.strip}

  MD
end

# ---------------------------------------------------------------------------
# distill / status
# ---------------------------------------------------------------------------

def cmd_distill(id, max_chars: nil)
  registry = load_registry
  talk = registry["talks"].find { |t| t["id"].start_with?(id) } or abort "未知 id：#{id}"
  path = File.join(ROOT, talk["transcript"].to_s)
  abort "还没有字幕：ruby tools/rails_talks.rb fetch --id #{talk['id']}" unless File.exist?(path)

  text = File.read(path).sub(/<!--.*?-->/m, "").sub(/^# .*\z/, "")
  # 自动字幕一行一个时间戳，去掉时间戳后按句子边界合成段落
  lines = text.lines.map { |l| l.sub(/^\[\d+:\d{2}(?::\d{2})?\]\s*/, "").strip }
  lines = lines.reject { |l| l.empty? || l.match?(/\A\[Music\]\z/i) }
  merged = lines.each_with_object([]) do |line, acc|
    if acc.empty?
      acc << line.dup
    elsif acc.last.match?(/[.!?]\z/) && acc.last.length > 120
      acc << line.dup
    else
      acc[-1] = "#{acc.last} #{line}"
    end
  end
  out = merged.join("\n\n")
  out = out[0, max_chars] + "\n\n…（截断，共 #{out.length} 字符）" if max_chars && out.length > max_chars
  puts out
end

# 批量回填人工字段：`ruby tools/rails_talks.rb set --json updates.json`
# JSON 形如 {"<video-id>": {"status": "post", "post": "/posts/x/", "takeaway": "..."}}
def cmd_set(json_path: nil, pairs: [])
  registry = load_registry
  talks = registry["talks"]
  updates = {}
  if json_path
    require "json"
    updates = JSON.parse(File.read(json_path))
  end
  pairs.each do |pair|
    id, key, value = pair.split("=", 3)
    (updates[id] ||= {})[key] = value
  end
  abort "没有要更新的内容：给 --json 或 id=key=value" if updates.empty?

  applied = 0
  updates.each do |prefix, fields|
    targets = talks.select { |t| t["id"] == prefix || t["id"].start_with?(prefix) }
    if targets.empty?
      warn "  ! 未知 id：#{prefix}"
      next
    end
    targets.each do |talk|
      fields.each do |key, value|
        talk[key] = case value
                    when "true" then true
                    when "false" then false
                    when "null" then nil
                    when Array then value
                    else value
                    end
      end
      applied += 1
    end
  end
  write_registry(registry["playlists"], talks)
  puts "已更新 #{applied} 条 → #{REGISTRY.sub(ROOT + '/', '')}"
end

def cmd_status
  talks = load_registry["talks"]
  return puts("还没有登记表，先跑 sync") if talks.empty?

  by_year = talks.group_by { |t| t["year"] }.sort_by { |y, _| -y.to_i }
  puts "年份  场次  已归档  已成篇"
  by_year.each do |year, list|
    archived = list.count { |t| t["transcript"] && File.exist?(File.join(ROOT, t["transcript"])) }
    posted = list.count { |t| t["status"] == "post" }
    puts format("%-5s %-5d %-7d %-5d", year, list.size, archived, posted)
  end
  archived = talks.count { |t| t["transcript"] && File.exist?(File.join(ROOT, t["transcript"])) }
  puts "合计  #{talks.size} 条，已归档字幕 #{archived}，已成篇 #{talks.count { |t| t['status'] == 'post' }}"
  puts
  puts "按播放列表："
  talks.group_by { |t| t["segment"] }.sort_by { |_, v| -v.size }.each do |segment, list|
    puts format("  %-52s %3d", segment, list.size)
  end
end

# ---------------------------------------------------------------------------

require "shellwords"

if __FILE__ == $PROGRAM_NAME
  command = ARGV.shift
  case command
  when "sync"
    opts = { dry_run: false, describe: true, sources: [] }
    OptionParser.new do |o|
      o.on("--dry-run") { opts[:dry_run] = true }
      o.on("--describe") { opts[:describe] = true }
      o.on("--no-describe") { opts[:describe] = false }
      o.on("--source NAME", "official / confreaks，可重复") { |v| opts[:sources] << v }
      o.on("--playlist SLUG|ID|URL", "只同步这一个播放列表") { |v| opts[:playlist] = v }
      o.on("--year YYYY", Integer, "按播放列表标题里的年份筛") { |v| opts[:year] = v }
    end.parse!(ARGV)
    cmd_sync(**opts)
  when "describe"
    opts = { force: false }
    OptionParser.new { |o| o.on("--force") { opts[:force] = true } }.parse!(ARGV)
    cmd_describe(**opts)
  when "fetch"
    opts = { all: false, force: false }
    OptionParser.new do |o|
      o.on("--year Y", Integer) { |v| opts[:year] = v }
      o.on("--playlist SLUG") { |v| opts[:playlist] = v }
      o.on("--id ID") { |v| opts[:id] = v }
      o.on("--all") { opts[:all] = true }
      o.on("--force") { opts[:force] = true }
      o.on("--max N", Integer) { |v| opts[:max] = v }
      o.on("--sleep N", Integer) { |v| opts[:sleep_between] = v }
      o.on("--cooldown N", Integer, "429 后的冷却秒数（默认 600）") { |v| opts[:cooldown] = v }
    end.parse!(ARGV)
    cmd_fetch(**opts)
  when "distill"
    id = ARGV.shift or abort "用法：rails_talks.rb distill <video-id>"
    max_chars = nil
    OptionParser.new { |o| o.on("--max-chars N", Integer) { |v| max_chars = v } }.parse!(ARGV)
    cmd_distill(id, max_chars: max_chars)
  when "set"
    opts = { pairs: [] }
    OptionParser.new do |o|
      o.on("--json FILE") { |v| opts[:json_path] = v }
    end.parse!(ARGV)
    opts[:pairs] = ARGV.dup
    cmd_set(**opts)
  when "status"
    cmd_status
  else
    puts File.read(__FILE__)[/^# rails_talks\.rb.*?\n(?=\n# ----)/m]
  end
end