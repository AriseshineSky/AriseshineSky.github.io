#!/usr/bin/env bash
# 无 root 也能跑的部分；E2/E5/E6 见 README。
set -uo pipefail
cd "$(dirname "$0")"

gcc -O1 -Wall -o pagelab pagelab.c || exit 1

echo "== E1 逐页看 pagemap：present / soft-dirty（PFN 需要 root）=="
./pagelab present 8 3

echo
echo "== E2 换成 root 跑，PFN 就出来了 =="
echo "   sudo ./pagelab present 8 3"

echo
echo "== E3 缺页次数与页表开销：4 KB 页 vs 大页 =="
./pagelab thp 256

echo
echo "== E4 系统级页表账：sum(VmPTE) vs /proc/meminfo 的 PageTables =="
sum=0
for f in /proc/[0-9]*/status; do
  v=$(awk '/^VmPTE:/{print $2}' "$f" 2>/dev/null)
  [ -n "${v:-}" ] && sum=$((sum + v))
done
page_tables=$(awk '/^PageTables:/{print $2}' /proc/meminfo)
printf "   sum(VmPTE)  = %8d kB\n" "$sum"
printf "   PageTables  = %8s kB\n" "$page_tables"
printf "   差额        = %8d kB  （内核线程 / init_mm 的页表，不属于任何进程的 mm）\n" \
       "$((page_tables - sum))"

echo
echo "== E5 真实页表项（需要 root，且内核要有 PROC_KCORE）=="
echo "   sudo grep -E ' (init_top_pgt|page_offset_base)\$' /proc/kallsyms"
echo "   sudo gdb -q -batch -ex 'x/8gx 0x<init_top_pgt>' /proc/kcore"
echo "   ./decode_entry.py 0x<读到的值>"
