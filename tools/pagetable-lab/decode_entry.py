#!/usr/bin/env python3
"""把一个 x86-64 页表项（PGD/PUD/PMD/PTE 的 64 位值）摊开成标志位 + 物理地址。

用法： ./decode_entry.py 0x80000000a3c067  （数值来自 gdb 读 /proc/kcore，或自己的 dump）
"""
import sys

BITS = [("P", 0, "present"), ("RW", 1, "writable"), ("US", 2, "user"),
        ("PWT", 3, "write-through"), ("PCD", 4, "cache-disable"),
        ("A", 5, "accessed"), ("D", 6, "dirty"), ("PS", 7, "page-size(大页)"),
        ("G", 8, "global"), ("NX", 63, "no-execute")]

def decode(v: int) -> str:
    out = [f"raw = {v:#018x}"]
    setflags = [f"{name}" for name, bit, _ in BITS if (v >> bit) & 1]
    out.append("标志: " + (" ".join(setflags) if setflags else "(无)"))
    pfn = (v >> 12) & ((1 << 40) - 1)
    out.append(f"PFN = {pfn:#x}   物理地址 = {pfn << 12:#x}")
    if not v & 1:
        out.append("P=0：没有映射（或这级表不存在），访问会触发 #PF")
    elif v & 0x80:
        out.append("PS=1：这是叶子大页（PMD 级 = 2 MB，PUD 级 = 1 GB）")
    else:
        out.append("PS=0：指向下一级页表页（表页本身的物理地址就是上面的 PFN）")
    return "\n".join(out)

if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    print(decode(int(sys.argv[1], 0)))
