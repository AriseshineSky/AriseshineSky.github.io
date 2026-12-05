---
title: "Git 的工作原理（二）：index 深挖——为什么 status 会快、会慢、会撒谎"
date: 2026-12-05 16:30:00 +0800
categories: [tooling, git]
tags: [git, git-internals, index, sparse-checkout, fsmonitor, performance]
description: >-
  拆开 .git/index 这个二进制文件：DIRC 头、条目里的 stat 缓存、v2/v3/v4 与前缀压缩、
  TREE/UNTR/FSMN/link/sdir/EOIE/IEOT 扩展，以及 racy-git 的判定规则。附实测：v4 省 17%、
  split index 12 KB、sparse index 249 条 vs 10000 条、untracked cache 把 getdents 从 10 次降到 4 次。
---

> 《Git 原理与实战》专栏第 2 篇，导航：[Git 原理与实战](/learning/git/)。
> 上一篇：[四个对象、一个引用、一个索引](/posts/git-object-model/)。
>
> 对照版本：`git 2.55.0`，源码钉在 [`git/git@v2.55.0`](https://github.com/git/git/tree/v2.55.0)。文末有源码索引。

## 零、为什么值得单独讲 index

git 有四个核心结构（对象库、引用、index、packfile），其中**每次操作都要读、而且天天在读的只有 index**：
`git status`、`git diff`、`git add`、`git commit`、`git stash` 全都要先把它 mmap 进来。

上一篇说过它有三份职责。真正影响体验的是第二条：**stat 缓存**。有了它，`git status` 才能在没有改动的
仓库里"几毫秒返回"，而不用把 10 万个文件全部读一遍算哈希。也是因为它，`git status` 偶尔会"撒谎"。

这一篇回答四个问题：

1. index 的字节是怎么排的（v2 / v3 / v4 差在哪）
2. 那些 `TREE` / `UNTR` / `link` / `sdir` 扩展分别是什么时候出现的
3. `status` 到底怎么判断"这个文件改了"，以及 racy-git 这个坑
4. 三个工程旋钮（v4、split index、sparse index）实测能省多少

## 一、文件布局：头 + 条目 + 扩展

```console
$ xxd .git/index | head -2
00000000: 4449 5243 0000 0002 0000 0001 6b14 89b4  DIRC........k...
00000010: 16e2 d854 6b14 89b4 16e2 d854 0000 002d  ...Tk......T...-
```

三段结构：**12 字节头**（`DIRC` + 版本 + 条目数）→ **N 个条目**（8 字节对齐）→ **扩展区**
（可选，4 字节签名 + 4 字节长度 + 内容）。魔数定义在 `read-cache-ll.h:12`：`0x44495243 /* "DIRC" */`。

支持的版本范围很窄，只有 2、3、4，见 `read-cache-ll.h:19-20` 的 `INDEX_FORMAT_LB 2` / `INDEX_FORMAT_UB 4`。
读到范围外的版本，git 直接 `error("index file version %d")` 退出——这就是"旧版 git 打不开新 index"的全部原因。

### 1.1 每个条目存了什么

结构体在 `read-cache.c:1667`，注释里连可变长度的尾巴都写了：

```c
struct ondisk_cache_entry {
	struct cache_time ctime;   /* 秒 + 纳秒 */
	struct cache_time mtime;
	uint32_t dev;
	uint32_t ino;
	uint32_t mode;
	uint32_t uid;
	uint32_t gid;
	uint32_t size;
	/* 后面跟着 hash、flags、name */
```

`git ls-files --debug` 就是把它翻译成人话：

```console
$ git ls-files --debug f.txt
f.txt
  ctime: 1796509136:386879864
  mtime: 1796509136:386879864
  dev: 45	ino: 123327
  uid: 1000	gid: 1001
  size: 4	flags: 0
```

注意 `ctime/mtime` 是 **32 位秒 + 32 位纳秒**。纳秒精度是 2008 年前后加进去的（`GIT_INDEX_VERSION=2`
时代），它直接决定了后面 racy-git 有多难触发。

`mode` 只保留 git 关心的那几个值（`100644` / `100755` / `120000` 符号链接 / `160000` submodule）；
`flags` 低 12 位是**路径长度**，高 4 位是 stage（0 = 正常，1/2/3 = 冲突的 base/ours/theirs）——
这就是"冲突时同一个路径在 index 里有三条"的实现方式。

### 1.2 v2 → v3 → v4：两个小改动 + 一个压缩

| 版本 | 关键变化 | 兼容性 |
| --- | --- | --- |
| v2 | 基础格式（上面的内容） | 1998 年起的事实标准 |
| v3 | `flags` 不够用时加 `flags2`（`CE_EXTENDED`） | 支持 `CE_SKIP_WORKTREE`、`CE_INTENT_TO_ADD` |
| v4 | **路径前缀压缩** + 取消末尾 padding | 需要 1.6 以后 |

v4 值得单独看，因为它是唯一能明显减小 index 的版本。文档在 `Documentation/gitformat-index.adoc:139`：

```text
(Version 4) In version 4, the entry path name is prefix-compressed
relative to the path name for the previous entry (also, the padding
after the pathname is gone).
```

也就是说：条目 A 是 `pkg1/sub/f1.txt`，条目 B 只存 "和 A 的公共前缀长度 + 剩余部分"。
git 的 index 是按路径字典序排的，同一个目录下的文件前缀高度相同，压缩率自然高。实测（10,000 个文件、
`pkgN/sub/fM.txt` 结构）：

```console
$ git update-index --index-version 2 && wc -c < .git/index
845291
$ git update-index --index-version 4 && wc -c < .git/index
703566        # -17%
```

17% 不算夸张，因为每个条目里 62 字节的定长部分（stat + 哈希）省不掉。路径越深越省——`a/b/c/d/e/f.rb`
这类前端/Java 项目能省 30% 以上。

## 二、扩展区：index 的"插件机制"

条目之后是扩展区。规则很简单：读到 4 字节签名 + 4 字节长度，跳过；**不认识的必须忽略**（前向兼容）。
唯一例外是 `link` 这种"必须理解否则会读错"的扩展——不认它就直接拒绝。

常见的扩展：

| 签名 | 内容 | 什么时候出现 |
| --- | --- | --- |
| `TREE` | cache-tree：每个目录子树的对象 ID | 有提交过的目录；让 `git commit` 不用重算 tree |
| `REUC` | 冲突解决时保存的"原方案" | 解决冲突期间；`rerere` 的基础 |
| `UNTR` | untracked cache：每个目录的扫描结果 | `core.untrackedCache=true` |
| `FSMN` | fsmonitor 的"上次看到的位置" | `core.fsmonitor=true` |
| `link` | split index 指针 | `git update-index --split-index` |
| `sdir` | sparse index 标记（条目里有"整目录"条目） | `git sparse-checkout --sparse-index` |
| `EOIE` | End of Index Entry，定位扩展区起点 | `index.recordEndOfIndexEntries` |
| `IEOT` | Index Entry Offset Table，多线程读 index | `index.threads > 1` |

读扩展的入口是 `read-cache.c:1732` 的 `read_index_extension()`，一个大 `switch` 按签名分发。
实测在一个"提交过 + 开了 untracked cache"的 20,000 文件仓库里，index 尾部真的躺着这两块：

```console
$ python3 -c '...扫 .git/index 找签名...'
size: 1672614 version: 2 entries: 20000
  TREE @1599364 size=29925
  UNTR @1629297 size=43289
```

`TREE` 占 29 KB、`UNTR` 占 43 KB——扩展本身也是要占空间的，所以"打开这些开关"不是免费的。

### 2.1 `TREE` 扩展顺手解释了 `git commit` 为什么快

cache-tree 存的是"这个目录当前对应的 tree 对象 ID（如果已有的话）"。`git commit` 时如果某个子目录
没有任何变化，它的 cache-tree 直接复用，只需重算变更路径上的几个目录。1000 个目录改 1 个文件，
`git commit` 只写 3 个 tree（根、变更目录、文件所在子目录）——这就是上一篇"tree 只记录变化层"的工程实现。

## 三、stat 缓存与 racy-git：`status` 的判定规则

### 3.1 判定流程

对一个**已跟踪**文件，`git status` 的判定是短路求值的：

1. 比对 `ctime/mtime/size/ino/dev`（以及 `core.checkStat` 决定要不要比 uid/gid）。
   **全都相同 → 直接认为没改，连文件都不打开。**
2. 有任何一项不同 → 打开文件、算 blob 哈希、和 index 里的哈希比。
3. 哈希相同 → 更新 index 里的 stat（`git update-index --refresh` 就是手动做这一步），状态仍是"干净"。
4. 哈希不同 → 报告 modified。

第 1 步就是"`git status` 快"的全部秘密。也解释了上一篇那个实验：

```console
$ touch hello.txt && git status --short     # 空：mtime 变了 → 重新算哈希 → 内容一样 → 干净
```

### 3.2 racy-git：当 stat 看起来"太干净"时

问题在于：如果文件在**同一次 stat 精度内**被修改，且大小不变，那么"stat 相同"就是**不可信**的。
极端例子：`git add` 之后紧接着（同一纳秒）把 `abc` 改成 `abd`——stat 完全一致，但内容变了。

git 的处理是：**如果一个条目的 mtime 等于（或晚于）index 文件的 mtime，就把它标记为 "racily clean"**，
强制走第 2 步算哈希。判定函数是 `read-cache.c:370` 的 `is_racy_timestamp()`，
清理动作在 `read-cache.c:2560` 的 `ce_smudge_racily_clean_entry()`（必要时把 index 里的 size 清成 0，
让下一次判断必然走哈希路径）。

实测（用 Python 把 mtime 精确改回 index 记录的那个纳秒值）：

```console
$ git ls-files --debug f.txt
  mtime: 1796509136:386879864      # index 里记的
  size: 4
# 改成 'abd\n'（同样 4 字节），并把 mtime 精确回写
$ git status --short
 M f.txt                           # 仍然被发现 → 说明走的是内容比较
```

这件事对开发者的实际含义：**`git status` 是"stat 快速路径 + 内容兜底"，不是"只看 mtime"**。
所以它不会因为 `touch` 误报，也不会因为同秒修改漏报。真正会漏报的是下面两种显式配置。

### 3.3 两个"故意的谎言"

| 配置 | 存到哪 | 语义 | 风险 |
| --- | --- | --- | --- |
| `git update-index --assume-unchanged` | `CE_VALID`（`read-cache-ll.h:36`，0x8000） | "我保证这个文件不变" | `status`/`add` 直接跳过，改动会**静默丢失** |
| `git sparse-checkout`（非 cone） | `CE_SKIP_WORKTREE`（`read-cache-ll.h:71`，1<<30） | "这个文件本来就不该在工作区" | 同上，但至少语义是"稀疏检出" |

`CE_SKIP_WORKTREE` 是正牌用途（稀疏检出），`--assume-unchanged` 是给大仓库跳过编译产物的性能开关。
两者都**不是**"忽略文件"——想忽略请用 `.gitignore`（针对未跟踪文件）。

## 四、三个工程旋钮，实测省多少

现在把 index 的机制换算成"能省多少字节/多少系统调用"。测试仓库：10,000 个文件（`pkg1..200/sub/f1..50.txt`），
以及一个 20,000 跟踪文件 + 20,000 未跟踪文件的仓库。

| 场景 | 结果 | 结论 |
| --- | --- | --- |
| index v2 | 845,291 B | 基线 |
| index v4 | 703,566 B | **‑17%**，深路径更省 |
| split index | 主 index 12,231 B + `sharedindex.*` | 频繁 `add` 时只重写主 index |
| sparse index（只检出 `pkg1`） | 24,527 B（全量 845 KB） | **‑97%**，`--sparse` 只有 249 条 |
| untracked cache（`-unormal`） | 系统调用 327 → 314，`getdents64` 10 → 4 | 主要省目录扫描 |
| untracked cache（`-uall`） | 墙钟无差异（24 ms vs 24 ms） | 仍要 `lstat` 全部 20k 文件 |

### 4.1 split index

```console
$ git update-index --split-index
$ ls .git | grep -E 'sharedindex|^index'
index
sharedindex.439a5b44ef5132efac4686e40fc296c33b050ce0
$ wc -c < .git/index
12231
```

机制：把"绝大多数没变的条目"放进 `sharedindex.<hash>`，主 index 只存增量 + 一个 `link` 扩展指向它。
`git add` 一次只重写 12 KB 而不是 845 KB。实现在 `split-index.c:452` 的 `add_split_index()`，
写盘路径是 `split-index.c:235` 的 `prepare_to_write_split_index()`。

适合：文件几十万、`add`/`commit` 频繁的仓库（大 monorepo、前端项目）。
代价：多一个文件，`link` 扩展让 index 不能简单拷贝/回滚。

### 4.2 sparse index

```console
$ git sparse-checkout init --cone --sparse-index
$ git sparse-checkout set pkg1
$ wc -c < .git/index
24527
$ git ls-files --sparse | wc -l
249
$ git ls-files | wc -l
10000
```

sparse index 的关键是：**目录可以作为一个条目存在**（`mode 040000`），而不是 50 个文件条目。
所以 `pkg2/` 到 `pkg200/` 各占一行，index 从 845 KB 掉到 24 KB。标记扩展是 `sdir`
（`Documentation/gitformat-index.adoc:417`），展开逻辑在 `sparse-index.c:201` 的 `convert_to_sparse()`
与 `sparse-index.c:462` 的 `ensure_full_index()`。

顺带一个实战细节：如果工作区里还有稀疏模式之外的残留文件，git 会给你这段提示（我实测撞到了）：

```text
hint: The sparse index is expanding to a full index, a slow operation.
hint: Your working directory likely has contents that are outside of
hint: your sparse-checkout patterns. ...
```

意思是"你这次操作需要完整 index，我在原地展开，慢一次"。`git ls-files`（不带 `--sparse`）就是这种操作，
`git ls-files --sparse` 不需要。**判断一条命令会不会打回全量，看它是否需要遍历所有路径**。

### 4.3 untracked cache：省的是 `readdir`

`UNTR` 扩展把"每个目录里有哪些未跟踪文件"记进 index，下次只有目录 mtime 变了才重新扫。
实测（200 个跟踪文件 + 20,000 个未跟踪文件）：

```console
$ strace -c -f -e trace=newfstatat,getdents64 git status --porcelain   # 无缓存
263 newfstatat   10 getdents64    total 327
$ git config core.untrackedCache true && git update-index --untracked-cache
$ strace -c -f -e trace=newfstatat,getdents64 git status --porcelain   # 有缓存
263 newfstatat    4 getdents64    total 314
```

`getdents64` 从 10 次降到 4 次、耗时从 258 µs 降到 9 µs。为什么只有 10 次？因为默认
`status.showUntrackedFiles=normal` 会把未跟踪**目录**折叠成一行（`gen/`），根本不进目录里扫。
换成 `-uall` 之后两边都是 8,272 次系统调用、24 ms——因为这时必须 `lstat` 每个未跟踪文件，
而 untracked cache 只能省"目录扫描"，省不掉"逐个文件比对"。**所以这个开关的收益取决于你怎么用 `status`。**

代码在 `dir.c`：写 UNTR 是 `:3614` 的 `write_one_dir()`，失效逻辑在 `:4015` 的
`untracked_cache_invalidate_path()`。

### 4.4 fsmonitor：把 `lstat` 也省掉

untracked cache 之后还剩一块成本：对**已跟踪**文件的 `lstat`。fsmonitor 让操作系统/守护进程告诉 git
"哪些文件动过"，git 只查这些——入口是 `fsmonitor.c:506` 的 `refresh_fsmonitor()`，结果存在 `FSMN` 扩展里。
Linux 上 git 自带的是 hook 协议（`core.fsmonitor=<path>`），Windows/macOS 有内置的
`fsmonitor--daemon`（`git fsmonitor--daemon status` 在不支持的平台上会直接告诉你）。

实践建议：`core.untrackedCache=true` 基本无脑开；`fsmonitor` 在 macOS/Windows 上收益明显，
Linux 上要自己接一个 hook，收益取决于文件系统。

## 五、把 `git status` 的路径串起来

现在可以完整复述一次 `git status`：

1. `verify_hdr()` 校 index（`read-cache.c:1701`，魔数 + 版本 + 尾部哈希）。
2. 读条目，按需应用扩展（`read_index_extension()`），`TREE` 直接给出"哪些目录没变"。
3. 读 `HEAD` 的 tree，和 index 比对 → **staged 变更**（`git diff --cached` 的内容）。
4. 遍历 index 条目逐个 stat：命中缓存就跳过，否则算哈希 → **unstaged 变更**（`git diff` 的内容）。
5. 扫未跟踪路径（有 `UNTR` 就复用）→ **untracked** 列表。

第 3 步和第 4 步正好对应上一篇那张"三个区域 + 两条 diff"的表。**注意 `status` 从来不需要读工作区里
所有文件的内容**——除非 stat 说它们可能变了。

## 六、五条实操结论

1. **别手动删 `.git/index`**。删掉不是"重置暂存区"，而是让 git 认为所有文件都未跟踪 + 全部已修改，
   下一步很容易 `git add` 出一个巨型提交。要重置用 `git reset`。
2. **`git add` 之后再改文件，`status` 会同时显示两列**（`MM`）：index 里有旧内容、工作区是新内容。
   这不是 bug，是三个区域各自独立的必然结果。
3. **改了文件但 `status` 显示干净，先怀疑 `--assume-unchanged` / `--skip-worktree`**：
   `git ls-files -v | grep -E '^[a-z]'` 能把它们列出来（小写 = 被标记过）。
4. **大仓库先开 `core.untrackedCache` + index v4**，再考虑 split index；sparse index 要和
   sparse-checkout 一起用，且注意"哪条命令会打回全量"。
5. **`git status` 的耗时基本等于"stat 了多少次 + 读了多少目录"**，所以 `-uno` / `-unormal` / `-uall`
   是三个不同量级的操作，脚本里尽量用前两个。

## 七、复现

```bash
git --version                # 2.55.0
# 10,000 个文件，测 v2/v4、split index、sparse index
for d in $(seq 1 200); do mkdir -p pkg$d/sub
  for f in $(seq 1 50); do echo "$d $f" > pkg$d/sub/f$f.txt; done; done
git add -A && git commit -qm init
git update-index --index-version 4 && wc -c < .git/index
git update-index --split-index && wc -c < .git/index
git sparse-checkout init --cone --sparse-index && git sparse-checkout set pkg1
git ls-files --sparse | wc -l

# untracked cache 的系统调用差异
strace -c -f -e trace=newfstatat,getdents64 git status --porcelain
```

（把仓库放在普通 ext4 而不是 `/tmp`（tmpfs）上再测，否则目录扫描的开销会被内存吃掉。）

## 结论速记

- index = 12 字节头（`DIRC` + 版本 2/3/4 + 条目数）+ 条目 + 扩展区；版本只有 2、3、4 可用。
- 条目里 62 字节定长（ctime/mtime/dev/ino/mode/uid/gid/size）+ 哈希 + flags + 路径；`flags` 低 12 位是路径长度，高 4 位是冲突 stage。
- v4 用"前缀压缩 + 去 padding"实测省 17%（10k 文件 845 KB → 703 KB）。
- 扩展：`TREE`（cache-tree，让 commit 只写变化目录）、`REUC`（冲突原方案）、`UNTR`（untracked cache）、`FSMN`（fsmonitor）、`link`（split index）、`sdir`（sparse index）、`EOIE`/`IEOT`。
- `status` 的判定是短路求值：stat 全同 → 跳过；不同 → 算哈希；racy（mtime ≥ index mtime）→ 强制算哈希。
- split index：主 index 12 KB + `sharedindex.*`，适合 `add` 频繁的大仓库。
- sparse index：目录作为一个条目，实测 index 845 KB → 24 KB，`--sparse` 249 条 vs 全量 10,000 条。
- untracked cache 省的是 `readdir`（`getdents64` 10 → 4），`-uall` 下省不掉 `lstat`，也就没有明显收益。
- `--assume-unchanged` / `--skip-worktree` 会让 `status` 和 `add` 一起说谎，它们不是"忽略文件"。

<!-- source-index:begin -->

## 源码索引

对照版本：[`git/git@v2.55.0`](https://github.com/git/git/tree/v2.55.0)（git 2.55.0）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `read-cache-ll.h` | L12 | [查看](https://github.com/git/git/blob/v2.55.0/read-cache-ll.h#L12) |
| `read-cache-ll.h` | L19-L20 | [查看](https://github.com/git/git/blob/v2.55.0/read-cache-ll.h#L19-L20) |
| `read-cache-ll.h` | L36 | [查看](https://github.com/git/git/blob/v2.55.0/read-cache-ll.h#L36) |
| `read-cache-ll.h` | L71 | [查看](https://github.com/git/git/blob/v2.55.0/read-cache-ll.h#L71) |
| `read-cache.c` | L370 | [查看](https://github.com/git/git/blob/v2.55.0/read-cache.c#L370) |
| `read-cache.c` | L1667 | [查看](https://github.com/git/git/blob/v2.55.0/read-cache.c#L1667) |
| `read-cache.c` | L1701 | [查看](https://github.com/git/git/blob/v2.55.0/read-cache.c#L1701) |
| `read-cache.c` | L1732 | [查看](https://github.com/git/git/blob/v2.55.0/read-cache.c#L1732) |
| `read-cache.c` | L2560 | [查看](https://github.com/git/git/blob/v2.55.0/read-cache.c#L2560) |
| `Documentation/gitformat-index.adoc` | L139 | [查看](https://github.com/git/git/blob/v2.55.0/Documentation/gitformat-index.adoc#L139) |
| `Documentation/gitformat-index.adoc` | L417 | [查看](https://github.com/git/git/blob/v2.55.0/Documentation/gitformat-index.adoc#L417) |
| `split-index.c` | L235 | [查看](https://github.com/git/git/blob/v2.55.0/split-index.c#L235) |
| `split-index.c` | L452 | [查看](https://github.com/git/git/blob/v2.55.0/split-index.c#L452) |
| `sparse-index.c` | L201 | [查看](https://github.com/git/git/blob/v2.55.0/sparse-index.c#L201) |
| `sparse-index.c` | L462 | [查看](https://github.com/git/git/blob/v2.55.0/sparse-index.c#L462) |
| `fsmonitor.c` | L506 | [查看](https://github.com/git/git/blob/v2.55.0/fsmonitor.c#L506) |

<!-- source-index:end -->
