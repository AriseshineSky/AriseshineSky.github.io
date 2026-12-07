#!/usr/bin/env ruby
# 写屏障实验：漏掉 RB_OBJ_WRITE 到底会发生什么。
#
#   ruby ruby-gc-notes/lab/wb_demo.rb          # 三种 case 各起一个子进程，打印结论
#   ruby ruby-gc-notes/lab/wb_demo.rb ok       # 只跑"正确写法"
#   ruby ruby-gc-notes/lab/wb_demo.rb verify   # 只跑"漏屏障 -> GC.verify_internal_consistency"
#   ruby ruby-gc-notes/lab/wb_demo.rb stale    # 只跑"漏屏障 + minor GC"（读到别人的对象）
#
# 需要 ruby 头文件（rbenv 装的 ruby 自带）与 make。

require "rbconfig"
require "objspace"

EXT_DIR = File.join(__dir__, "wb_ext")
SO = File.join(EXT_DIR, "wbdemo.so")

def build!
  return if File.exist?(SO)

  Dir.chdir(EXT_DIR) do
    abort "extconf.rb failed" unless system(RbConfig.ruby, "extconf.rb", out: File::NULL, err: File::NULL)
    abort "make failed" unless system("make", out: File::NULL)
  end
end

# 把对象晋升成老对象：age 到 RVALUE_OLD_AGE(3) 才算老，每次标记加一
def promote!(obj)
  GC.start until ObjectSpace.dump(obj).include?('"old":true')
  obj
end

def run_case(name)
  build!
  $LOAD_PATH.unshift(EXT_DIR)
  require "wbdemo"

  box = promote!(WBDemo::Box.new)

  case name
  when "ok"
    box.set_barrier("young")
    GC.verify_internal_consistency
    GC.start(full_mark: false)
    puts "verify: 无输出（没有漏屏障）"
    puts "minor GC 之后: #{box.get.inspect}"
  when "verify"
    box.set_raw("young")
    GC.verify_internal_consistency      # 这里会打印 WB miss (O->Y) 然后 abort
    puts "verify: 没抓到（不该发生）"
  when "stale"
    box.set_raw("young-value")
    GC.start(full_mark: false)          # 同上，字符串已死
    Array.new(20_000) { |i| "reuse-#{i}" }  # 让空出来的槽位被别的东西占住
    puts "读到: #{box.get.inspect}（原本是 \"young-value\"）"
  else
    abort "unknown case: #{name}"
  end
end

CASES = {
  "ok"     => "正确：RB_OBJ_WRITE 之后 verify 干净、minor GC 后值还在",
  "verify" => "漏屏障：verify_internal_consistency 报 WB miss (O->Y)",
  "stale"  => "漏屏障 + minor GC + 复用：读到槽位里别的对象（静默错值）",
}

if ARGV[0]
  run_case(ARGV[0])
else
  CASES.each do |name, desc|
    out = `#{RbConfig.ruby} #{__FILE__} #{name} 2>&1`
    code = $?.exitstatus
    status = code.zero? ? "exit 0" : "exit #{code}"
    puts "== #{name}: #{desc}"
    puts out.lines.first(3).map { |l| "   #{l.chomp}" }
    puts "   (#{status})"
    puts
  end
end