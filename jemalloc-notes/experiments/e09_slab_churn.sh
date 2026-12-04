#!/bin/bash
# e09：用 5 万个空文件把 Slab 抬高（第 9 章 §9.14）
# 不需要 root：只读 /proc/meminfo。展示 dentry/inode 这类"可回收但不泄漏"的增长。
set -u

slab() {
  awk '/^Slab:/{printf "Slab=%s kB ", $2}
       /^SReclaimable:/{printf "SReclaimable=%s kB ", $2}
       /^SUnreclaim:/{printf "SUnreclaim=%s kB ", $2}
       /^Shmem:/{printf "Shmem=%s kB", $2}' /proc/meminfo
  echo
}

D=$(mktemp -d /tmp/slabchurn.XXXXXX)
trap 'rm -rf "$D"' EXIT

echo "--- baseline ---";                slab

for i in $(seq 100); do
  mkdir -p "$D/d$i"
  for j in $(seq 500); do : > "$D/d$i/f$j"; done
done
echo "--- after 50k empty files ---";   slab

rm -rf "$D"
echo "--- after rm -rf ---";           slab

cat <<'NOTE'

读法：
  * Slab 涨、SUnreclaim 也涨 —— 文件还挂着（dentry/inode 引用计数不为零），不能回收；
  * rm -rf 之后回落 —— 说明这是缓存而不是泄漏；
  * 判据：SReclaimable 涨属于正常缓存，SUnreclaim 单调涨不降才要怀疑泄漏。
NOTE