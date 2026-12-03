# 第 2 章 · size class：把任意请求折成"标准尺寸"

> 对照源码：**jemalloc 5.2.1**（commit `ea6b3e9`）。文中 `src/xxx.c:123` 形式的行号均以该版本为准。
> 系列导航：[jemalloc 源码笔记](./README.md)。上一章：[第 1 章 · 全景](./01-overview.md)。

## 本章要回答的问题

1. 用户写 `malloc(33)`，jemalloc 为什么不能老老实实给 33 字节？
2. `8, 16, 32, 48, 64, 80, ...` 这串尺寸怎么算出来的，为什么不是等差数列？
3. 为什么有 48 这个尺寸类（size class），却没有 33 和 40？
4. `sz_size2index(1000)` 到底是查表还是现算？分界线为什么正好是 4096？
5. 一个 36 KiB 的大块为什么会被拉成 40 KiB，这次"凑整"发生在哪个函数里？

## 读完你会知道

- 量化（quantization）解决哪三件事，以及它的内部碎片有多大；
- `LG_QUANTUM` / `LG_PAGE` / `SC_LG_NGROUP` / `SC_LG_TINY_MIN` 四个旋钮如何唯一确定整张表；
- x86_64 上 36 个 small bin 与每个 bin 的 slab 页数；
- `sz_size2index` 两条路径的分工，和 `sz_index2size` 为什么不需要除法；
- large 尺寸的页对齐量化、`sz_s2u` 与 `sz_sa2u` 的差别。

## 2.1 为什么必须先量化

`void *malloc(size_t n)` 的 `n` 可以是 1 到 2^64-1 之间任何值，但内部管理的粒度不可能
也是 1 字节：

| 理由 | 说明 |
|---|---|
| 元数据成本 | 每个被管理的块都要记住"多大、属于谁"。块可以任意大小，这份记录就得按块存，块越小相对开销越大 |
| 复用 | 释放后要能被下次请求复用。尺寸千变万化时空闲块几乎无法互相顶替，等于把内存还给操作系统 |
| 对齐 | 返回的指针必须满足平台对齐要求（x86_64 上 16 字节），任意尺寸无法保证 |

于是有了量化：把请求尺寸向上取整到一张固定候选表，表里每一项就是一个
**size class（尺寸类）**。此后 bin、slab、bitmap、tcache 都以"size class 的编号
（index）"而不是字节数为键。

```
 malloc(33)
     |
     |  sz_size2index()
     v
 +------------+     +------------+     +--------------------+
 | 33 B req   | --> | size class | --> | bin #3: 48 B       |
 +------------+     |    48 B    |     | slab = 3 pages     |
                    +------------+     | 12 KiB / 48 = 256  |
                                       +--------------------+
```

代价是内部碎片（internal fragmentation）：要 33 字节，拿到 48 字节的 region，
多出的 15 字节在本次分配期间谁也用不了。

| 请求 | size class | 浪费 | 比例 | 请求 | size class | 浪费 | 比例 |
|---|---|---|---|---|---|---|---|
| 1 | 8 | 7 | 87.5% | 1000 | 1024 | 24 | 2.3% |
| 9 | 16 | 7 | 43.8% | 4097 | 5120 | 1023 | 20.0% |
| 33 | 48 | 15 | 31.3% | 14337 | 16384 | 2047 | 12.5% |
| 100 | 112 | 12 | 10.7% | 20000 | 20480 | 480 | 2.3% |

规律是"尺寸越大相对浪费越小"：64 B 到 large 的主体区间最坏不超过 20%，越接近组上界
越接近 12.5%；只有 8 字节以下的小请求最坏能浪费 87.5%，这也是 jemalloc 只保留一个
tiny class 的原因之一。

量化还会改变用户看到的"大小"：`malloc_usable_size()` 返回的是 size class 尺寸。
`arena_salloc()`（`include/jemalloc/internal/arena_inlines_b.h:184`）查一次 rtree 拿到
`szind`，然后 `return sz_index2size(szind);`（同文件 `:195`）；`je_malloc_usable_size()`
（`src/jemalloc.c:3722`）就是调用它。

