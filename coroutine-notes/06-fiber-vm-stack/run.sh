#!/usr/bin/env bash
# 跑 06-fiber-vm-stack 下的全部实验
#
#   bash run.sh              # 用 PATH 里的 ruby
#   RUBY=/path/to/ruby bash run.sh
#
# 全部实验只依赖 Ruby 标准库，不装 gem；数字随机器变化，比较的是同机比例。

set -uo pipefail
cd "$(dirname "$0")"

RUBY=${RUBY:-ruby}
FLAGS=${FLAGS:---disable-gems}

echo "ruby: $($RUBY -v)"
echo

echo "===== 1. 切换成本 ====="
$RUBY $FLAGS bench_switch.rb || exit 1

echo
echo "===== 2. 创建成本 ====="
$RUBY $FLAGS bench_create.rb || exit 1

echo
echo "===== 3. 内存账本 ====="
$RUBY $FLAGS bench_memory.rb || exit 1

echo
echo "===== 4. 栈上限（两种栈各自的边界）====="
$RUBY $FLAGS bench_stack.rb || exit 1

echo
echo "===== 5. 调度权与并行 ====="
$RUBY $FLAGS bench_preempt.rb 2>&1 | grep -v 'experimental and may change' || exit 1
