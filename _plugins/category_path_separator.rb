# frozen_string_literal: true

# 两级分类（栏目 / 子主题）在文章页底部的元信息里用 “ / ” 分隔。
#
# Chirpy 的 _layouts/post.html 用逗号连接分类链接，两级分类下单看
# “linux, memory” 会读成两个并列分类；改成 “linux / memory” 才表达出层级。
# 只动 “文件夹图标 + 分类链接 + </div>” 这一小段，标签区不受影响。
module CategoryPathSeparator
  PATTERN = %r{(<i class="far fa-folder-open fa-fw me-1"></i>.*?</div>)}m

  def self.patch(html)
    html.sub(PATTERN) { |block| block.gsub("</a>,", "</a> / ") }
  end
end

Jekyll::Hooks.register :posts, :post_render do |post|
  post.output = CategoryPathSeparator.patch(post.output) if post.output
end