## 2.2 四个旋钮

| 常量 | x86_64 默认 | 含义 | 定义 |
|---|---|---|---|
| `LG_QUANTUM` | 4（16 B） | 最小粒度（quantum），也是 ≥16 B 对象的对齐保证 | `include/jemalloc/internal/quantum.h:10` |
| `LG_PAGE` | 12（4 KiB） | 页大小，slab 与 extent 的基本单位 | configure 生成，见 `include/jemalloc/internal/pages.h:4` |
| `SC_LG_NGROUP` | 2（每组 4 类） | 每个"组"里放几个 size class | `include/jemalloc/internal/sc.h:171` |
| `SC_LG_TINY_MIN` | 3（8 B） | 最小 size class 的 log2 | `include/jemalloc/internal/sc.h:172` |

```c
/* include/jemalloc/internal/sc.h:171（节选） */
#define SC_LG_NGROUP 2
#define SC_LG_TINY_MIN 3
/* include/jemalloc/internal/sc.h:185 */
#define SC_NTINY (LG_QUANTUM - SC_LG_TINY_MIN)
#define SC_NPSEUDO SC_NGROUP
#define SC_LG_FIRST_REGULAR_BASE (LG_QUANTUM + SC_LG_NGROUP)
```

代入 x86_64：`SC_NGROUP = 4`，`SC_NTINY = 1`（只有一个 tiny class），
`SC_LG_FIRST_REGULAR_BASE = 6`。

## 2.3 三段式：tiny / pseudo / regular

`sc.h` 开头的长注释（`include/jemalloc/internal/sc.h:9` 到 `:42`）讲清了分组思想：
把尺寸轴按 2 的幂切成区间 `(base, 2*base]`，每区间等分 `SC_NGROUP` 份，每份宽
`delta = base / SC_NGROUP`，组内第 k 个类是 `base + k*delta`。这样"组内第 k 个 =
上一组第 k 个的两倍"（`sc.h:169` 的注释），index 与尺寸才能互相用位运算转换。

```
0   8   16  32  48  64  80  96 ...            14336 16384
|   |   |   |   |   |   |   |                   |     |
|---+---+---+---+---+---+---+--- ... -----------+-----+--->
 tiny  \________ pseudo ________/  \_ regular _/  \_ large _/
  1         4 classes                4 per octave   page
 class    16 B apart                               multiples
```

**tiny 段**只有 `SC_NTINY = 4 - 3 = 1` 个类：`1 << 3 = 8`。`sc.h:45` 起的注释解释：
小于 quantum 的请求不需要 16 字节对齐（"we don't support platforms with types with
alignment larger than their size"），放宽到 8 字节可以避免为 1..8 字节的请求浪费
16 字节。32 位平台 `LG_QUANTUM = 3`，这一段直接不存在。

**pseudo 段**是补救措施。正规组要求 `delta = base/4 ≥ quantum`，`base = 16` 时
`delta = 4 < 16` 违法，所以 `sc.h:63` 起的注释先放 `SC_NGROUP` 个间距等于 quantum
的类，凑到 `4 * 16 = 64` 作为第一个合法 base，即 16、32、48、64。因为前面有 tiny 段，
第一个类必须借用"上一段最后一个 base 减一"编码（`src/sc.c:138` 的 `lg_base--`），
于是 16 被写成 `lg_base=3, lg_delta=3, ndelta=1` → `8 + 1*8 = 16`，符合 `sc.h:137`
的不变式 `size == (1 << lg_base) + ndelta * (1 << lg_delta)`。

**regular 段**从 `lg_base = 6` 开始，`lg_delta = lg_base - 2`、`ndelta = 1..4`：
base=64/delta=16 → 80、96、112、128；base=128/delta=32 → 160、192、224、256；以此类推，
直到 `lg_base = SC_PTR_BITS - 2 = 62`（`sc.h:195`；最后一组只有 3 个类，由
`src/sc.c:177` 的 `ndelta_limit` 处理）。

