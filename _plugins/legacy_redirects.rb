# frozen_string_literal: true

# Redirect legacy Minimal Mistakes URLs to current Chirpy paths.
#
# Old site permalink: /:year/:month/:day/:title/
# New site permalink: /posts/:title/
#
# Old pagination:      /page/:num/
# New pagination:      /page:num/
#
# Also covers:
# - unpadded month/day variants (e.g. /2024/1/03/...)
# - deleted historical posts → /archives/
# - common legacy/root paths (wiki, atom.xml, /posts/, /search/)

module Jekyll
  module LegacyRedirectHtml
    module_function

    def redirect_html(target_url)
      <<~HTML
        <!DOCTYPE html>
        <html lang="zh-CN">
          <head>
            <meta charset="utf-8">
            <title>Redirecting…</title>
            <link rel="canonical" href="#{target_url}">
            <meta http-equiv="refresh" content="0; url=#{target_url}">
            <script>location.replace("#{target_url}");</script>
          </head>
          <body>
            <p>页面已迁移，正在跳转到 <a href="#{target_url}">#{target_url}</a> …</p>
          </body>
        </html>
      HTML
    end
  end

  class LegacyRedirectPage < Page
    def initialize(site, dir, target_url, name = "index.html")
      @site = site
      @base = site.source
      @dir = dir
      @name = name

      process(@name)
      self.data = {
        "sitemap" => false,
        "layout" => nil
      }
      self.content = LegacyRedirectHtml.redirect_html(target_url)
    end

    def destination(dest)
      File.join(dest, @dir, @name)
    end
  end

  class LegacyRedirectsGenerator < Generator
    safe true
    priority :lowest

    STATIC_REDIRECTS = {
      "wiki" => "/archives/",
      "search" => "/",
      "posts" => "/",
      "atom.xml" => "/feed.xml",
      # Per-series sidebar tabs were folded into the /learning/ hub
      # (_learning/ collection); old tab URLs keep working here.
      "gitlab-learning" => "/learning/gitlab/",
      "ruby-learning" => "/learning/ruby/",
      "memory-learning" => "/learning/jemalloc/",
      "pi-learning" => "/learning/pi/",
      "turbo-learning" => "/learning/turbo/",
      "cruby-learning" => "/learning/cruby/"
    }.freeze

    def generate(site)
      generate_post_redirects(site)
      generate_moved_post_redirects(site)
      generate_deleted_post_redirects(site)
      generate_pagination_redirects(site)
      generate_static_redirects(site)
      generate_legacy_collection_redirects(site)
      generate_category_redirects(site)
    end

    private

    def generate_post_redirects(site)
      site.posts.docs.each do |post|
        next if post.relative_path.end_with?("template.md")

        slug = post_slug(post)
        target_url = post.url
        add_dated_redirects(site, post.date.year, post.date.month, post.date.day, slug, target_url)
      end
    end

    # 文章换了 slug（标题重写、去 mruby 化等）之后，旧 permalink 要指到新地址。
    # 数据在 _data/post_redirects.yml；和 deleted_posts.yml 的区别是后者统一跳
    # /archives/，这里跳具体文章，且 live 的 slug 永远优先。
    def generate_moved_post_redirects(site)
      moved = site.data["post_redirects"]
      return unless moved.is_a?(Array)

      live_slugs = site.posts.docs.map { |post| post_slug(post) }
      moved.each do |entry|
        old_slug = entry["old"].to_s
        target = entry["target"].to_s
        next if old_slug.empty? || target.empty?
        next if live_slugs.include?(old_slug)

        site.pages << LegacyRedirectPage.new(site, "posts/#{old_slug}", target)

        date = entry["date"].to_s
        next unless date.match?(/\A\d{4}-\d{1,2}-\d{1,2}\z/)

        year, month, day = date.split("-").map(&:to_i)
        add_dated_redirects(site, year, month, day, old_slug, target)
      end
    end

    def generate_deleted_post_redirects(site)
      deleted = site.data["deleted_posts"]
      return unless deleted.is_a?(Array)

      # /posts/<slug>/ 形式只在 Chirpy 迁移之后才存在，所以只给
      # “已删除但 permalink 曾经上线过”的文章补跳转；同时也兼容
      # 被删除后同名重建的情况（live 优先，绝不覆盖）。
      live_slugs = site.posts.docs.map { |post| post_slug(post) }
      seen = {}
      permalink_done = {}

      deleted.each do |entry|
        year = entry["year"].to_i
        month = entry["month"].to_i
        day = entry["day"].to_i
        slug = entry["slug"].to_s
        next if slug.empty?

        # 历史数据里有重复条目（basis / kindle-tips-2023 / learn-python-practise），
        # 去重后再生成，避免同一目标写两次。
        key = [year, month, day, slug]
        next if seen[key]

        seen[key] = true

        add_dated_redirects(site, year, month, day, slug, "/archives/")
        next if live_slugs.include?(slug) || permalink_done[slug]

        # 同一个 slug 可能出现在不同日期的条目里（basis 等），/posts/<slug>/
        # 只能写一次。
        permalink_done[slug] = true
        site.pages << LegacyRedirectPage.new(site, "posts/#{slug}", "/archives/")
      end
    end

    def generate_pagination_redirects(site)
      per_page = site.config.fetch("paginate", 10).to_i
      post_count = site.posts.docs.count { |post| !post.relative_path.end_with?("template.md") }
      total_pages = (post_count.to_f / per_page).ceil

      (2..total_pages).each do |page_num|
        site.pages << LegacyRedirectPage.new(site, "page/#{page_num}", "/page#{page_num}/")
      end
    end

    def generate_static_redirects(site)
      STATIC_REDIRECTS.each do |path, target|
        if path.end_with?(".xml")
          dir = File.dirname(path)
          dir = "" if dir == "."
          site.pages << LegacyRedirectPage.new(site, dir, target, File.basename(path))
        else
          site.pages << LegacyRedirectPage.new(site, path, target)
        end
      end
    end

    # Redirect the pre-Chirpy "_wiki" and "_fragments" collections to /archives/.
    #
    # Those collections were dropped during the theme migration, so every
    # /wiki/<slug>/ and /fragments/<slug>/ URL (and its no-trailing-slash
    # variant, which GitHub Pages resolves to the index.html below) was
    # returning 404 and flooding GA with 404 noise.
    #
    # Slugs are listed in _data/legacy_wiki.yml (generated from git history).
    def generate_legacy_collection_redirects(site)
      legacy = site.data["legacy_wiki"]
      return unless legacy.is_a?(Hash)

      (%w[wiki fragments] & legacy.keys).each do |collection|
        slugs = legacy[collection]
        next unless slugs.is_a?(Array)

        slugs.each do |slug|
          next if slug.to_s.empty? || slug.to_s == "template"

          site.pages << LegacyRedirectPage.new(site, "#{collection}/#{slug}", "/archives/")
        end
      end

      # The collection index pages themselves (/fragments, and bare /wiki is
      # already handled via STATIC_REDIRECTS).
      site.pages << LegacyRedirectPage.new(site, "fragments", "/archives/") if legacy["fragments"]
    end

    # 两级分类改造（2026-12）把 31 个混乱的一级分类收敛成
    # 栏目 + 子主题（_data/columns.yml）。旧分类归档页不再生成，
    # 这里为它们补一个跳转页，避免外链与搜索引擎 404。
    # 仍然存在的分类（例如 rails / architecture）跳过，交给 jekyll-archives。
    def generate_category_redirects(site)
      rows = site.data["category_redirects"]
      return unless rows.is_a?(Array)

      live = site.categories.keys.map { |name| Jekyll::Utils.slugify(name.to_s) }
      rows.each do |row|
        old = Jekyll::Utils.slugify(row["old"].to_s)
        target = row["target"].to_s
        next if old.empty? || target.empty? || live.include?(old)

        site.pages << LegacyRedirectPage.new(site, "categories/#{old}", target)
      end
    end

    def add_dated_redirects(site, year, month, day, slug, target_url)
      # Cover zero-padded and unpadded month/day mixes that old links may use.
      date_dirs = [
        format("%04d/%02d/%02d", year, month, day),
        format("%04d/%d/%02d", year, month, day),
        format("%04d/%02d/%d", year, month, day),
        format("%04d/%d/%d", year, month, day)
      ].uniq

      date_dirs.each do |date_dir|
        site.pages << LegacyRedirectPage.new(site, "#{date_dir}/#{slug}", target_url)
        site.pages << LegacyRedirectPage.new(site, date_dir, target_url, "#{slug}.html")
      end
    end

    def post_slug(post)
      File.basename(post.basename_without_ext).sub(/\A\d{4}-\d{1,2}-\d{1,2}-/, "")
    end
  end
end
