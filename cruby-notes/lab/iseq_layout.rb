#!/usr/bin/env ruby
# frozen_string_literal: true

# 打印一个方法/一段代码的 ISeq 在内存里的三层，并解码 iseq_encoded 的前若干 word。
#
#   ruby cruby-notes/lab/iseq_layout.rb              # 默认看 demo(n) = n * 2
#   ruby cruby-notes/lab/iseq_layout.rb 'def f(a, b) = a + b; method(:f)'
#
# 三层：
#   1. rb_iseq_t        —— T_IMEMO 对象，结构体就躺在 Ruby 堆页里的 40 B 槽位中
#   2. constant body    —— ZALLOC 出来的元数据（Ruby 的 malloc）
#   3. iseq_encoded     —— ALLOC_N(VALUE, ...) 出来的指令数组（Ruby 的 malloc）
#
# 地址用 /proc/self/maps 判定落在哪个映射；读之前先确认可读，
# 指针失效（比如刚好碰上 compaction）时打印 unmapped 而不是崩。
#
# 版本：对本机 CRuby 3.3.8 与 4.0.3 都适用（两个偏移一致：
#   RTypedData.data 在 +32；rb_iseq_struct.body 在 +16；
#   rb_iseq_constant_body 里 iseq_size 在 +4、iseq_encoded 在 +8）。

require "fiddle"
require "objspace"

MAPS = File.readlines("/proc/self/maps").filter_map do |line|
  range, perms, *rest = line.split
  lo, hi = range.split("-").map { |x| x.to_i(16) }
  next unless perms&.start_with?("r")

  [lo, hi, perms, rest[3] || "(anon)"]
end

def mapping(addr)
  MAPS.find { |lo, hi, _perms, _name| addr >= lo && addr < hi }
end

def readable?(addr, len)
  return false if addr.nil? || addr < 0x1000

  m = mapping(addr)
  m && addr + len <= m[1]
end

def where(addr)
  m = mapping(addr)
  return "unmapped" if m.nil?

  perms, name = m[2], m[3]
  kind = perms.include?("x") ? "code" : (name == "(anon)" ? "anon" : "data")
  label = name == "(anon)" ? "" : " #{File.basename(name)}"
  "#{perms} #{kind}#{label}"
end

def u64(addr, off)
  return nil unless readable?(addr + off, 8)

  Fiddle::Pointer.new(addr)[off, 8].unpack1("Q")
end

def u32(addr, off)
  return nil unless readable?(addr + off, 4)

  Fiddle::Pointer.new(addr)[off, 4].unpack1("L")
end

# rb_iseq_t 的地址 → [body, iseq_size, iseq_encoded]
# 正常路径：body = iseq[16]；body 里 size @+4、encoded @+8。
# 若某天布局变了，退化成在 iseq 的 5 个 word 里找“看起来像 body”的指针。
def probe(iseq)
  cands = [u64(iseq, 16)] + (1..4).map { |i| u64(iseq, i * 8) }
  cands.compact.each do |body|
    size = u32(body, 4)
    code = u64(body, 8)
    next unless size && code && size > 0 && size < 1_000_000 && readable?(code, 8)

    return [body, size, code]
  end
  nil
end

def decode(word)
  return "nil" if word.nil?
  return "指令标签（code）" if where(word).include?("code")

  if word & 1 == 1 # special const：fixnum
    "VALUE #{((word - 1) / 2)}"
  elsif word.zero?
    "0"
  elsif readable?(word, 8)
    "指针 → #{where(word)}"
  else
    "立即数 0x#{word.to_s(16)}"
  end
end

code = ARGV[0] || "def demo(n) = n * 2; method(:demo)"
meth = eval(code) # rubocop:disable Security/Eval
iseqw = RubyVM::InstructionSequence.of(meth)
abort "拿不到 ISeq（参数要返回一个 Method/Proc）" unless iseqw

GC.disable # 别让 compaction 在读取途中搬走对象
wrapper = ObjectSpace.dump(iseqw)[/"address":"(0x[0-9a-f]+)"/, 1].to_i(16)
iseq = u64(wrapper, 32) # RTypedData.data → rb_iseq_t
body, size, encoded = probe(iseq)
abort "解析 rb_iseq_t 失败（布局可能变了）" unless body

puts "wrapper  #{format('0x%016x', wrapper)}  #{where(wrapper)}"
puts "iseq     #{format('0x%016x', iseq)}  #{where(iseq)}"
puts "         页首 #{format('0x%x', iseq & ~0xffff)}（64 KB 页）+ 0x#{(iseq & 0xffff).to_s(16)}"
puts "body     #{format('0x%016x', body)}  #{where(body)}"
puts "encoded  #{format('0x%016x', encoded)}  #{where(encoded)}"
puts
puts "iseq_size = #{size} 个 word（每个 8 B）= #{size * 8} B"
puts "memsize_of(wrapper) = #{ObjectSpace.memsize_of(iseqw)} B"
puts
puts "iseq_encoded 前 12 个 word："
[12, size].min.times do |i|
  w = u64(encoded, i * 8)
  puts format("  [%2d] 0x%016x  %s", i, w || 0, decode(w))
end
puts
puts "对照反汇编（前 8 行）："
puts iseqw.disasm.lines.first(8).map { |l| "  #{l}" }.join