| 段 | 个数 | 公式 |
|---|---|---|
| tiny | 1 | `SC_NTINY = LG_QUANTUM - SC_LG_TINY_MIN` |
| pseudo | 4 | `SC_NPSEUDO = SC_NGROUP` |
| regular | 227 | `4*(62-6+1)-1` |
| 合计 | 232 | `SC_NSIZES`（`sc.h:198`） |

### 为什么有 48，没有 33 和 40

64 以下（含 pseudo 段）间距固定 16 字节，表里只可能有 16 的倍数：16、32、48、64。
33 落在 `(32, 48]`，只能量化成 48；40 在同一区间，也变成 48。进入 regular 段后间距
变成 `base/4`，才出现 80、96、112 这种值。一句话：**小尺寸靠固定步长，大尺寸靠比例步长**。

## 2.4 36 个 small bin

**small bin** 是能从 slab 里切 region 的类，判定条件是 `size < page * ngroup`
（`sc.h:226` 的注释、`src/sc.c:73` 的实现）：

```c
/* src/sc.c:73 */
if (size < (ZU(1) << (lg_page + lg_ngroup))) {
	sc->bin = true;
	sc->pgs = slab_size(lg_page, lg_base, lg_delta, ndelta);
} else {
	sc->bin = false;
	sc->pgs = 0;
}
```

x86_64 的上界是 `4 KiB * 4 = 16 KiB`，所以 14336 是最后一个 small class，16384 恰好
等于上界被排除。`SC_NBINS = 1 + 4 + 4*(12+2-6) - 1 = 36`（`sc.h:229`）。

| bin | size | 页 | bin | size | 页 | bin | size | 页 |
|---|---|---|---|---|---|---|---|---|
| 0 | 8 | 1 | 12 | 256 | 1 | 24 | 2048 | 1 |
| 1 | 16 | 1 | 13 | 320 | 5 | 25 | 2560 | 5 |
| 2 | 32 | 1 | 14 | 384 | 3 | 26 | 3072 | 3 |
| 3 | 48 | 3 | 15 | 448 | 7 | 27 | 3584 | 7 |
| 4 | 64 | 1 | 16 | 512 | 1 | 28 | 4096 | 1 |
| 5 | 80 | 5 | 17 | 640 | 5 | 29 | 5120 | 5 |
| 6 | 96 | 3 | 18 | 768 | 3 | 30 | 6144 | 3 |
| 7 | 112 | 7 | 19 | 896 | 7 | 31 | 7168 | 7 |
| 8 | 128 | 1 | 20 | 1024 | 1 | 32 | 8192 | 2 |
| 9 | 160 | 5 | 21 | 1280 | 5 | 33 | 10240 | 5 |
| 10 | 192 | 3 | 22 | 1536 | 3 | 34 | 12288 | 3 |
| 11 | 224 | 7 | 23 | 1792 | 7 | 35 | 14336 | 7 |

页数由 `slab_size()` 求出——最小的、能让 slab 被 reg_size 整除的页数，即页大小与
尺寸类的最小公倍数：

```c
/* src/sc.c:43 */
while (!perfect) {
	perfect_slab_size = try_slab_size;
	size_t perfect_nregs = try_nregs;
	try_slab_size += page;
	try_nregs = try_slab_size / reg_size;
	if (perfect_slab_size == perfect_nregs * reg_size) {
		perfect = true;
	}
}
```

48 = 3 × 16，一页 4096/48 除不尽，两页 8192/48 也除不尽，三页 12288/48 = 256，所以
`pgs = 3`；同理 80 = 16 × 5 要 5 页（20480/80 = 256），96 = 32 × 3 要 3 页，
112 = 16 × 7 要 7 页。页数上限 7 正好是 `2*ngroup - 1`（`src/sc.c:39` 的注释）。
slab 越大 region 越多，但一个 region 空着就压着整块 slab，这条权衡见
[第 3 章 · arena / bin / slab](./03-arena-bin-slab.md)。

## 2.5 sz_size2index：两条路径

```c
/* include/jemalloc/internal/sz.h:163 */
JEMALLOC_ALWAYS_INLINE szind_t
sz_size2index(size_t size) {
	if (likely(size <= SC_LOOKUP_MAXCLASS)) {
		return sz_size2index_lookup(size);
	}
	return sz_size2index_compute(size);
}
```

`SC_LOOKUP_MAXCLASS = 1 << 12 = 4096`（`sc.h:246`）。为什么正好是 4096：

- 表项用 `uint8_t` 存 index，index ≤ 35 一字节足够（`sc.h:237` 的注释要求不超过 256 类）；
- 4096 以内相邻类间距最小是 8（8 → 16），所以可以把尺寸除以 8 压缩，表长只要
  `(4096 >> 3) + 1 = 513` 字节，约 9 条缓存行；
- 绝大多数分配都小于 4 KiB，快路径覆盖多数请求。

```c
/* include/jemalloc/internal/sz.h:154 */
JEMALLOC_ALWAYS_INLINE szind_t
sz_size2index_lookup(size_t size) {
	assert(size <= SC_LOOKUP_MAXCLASS);
	szind_t ret = (sz_size2index_tab[(size + (ZU(1) << SC_LG_TINY_MIN) - 1)
					 >> SC_LG_TINY_MIN]);
	assert(ret == sz_size2index_compute(size));
	return ret;
}
```

`(size + 7) >> 3` 就是"向上取整到 8 的倍数再除以 8"。敢这么压缩，是因为 4096 以内
没有两个 size class 的间距小于 8，向上取整到 8 的倍数绝不会跨过类边界。表在启动时
按"每个 8 字节桶填一次 index"生成（`src/sz.c:44` 起），步长就是 `SC_LG_TINY_MIN`。

慢路径全用移位和掩码：

```c
/* include/jemalloc/internal/sz.h:136（节选） */
{
	szind_t x = lg_floor((size<<1)-1);
	szind_t shift = (x < SC_LG_NGROUP + LG_QUANTUM) ? 0 :
	    x - (SC_LG_NGROUP + LG_QUANTUM);
	szind_t grp = shift << SC_LG_NGROUP;
	szind_t lg_delta = (x < SC_LG_NGROUP + LG_QUANTUM + 1)
	    ? LG_QUANTUM : x - SC_LG_NGROUP - 1;
	size_t delta_inverse_mask = ZU(-1) << lg_delta;
	szind_t mod = ((((size-1) & delta_inverse_mask) >> lg_delta)) &
	    ((ZU(1) << SC_LG_NGROUP) - 1);
	szind_t index = SC_NTINY + grp + mod;
	return index;
}
```

`x` 是 `size` 落在哪两个 2 的幂之间（等价于 `ceil(log2(size))`）；`shift`/`grp` 换算成
第几个 regular group（小于 64 的部分钳到 0）；`lg_delta = lg_base - 2` 是组内步长；
`mod` 用掩码取出"组内第几格"再 `& 3`。

代入 `size = 1000`：

```
size = 1000 = 0b1111101000
(size<<1)-1 = 1999 = 0b11111001111  -> x = lg_floor = 10
shift = x - (2+4) = 4               -> grp = shift<<2 = 16
lg_delta = x - 2 - 1 = 7            -> delta = 128
mod = ((999 & ~127) >> 7) & 3 = 7 & 3 = 3
index = SC_NTINY(1) + 16 + 3 = 20   -> sz_index2size(20) = 1024
```

没有循环也没有除法，代价是分支依赖 `size` 的数值，所以只放在 4096 以上。

## 2.6 sz_index2size：index 变回尺寸

```c
/* include/jemalloc/internal/sz.h:204 */
JEMALLOC_ALWAYS_INLINE size_t
sz_index2size(szind_t index) {
	assert(index < SC_NSIZES);
	return sz_index2size_lookup(index);
}
```

`sz_index2size_lookup()`（`sz.h:198`）就是 `sz_index2size_tab[index]`（`src/sz.c:24`
定义的表），debug 构建里额外 `assert` 它等于 `sz_index2size_compute()` 的结果。
反方向同样没有除法，因为 `index` 里已经编码了 `grp` 和 `mod`：

```c
/* include/jemalloc/internal/sz.h:179（节选） */
size_t reduced_index = index - SC_NTINY;
size_t grp = reduced_index >> SC_LG_NGROUP;
size_t mod = reduced_index & ((ZU(1) << SC_LG_NGROUP) - 1);
size_t grp_size_mask = ~((!!grp)-1);
size_t grp_size = ((ZU(1) << (LG_QUANTUM +
    (SC_LG_NGROUP-1))) << grp) & grp_size_mask;
size_t shift = (grp == 0) ? 1 : grp;
size_t lg_delta = shift + (LG_QUANTUM-1);
size_t mod_size = (mod+1) << lg_delta;
size_t usize = grp_size + mod_size;
```

- `grp` / `mod`：对 4 取商和余数，移位和掩码；
- `grp_size`：组的下界，`grp == 0` 时被 `grp_size_mask` 归零（pseudo 段没有 base）；
- `lg_delta = shift + 3`：组内步长；`mod_size = (mod+1) << lg_delta` 就是 `ndelta*delta`。

用 index 20 验证：`reduced = 19`，`grp = 4`，`mod = 3`，`grp_size = (1<<5)<<4 = 512`，
`shift = 4`，`lg_delta = 7`，`mod_size = 4<<7 = 512`，合计 1024，与表里第 20 项一致。

## 2.7 small / large / huge：三条边界

| 常量 | 值（x86_64） | 含义 | 定义 |
|---|---|---|---|
| `SC_SMALL_MAXCLASS` | 14336 | 最后一个从 slab 切的类 | `sc.h:253` |
| `SC_LARGE_MINCLASS` | 16384 | 第一个不走 slab 的类 | `sc.h:257` |
| `SC_LARGE_MAXCLASS` | 8070450532247928832 | 最大可分配尺寸（2^62 + 3*2^60） | `sc.h:265` |
| `SC_LOOKUP_MAXCLASS` | 4096 | 查表上限 | `sc.h:246` |

`SC_SMALL_MAXCLASS` 的算法：`SC_SMALL_MAX_BASE = 1 << (12+2-1) = 8192`，
`SC_SMALL_MAX_DELTA = 1 << 11 = 2048`，`8192 + 3*2048 = 14336`——base 为 8192 那一组
的第 3 格（第 4 格 16384 等于 `page*ngroup`，被判定不 binnable）。两者之间没有空隙：
14336 之后的下一类就是 16384，中间任何请求都量化到 16384。

从 16384 起 `delta` 至少一页，且只有页整数倍的类才进 extent 的空闲堆。这就是 `sc_t`
里 `psz` 字段的用途（`sc.h:281`），建表时由 `reg_size % PAGE == 0` 算出（`src/sc.c:67`）。
232 个类里只有 199 个是页整数倍（`SC_NPSIZES`），其余 33 个（8、16、32、48、80……）
只可能出现在 small 段。large 前几级实测是 16384 → 20480 → 24576 → 28672 → 32768 →
40960 → 49152：32768 之后跳到 40960，因为新 base 是 32768，`delta = base/4 = 8192`。

extent（页的连续区间）用 `sz_psz2ind` 映射成"页整数倍类的下标"再反查尺寸：

```c
/* src/extent.c:232（节选） */
size_t
extent_size_quantize_floor(size_t size) {
	size_t ret;
	pszind_t pind;
	assert(size > 0);
	assert((size & PAGE_MASK) == 0);
	pind = sz_psz2ind(size - sz_large_pad + 1);
	if (pind == 0) {
		return size;
	}
	ret = sz_pind2sz(pind - 1) + sz_large_pad;
	assert(ret <= size);
	return ret;
}
```

`+1` 是关键：让"恰好等于某个类"的尺寸落到该类的上一个桶，于是 `pind - 1` 给出
**不超过 size 的最大类**，即 floor。ceil 在 floor 之后补一步（`src/extent.c:266`）：
`ret < size` 时再取 `sz_pind2sz(sz_psz2ind(ret - sz_large_pad + 1)) + sz_large_pad`，
得到严格大于 size 的最小类。以 36 KiB 为例：`floor(36864) = 32768`，
`ceil(36864)` 等于 `sz_pind2sz(sz_psz2ind(32769))` = 40960。实测（§2.9）：

```
   bytes pszind     ceil  isSC
   32768     7    32768   yes
   36864     8    40960    no
   40960     8    40960   yes
```

`isSC = no` 说明 36864 不是合法 size class（9 个页，不是任何大类的尺寸），只能被拉到
40960。所以 `malloc(36864)` 的 usable size 是 40960，浪费 4 KiB——large 段量化的代价。

## 2.8 sz_s2u 与 sz_sa2u

`sz_s2u(size)` 回答"请求 size 会得到多大的 usable size"：

```c
/* include/jemalloc/internal/sz.h:250 */
JEMALLOC_ALWAYS_INLINE size_t
sz_s2u(size_t size) {
	if (likely(size <= SC_LOOKUP_MAXCLASS)) {
		return sz_s2u_lookup(size);
	}
	return sz_s2u_compute(size);
}
```

快路径是"查 index 再查 size 表"，慢路径（`sz.h:211`）用同样的位移掩码直接算上界。
`sz_sa2u(size, alignment)` 处理带对齐的分配，分两段：

```c
/* include/jemalloc/internal/sz.h:269（节选） */
if (size <= SC_SMALL_MAXCLASS && alignment < PAGE) {
	usize = sz_s2u(ALIGNMENT_CEILING(size, alignment));
	if (usize < SC_LARGE_MINCLASS) {
		return usize;
	}
}
```

依据在 `sz.h:270` 起的注释里：每个 small size class 的 region 至少按"尺寸二进制表示
里最低的那个非零 2 的幂"对齐（96 → 32、192 → 64；同一张表里 144 那行的 Base 2 写成
`10100000`，那是 160 的二进制，144 实际最低位是 16，可以当成注释笔误，不影响结论）。
所以先把 `size` 取整到 `alignment` 的倍数，再量化到 size class，得到的类天然满足对齐。
实测：

| 调用 | 结果 | 解释 |
|---|---|---|
| `sz_sa2u(100, 16)` | 112 | 100 已按 16 对齐，量化到 112 |
| `sz_sa2u(100, 32)` | 128 | 100 → 128（32 的倍数），128 是合法类 |
| `sz_sa2u(100, 64)` | 128 | 128 的最低位 1 就是 128，够 64 |
| `sz_sa2u(1000, 4096)` | 16384 | 走 large 段，至少 `SC_LARGE_MINCLASS` |
| `sz_sa2u(100, 8192)` | 16384 | alignment ≥ PAGE，直接进 large 分支 |

对齐 ≥ 页时（`sz.h:290` 起）走 large：先保证至少 `SC_LARGE_MINCLASS`，映射时再按
`alloc_size_min = esize + PAGE_CEILING(alignment) - PAGE`（`src/extent.c:1305`）多要
空间，并把起始地址上移到对齐点（`src/extent.c:989` 的 `leadsize`）。

## 2.9 实验：把整张表打印出来

在 `/tmp/jemalloc-5.2.1`（5.2.1，已 `configure` + `make`）下执行。`/tmp/scdump` 打印整张
bin 表，§2.4 的数字就出自它：

```bash
gcc -I include -I include/jemalloc/internal \
    -o /tmp/scdump /tmp/scdump.c src/sc.c src/div.c lib/libjemalloc.a
/tmp/scdump | sed -n '1,2p;4p;39p'
```

```
LG_QUANTUM=4 LG_PAGE=12 LG_SIZEOF_PTR=3
SC_NBINS=36 SC_NSIZES=232 SC_NPSIZES=199 SC_NTINY=1 SC_NPSEUDO=4
bin  0: size=     8 pgs=1 ndelta=0 lg_base=3 lg_delta=3
bin 35: size= 14336 pgs=7 ndelta=3 lg_base=13 lg_delta=11
```

第二个程序再打印 `sz_size2index`：

```c
#include <stdio.h>
#include "jemalloc/internal/jemalloc_preamble.h"
#include "jemalloc/internal/sc.h"
#include "jemalloc/internal/sz.h"

static const size_t reqs[] = {1, 8, 9, 16, 33, 40, 48, 49, 100,
    1000, 4096, 4097, 14336, 14337, 16384, 20000};

int main(void) {
    printf("LG_QUANTUM=%d LG_PAGE=%d SC_LG_NGROUP=%d SC_LG_TINY_MIN=%d\n",
        LG_QUANTUM, LG_PAGE, SC_LG_NGROUP, SC_LG_TINY_MIN);
    printf("NBINS=%d NSIZES=%d NPSIZES=%d NTINY=%d NPSEUDO=%d sizeof(sc_t)=%zu\n",
        SC_NBINS, SC_NSIZES, SC_NPSIZES, (int)SC_NTINY, (int)SC_NPSEUDO,
        sizeof(sc_t));
    printf("SMALL_MAXCLASS=%zu LARGE_MINCLASS=%zu LOOKUP_MAXCLASS=%zu\n",
        (size_t)SC_SMALL_MAXCLASS, (size_t)SC_LARGE_MINCLASS,
        (size_t)SC_LOOKUP_MAXCLASS);
    static sc_data_t d;
    sc_data_init(&d);
    sz_boot(&d);
    printf("\n%8s %4s %8s %8s %s\n", "req", "ind", "size", "s2u", "path");
    for (size_t i = 0; i < sizeof(reqs)/sizeof(reqs[0]); i++) {
        size_t s = reqs[i];
        printf("%8zu %4d %8zu %8zu %s\n", s, (int)sz_size2index(s),
            sz_index2size(sz_size2index(s)), sz_s2u(s),
            s <= SC_LOOKUP_MAXCLASS ? "table" : "compute");
    }
    printf("\n%8s %5s %8s %5s\n", "bytes", "pszind", "ceil", "isSC");
    for (int i = 8; i <= 10; i++) {
        size_t b = (size_t)i * 4096, c = sz_pind2sz(sz_psz2ind(b));
        printf("%8zu %5d %8zu %5s\n", b, (int)sz_psz2ind(b), c,
            c == b ? "yes" : "no");
    }
    printf("\nsz_sa2u(100,16)=%zu (100,32)=%zu (100,64)=%zu "
        "(1000,4096)=%zu\n", sz_sa2u(100, 16), sz_sa2u(100, 32),
        sz_sa2u(100, 64), sz_sa2u(1000, 4096));
    return 0;
}
```

```bash
gcc -I include -I include/jemalloc/internal -o /tmp/scdump2 \
    /tmp/scdump2.c src/sc.c src/div.c src/sz.c lib/libjemalloc.a
/tmp/scdump2
```

真实输出：

```
LG_QUANTUM=4 LG_PAGE=12 SC_LG_NGROUP=2 SC_LG_TINY_MIN=3
NBINS=36 NSIZES=232 NPSIZES=199 NTINY=1 NPSEUDO=4 sizeof(sc_t)=28
SMALL_MAXCLASS=14336 LARGE_MINCLASS=16384 LOOKUP_MAXCLASS=4096

     req  ind     size      s2u path
       1    0        8        8 table
       8    0        8        8 table
       9    1       16       16 table
      16    1       16       16 table
      33    3       48       48 table
      40    3       48       48 table
      48    3       48       48 table
      49    4       64       64 table
     100    7      112      112 table
    1000   20     1024     1024 table
    4096   28     4096     4096 table
    4097   29     5120     5120 compute
   14336   35    14336    14336 compute
   14337   36    16384    16384 compute
   16384   36    16384    16384 compute
   20000   37    20480    20480 compute

   bytes pszind     ceil  isSC
   32768     7    32768   yes
   36864     8    40960    no
   40960     8    40960   yes

sz_sa2u(100,16)=112 (100,32)=128 (100,64)=128 (1000,4096)=16384
```

可以自己核对的点：33 和 40 都进 index 3（48），47、48 也是；4096 走 `table`，4097 立刻
跳 `compute`；14337 越过 `SC_SMALL_MAXCLASS` 直接跳到 16384；`sizeof(sc_t) = 28`，
232 个类共 6496 字节，加上 `sz_size2index_tab`（513 B）、`sz_index2size_tab`（1856 B）、
`sz_pind2sz_tab`（1600 B），全部尺寸表约 10 KiB。

## 小结

1. 量化把任意请求折到固定候选表，用内部碎片换"元数据可预算、空闲块可复用、对齐可保证"。
2. 表由四个旋钮决定：`LG_QUANTUM`、`LG_PAGE`、`SC_LG_NGROUP`、`SC_LG_TINY_MIN`；
   x86_64 上是 4 / 12 / 2 / 3。
3. 尺寸轴分三段：tiny（只有 8）、pseudo（16/32/48/64，步长 = quantum）、
   regular（每个 2 的幂区间 4 类，步长 = base/4）；64 以下步长固定 16，所以有 48
   而没有 33 和 40。
4. small bin 共 36 个，上界 `page * ngroup = 16384`，最后一个是 14336；
   `SC_NSIZES = 232`，其中页整数倍 199 个。
5. slab 页数取"页大小与尺寸类的最小公倍数"对应的最小页数，于是有 1/2/3/5/7。
6. `sz_size2index` 在 4096 处分叉：以下查 513 字节压缩表，以上用 `lg_floor` 加掩码现算；
   反方向 `sz_index2size` 同样只用移位和查表。
7. large 段只接受页整数倍的类，`extent_size_quantize_floor/ceil` 负责把 extent 吸附到
   这些类上；`sz_sa2u` 利用"size class 的最低位决定对齐"实现对齐分配。

## 自测

1. 若把 `SC_LG_NGROUP` 改成 3，`SC_NGROUP` 是多少？bin 数会变成多少？
   （提示：`SC_NBINS` 公式里 `SC_NGROUP` 出现两次，见 `sc.h:229`。）
2. `sz_size2index(5000)` 走哪条路径、结果多少？为什么不是 4096？
   （见 §2.5、§2.9 输出。）
3. 48 这个 bin 的 slab 为什么要 3 页，而 64 只要 1 页？（见 §2.4 的 `slab_size()`。）
4. `extent_size_quantize_ceil(32768)` 和 `ceil(32769)` 分别返回什么？为什么？
   （见 §2.7，注意 `+1` 的作用。）
5. `sz_sa2u(100, 128)` 返回 128，真的能保证 128 字节对齐吗？依据是什么？（见 §2.8。）

## 延伸

- 下一章：[第 3 章 · arena / bin / slab](./03-arena-bin-slab.md)：36 个 bin 如何挂到
  arena 上，slab 内部怎么用 bitmap 切 region。
- 相关源码：`include/jemalloc/internal/sc.h`（宏与 `sc_t`）、`src/sc.c`（建表）、
  `include/jemalloc/internal/sz.h`（尺寸换算内联函数）、`src/sz.c`（三张启动表）、
  `src/extent.c:233` 起（large 量化）。
- 想动手改表：`sc_data_update_slab_size()`（`src/sc.c:294`）可在测试里覆盖某些类的
  slab 页数，`test/unit/sc.c` 有现成用例。
