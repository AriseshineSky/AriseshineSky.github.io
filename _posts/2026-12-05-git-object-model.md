---
title: "Git 的工作原理（一）：四个对象、一个引用、一个索引"
date: 2026-12-05 15:00:00 +0800
categories: [tooling, git]
tags: [git, git-internals, object-model, index, packfile, reflog]
description: >-
  把 git 当成一个内容寻址的对象数据库来读：blob / tree / commit / tag 四种对象、41 字节的
  分支文件、决定你 90% 困惑的二进制 index、以及把 240 KiB 压到 8 KiB 的 packfile。每个结论都
  附本机可复现的实验输出（git 2.55.0）。
---

> 《Git 从原理到使用》专栏第 1 篇，导航：[Git 原理与实战](/learning/git/)。
>
> 对照版本：`git 2.55.0`（本机 `git --version`），源码引用钉在 [`git/git@v2.55.0`](https://github.com/git/git/tree/v2.55.0)。
> 文末有[源码索引](#源码索引)。所有命令都在 `/tmp` 下的空仓库里跑过，可以直接复制复现。

## 零、先把 git 从"命令集合"降维成"数据库"

大多数人学 git 的方式是背命令：`add` → `commit` → `push`，出问题就搜"git 怎么撤销"。
这条路能走通，但每次遇到 `rebase` 改历史、`reset` 丢东西、merge 冲突看不懂，就又要重新学一遍。

换个角度：**git 是一个内容寻址的键值数据库，外加一层把人的意图翻译成对象操作的前端。**

- 键是**内容的 SHA-1**（或 SHA-256），值是四种对象；地址由内容算出来，所以同样的内容永远同一个键。
- 所谓"分支""标签""HEAD"只是几个存着哈希的**文本文件**。
- 所谓"暂存区"是一个**二进制文件**，里面是"下次提交要放哪些对象"的清单。
- 你输入的每条命令，最终都归约为：**读写对象** + **移动引用**。

这一篇把这条主线走通。后面七篇再逐个下钻。

## 一、四个对象，一个地址空间

### 1.1 对象 = 类型 + 长度 + 内容，哈希覆盖全部

git 只有四种对象：

| 类型 | 内容 | 用来表示 |
| --- | --- | --- |
| `blob` | 文件字节流（无文件名、无权限） | 一个文件的内容 |
| `tree` | 一组 `(mode, type, oid, name)` | 一个目录 |
| `commit` | 一个 tree + 0..n 个 parent + 作者/提交者 + 消息 | 一次快照 |
| `tag` | 指向某对象的注解 | 附注标签 |

落盘的格式在文档里写得极短：对象前面加一个 `<type> <size>\0` 前缀，然后整个（前缀 + 内容）做哈希，
得到对象 ID。文档原文见 `Documentation/gitformat-loose.adoc:29`：

```text
Each loose object contains a prefix, followed immediately by the data of the
object.  The prefix contains `<type> <size>\0`.
```

代码里就是一行 `snprintf`，见 `object-file.c:90` 的 `format_object_header()`（`snprintf` 那行在 `object-file.c:98`）：

```c
return xsnprintf(str, size, "%s %"PRIuMAX, name, (uintmax_t)objsize) + 1;
```

**为什么哈希要包含 `type` 和 `size`？** 因为它们防止"同一个字节流以不同身份被引用"。没有这层前缀，
一个正好长得像 tree 的文件和真 tree 会撞成同一个 ID。

### 1.2 亲手写一个对象，看它躺在哪

```console
$ git init -q -b main .                 # 空仓库
$ printf 'hello git\n' > hello.txt
$ git hash-object -w hello.txt          # -w = 真的写盘
8d0e41234f24b6da002d962a26c2495ea16a425f
$ find .git/objects -type f
.git/objects/8d/0e41234f24b6da002d962a26c2495ea16a425f
```

路径规则：**哈希前两位当目录名，剩下 38 位当文件名**。所以一个仓库里对象会散在 256 个子目录中。

文件本身是 zlib 压缩的，直接 `xxd` 看到的是压缩流：

```console
$ xxd .git/objects/8d/0e4123...425f | head -2
00000000: 7801 4bca c94f 5230 3460 c848 cdc9 c957  x.K..OR04`.H...W
00000010: 48cf 2ce1 0200 3641 05a3                H.,...6A..
```

`78 01` 是 zlib 头，解压后才是 `blob 10\0hello git\n`。这条"先写压缩文件、再改名"的落盘路径在
`object-file.c:750` 的 `write_loose_object()` 里
（先写 `tmp_obj_XXXXXX`，校验，再 `rename` 成最终名字——这样中途崩溃不会留下半个对象）。

### 1.3 内容寻址的直接推论：改一个文件不会让仓库翻倍

```console
$ printf 'hello git\n' > copy.txt
$ git hash-object copy.txt
8d0e41234f24b6da002d962a26c2495ea16a425f      # 和 hello.txt 完全同一个对象
```

同一个内容 → 同一个 ID → 只存一份。这条推论往上叠，就解释了 git 为什么"每次提交全仓库快照"却
不爆炸：**tree 只记录变化的那一层，未变的子树继续指向旧对象**。100 个文件改 1 个，新 commit 只多
1 个 blob、1 个新 tree（该目录）、1 个新根 tree、1 个 commit。

### 1.4 SHA-1 还是 SHA-256

对象 ID 的长度不是写死的。`hash.h` 里两套常量并存：
`hash.h:192` `GIT_SHA1_RAWSZ 20`、
`hash.h:201` `GIT_SHA256_RAWSZ 32`。

```console
$ git init -q --object-format=sha256 -b main .
$ printf 'hello git\n' > hello.txt && git add hello.txt && git commit -qm first
$ git rev-parse HEAD | tr -d '\n' | wc -c
64                                              # sha1 仓库是 40
$ find .git/objects -type f | awk -F/ '{print length($NF)}' | sort -u
62                                              # 64 - 2（目录名两位）
```

同样的 `hello git\n`，SHA-1 是 `8d0e4123…`，SHA-256 是 `0cee7efe…`。**哈希算法是仓库级配置**
（`.git/config` 里的 `extensions.objectformat = sha256`），同一个内容在两种仓库里不是同一个 ID。

## 二、commit 到底是什么：一个两百字节的纯文本

### 2.1 不碰 `git commit`，手工造一个提交

这是全篇最值得亲手做一遍的实验。沿用上面那个 blob：

```console
$ printf '100644 blob 8d0e41234f24b6da002d962a26c2495ea16a425f\thello.txt\n' | git mktree
07ed5a7aebb914e3a02edf6d622b82d364037e3c        # ← tree

$ git commit-tree 07ed5a7a -m "first commit without git commit"
42a87bcb80ff3d21e4e6af649d7395c0545a7fce        # ← commit

$ git update-ref refs/heads/main 42a87bcb
$ git log --oneline
42a87bc first commit without git commit
```

三行命令造出了一个"正常"的提交，`git log`、`git cat-file`、`git push` 全都认。也就是说
**`git commit` 并没有任何魔法**，它只是在做同样三件事：写 tree、写 commit、移动引用——外加读 index、
跑 hook、写 reflog。

### 2.2 拆开来看

```console
$ git cat-file -p HEAD
tree 07ed5a7aebb914e3a02edf6d622b82d364037e3c
author Sky <sky@example.com> 1577836800 +0000
committer Sky <sky@example.com> 1577836800 +0000

first commit without git commit
```

就这些字段。第二次提交会多一行 `parent`：

```console
$ git cat-file -p HEAD
tree 8f6e002c85bbf5fb80d8e3f5d96d39a91ebbc0a1
parent 42a87bcb80ff3d21e4e6af649d7395c0545a7fce
author Sky <sky@example.com> 1577836800 +0000
committer Sky <sky@example.com> 1577836800 +0000

second commit
```

三条从字段直接读出来的事实：

1. **`parent` 可以有多个**。一个 commit 有两个 parent 就是 merge——"合并"在数据层没有任何特殊对象，
   只是多了一行。反过来，任意两个 commit 之间没有顺序关系，`git log` 的排序是算法算出来的。
2. **时间戳是 `秒 + 时区`**，参与哈希计算。所以同一份代码、同样的消息，换一个时间提交就是另一个
   ID——这就是 `rebase`、`cherry-pick` 会"改历史"的物理原因（新 commit 的 parent 和时间都变了）。
3. **commit 里没有"改了什么"**。改动是 `diff old_tree new_tree` 现算出来的，仓库里不存在 "patch"
   这种对象。

解析这段文本的代码在 `commit.c:516`
的 `parse_commit_buffer()`：它按行扫描 `tree ` / `parent ` 前缀（`tree_entry_len = hexsz + 5`、
`parent_entry_len = hexsz + 7`），剩下的塞进 commit 对象。tree 更简单，
`tree.c:175` 的 `parse_tree_buffer()` 只记录了
buffer 指针，条目是惰性解析的。

## 三、引用：分支只是一个 41 字节的文件

```console
$ cat .git/HEAD
ref: refs/heads/main

$ wc -c .git/refs/heads/main
41 .git/refs/heads/main

$ xxd .git/refs/heads/main
00000000: 3432 6138 3762 6362 3830 6666 3364 3231  42a87bcb80ff3d21
00000010: 6534 6536 6166 3634 3964 3733 3935 6330  e4e6af649d7395c0
00000020: 3534 3561 3766 6365 0a                   545a7fce.
```

40 个十六进制字符 + 一个换行 = 41 字节。**"创建一个分支"就是写一个 41 字节的文件**，
"删除分支"就是 `unlink`。没有目录、没有索引、没有元数据（除了 reflog）。

`HEAD` 是"符号引用"（symref）：内容是 `ref: refs/heads/main`，意思是"我指向另一个引用"。
这解释了 `git checkout <sha>` 之后的 detached HEAD——HEAD 里不再是 `ref: ...`，而是直接一个哈希。
解析逻辑在 `refs/files-backend.c:596`
的 `files_read_raw_ref()`：读到 `ref: ` 前缀就返回 `REF_ISSYMREF`，具体拆解在
`:616` 的 `parse_loose_ref_contents()`。

### 3.1 更新引用：锁文件 + rename，而不是原地写

`git commit` 移动 `refs/heads/main` 时不是 `write()` 一把梭，而是写 `refs/heads/main.lock` 再
`rename`——`refs/files-backend.c:2005`
的 `write_ref_to_lockfile()`。同一个机制顺手解决了两件事：并发安全（拿不到 `.lock` 就失败）和
原子性（rename 是原子的，读者永远看到完整的 41 字节）。

### 3.2 引用也会被打包

引用多了之后每个分支一个文件太浪费，`git pack-refs` 会合成 `.git/packed-refs`：

```console
$ git pack-refs --all
$ cat .git/packed-refs
# pack-refs with: peeled fully-peeled sorted
ef7623f8e8d7aa92c52bf81be9189338c0f0252a refs/heads/main

$ ls -A .git/refs/heads/
                                        # 空！分支文件已经不存在了
```

这就是为什么"看 `.git/refs/heads` 里有什么"这种事不能当 API 用：真源是 `packed-refs` + 目录里的
松散引用，两者合并才是全部引用，请用 `git for-each-ref`。

### 3.3 reflog：reset 之后还能救回来的原因

```console
$ git reflog --format='%gd %h %gs'
HEAD@{0} 843dfa4 reset: moving to HEAD~1
HEAD@{1} ef7623f commit: B: 会被 reset 掉
HEAD@{2} 843dfa4 commit (initial): A: keep

$ git reset --hard HEAD@{1}          # 把"被 reset 掉的提交"捡回来
$ git log --oneline
ef7623f B: 会被 reset 掉
843dfa4 A: keep
```

reflog 是 `refs/heads/main` 的"移动日志"，`append` 到 `.git/logs/HEAD` 和 `.git/logs/refs/heads/main`。
写入点见 `refs/files-backend.c:1933`
的 `log_ref_write_fd()`。**它不受 `gc` 影响**（默认 90 天过期），这也是"误删分支还能救"的唯一依据。

注意它是**本地的**：`push` 不会带上 reflog，所以 `reset --hard` 之后在另一台机器上就真没了。

## 四、index：决定你 90% 困惑的一个二进制文件

`.git/index` 是 git 里最容易被忽略、又最影响日常体验的东西。它做三件事：

1. 记录"下次提交要包含什么"（路径 + blob ID + mode）；
2. 缓存工作区文件的 **stat 信息**（ctime/mtime/dev/ino/uid/gid/size），用来快速判断"文件有没有变"；
3. 记录冲突的 stage 编号（base/ours/theirs）。

### 4.1 直接看它的内容

```console
$ git ls-files --stage
100644 8d0e41234f24b6da002d962a26c2495ea16a425f 0	hello.txt

$ git ls-files --debug
hello.txt
  ctime: 1796508084:383965268
  mtime: 1796508084:383965268
  dev: 45	ino: 23938
  uid: 1000	gid: 1001
  size: 10	flags: 0
```

那堆 `ctime/mtime/dev/ino` 就是 stat 缓存。文件头是魔数 `DIRC`（"dircache"）：

```console
$ xxd .git/index | head -2
00000000: 4449 5243 0000 0002 0000 0001 6b14 89b4  DIRC........k...
00000010: 16e2 d854 6b14 89b4 16e2 d854 0000 002d  ...Tk......T...-
```

`44 49 52 43` = `DIRC`，接下来是版本号（2）、条目数（1），然后是第一个条目的 10 个 stat 字段。
结构体定义在 `read-cache.c:1667`：

```c
struct ondisk_cache_entry {
	struct cache_time ctime;
	struct cache_time mtime;
	uint32_t dev;
	uint32_t ino;
	uint32_t mode;
	uint32_t uid;
	uint32_t gid;
	uint32_t size;
	/* 后面跟着 hash、flags、name */
```

魔数来自 `read-cache-ll.h:12` 的
`#define CACHE_SIGNATURE 0x44495243 /* "DIRC" */`，校验在
`read-cache.c:1701` 的 `verify_hdr()`（连
末尾的哈希一起校验，所以手改 index 会报 `index file corrupt`）。

### 4.2 三个区域，两条 diff

git 的"三棵树"是：`HEAD`（上次提交）、`index`（暂存区）、工作区。日常两条 diff 正好是相邻两层的比较：

```console
# 改了文件但没 add
$ git diff                 # index ↔ 工作区（有输出）
$ git diff --cached        # HEAD ↔ index（空）

# add 之后
$ git diff                 # 空
$ git diff --cached        # HEAD ↔ index（有输出）
```

所以"暂存区"不是抽象概念：`git add` 把 blob 写进对象库、把条目写进 `.git/index`；
`git commit` 只读 index，**从不读工作区**。`git add -p`、`git commit -- paths` 之所以能"只提交一部分"，
就是因为它们操作的是 index 这条独立时间线。

### 4.3 stat 缓存带来的两个反直觉现象

**现象一：只改 mtime 不算修改。**

```console
$ touch hello.txt
$ git status --short
                                        # 空
```

git 发现 stat 变了 → 重新算哈希 → 发现内容一样 → 判定未修改（并且顺手更新 index 里的 stat）。

**现象二：`--assume-unchanged` 会让 `git status` 撒谎。**

```console
$ git update-index --assume-unchanged hello.txt
$ printf 'TOTALLY DIFFERENT\n' > hello.txt
$ git status --short
                                        # 还是空！git 直接跳过这个文件
$ git add hello.txt                     # add 也不管它
$ git status --short
                                        # 依然空 → 这次改动会彻底漏掉
$ git update-index --no-assume-unchanged hello.txt
$ git status --short
 M hello.txt
```

`--assume-unchanged` 的语义是"我保证这个文件不变，你别查了"，是给**性能**用的（大仓库里跳过编译产物），
不是"忽略修改"。真正想忽略应该用 `.gitignore`（未跟踪）或 `--skip-worktree`（稀疏检出），
而且 `--skip-worktree` 同样会让 `status` 与你看到的内容不一致。

## 五、packfile：为什么 `git clone` 比你想的小

### 5.1 实验：240 KiB 压到 8 KiB

```console
# 20 个提交，每次把一个不断变长的文件提交一遍
$ for i in $(seq 1 20); do
    seq 1 $((i*50)) | sed 's/^/line /' > big.txt
    git add big.txt && git commit -qm "commit $i"
  done

$ git count-objects -v | head -3
count: 60            # 60 个松散对象
size: 240            # 240 KiB

$ git repack -adq && git count-objects -v | head -3
count: 0
size: 0
in-pack: 60
size-pack: 8         # 8 KiB，30 倍
```

`git gc` / `git repack` 把这些松散对象收进两个文件：`.git/objects/pack/pack-<hash>.pack`（数据）+
`.idx`（索引）。原理是两层：**每个对象单独 zlib**（松散对象已经这么做）+ **相似对象之间做 delta**。

### 5.2 delta 是怎么表示的

`git verify-pack -v` 能把 pack 的账本摊开：

```console
$ git verify-pack -v .git/objects/pack/*.idx
f444c6cd2f1831b4d8de66598c24ac6aa91d8178 commit 200 148 12
190d0ca51773c232f33c4c73b490723b231219cc blob   7 18 4970 1 ff32bca9041a6efd642eb077f25ac0e5f1ca32c7
```

最后两列是 `1`（delta 深度）和 `ff32bca9…`（base 对象的 ID）。也就是说这个 blob **在 pack 里只占 18 字节**，
它的完整内容要靠"base + 差异指令"还原。20 个版本的文件，19 个都是深度 1 的 delta——只有第 1 个是完整内容。

两条关键代码：pack 里对象头是变长的（类型 + 压缩后长度），见
`packfile.c:1225` 的 `unpack_object_header()`；
`OFS_DELTA` 的 base 偏移也是变长编码（每字节 7 位，最高位续位），见 `packfile.c:1288`：

```c
if (type == OBJ_OFS_DELTA) {
	unsigned used = 0;
	unsigned char c = base_info[used++];
	base_offset = c & 127;
	while (c & 128) {
		base_offset += 1;
		if (!base_offset || MSB(base_offset, 7))
			return 0;  /* overflow */
		c = base_info[used++];
```

delta 链的还原是一个循环（`packfile.c:1378`）：

```c
while (type == OBJ_OFS_DELTA || type == OBJ_REF_DELTA) {
	...
	base_offset = get_delta_base(p, w_curs, &curpos, type, obj_offset);
```

所以"读一个 blob"最坏情况要沿着链回溯 N 次再依次套用差异——这就是为什么
`core.deltaBaseCacheLimit`、`pack.depth`、`pack.window` 这些参数存在：**压缩率和读取成本是同一个旋钮的两端**。

### 5.3 另外两个"为了快"的文件

```console
$ git commit-graph write --reachable
$ ls -l .git/objects/info/
-r--r--r-- 1 root root 2312 Dec  5 16:02 commit-graph
```

`commit-graph` 预先把每个 commit 的 parent、tree、commit 时间算好，让 `git log --graph` 不用逐个解压
commit 对象；`git log`、`git merge-base` 在大仓库上的提速主要来自它。pack 旁边那个 `.rev` 文件是
**反向索引**（对象 ID → pack 内偏移），用于加速"按 ID 找对象"。

## 六、把日常命令翻译成对象操作

看懂上面四节之后，命令表就不用背了：

| 命令 | 实际做了什么 |
| --- | --- |
| `git add <f>` | 写 blob 对象 + 更新 `.git/index` 里该路径的条目（含 stat） |
| `git commit` | 由 index 写 tree（变化的目录逐层写）+ 写 commit + 移动 `refs/heads/<branch>` + 追加 reflog |
| `git branch <b>` | 写 `refs/heads/<b>`，内容 = 当前 commit 的 40 个字符 |
| `git switch <b>` / `checkout` | 改 `HEAD`（或写成游离哈希）+ 用目标 tree 覆盖 index 与工作区 |
| `git reset --hard <c>` | 移动当前分支引用 + 用该 tree 覆盖 index 与工作区（**丢弃**未提交内容） |
| `git reset --soft <c>` | 只移动引用，index 与工作区不动 |
| `git reset`（mixed） | 移动引用 + 用该 tree 覆盖 index，工作区不动 |
| `git rebase` | 把每个 commit 在新 base 上**重放**，生成新 commit（新 ID），最后移动分支 |
| `git cherry-pick` | 单个 commit 的重放，等价于一次三路合并 + 新 commit |
| `git merge` | 找 merge-base → 三路合并 → 写一个**双 parent** 的 commit |
| `git gc` / `repack` | 松散对象 → pack + delta，写 commit-graph，清不可达对象 |
| `git fetch` / `push` | 交换对象（"你有我没有"的协商）+ 更新 `refs/remotes/*`，本地分支不会被 `fetch` 改动 |
| `git reflog` | 读 `.git/logs/`，不是读对象库 |

## 七、五个"以为懂了其实没懂"的点

1. **分支不是目录结构，也不是快照**，它就是 41 字节。所以"分支"便宜到可以为每个 issue 建一个。
2. **`git commit` 只读 index**。工作区里没 `add` 的东西不会进提交——这条能解释"我明明改了怎么没提交上"，
   也是 `git add -p` 的立足点。
3. **`rebase`/`amend`/`cherry-pick` 都会产生新 commit**（parent 和时间变了），所以对已推送的历史动手 =
   别人的历史分叉。改写历史前先问："除了我，还有谁基于这些 commit 工作？"
4. **`reset --hard` 丢的是两样东西**：引用能被 reflog 救回来，**未跟踪/未暂存的文件救不回来**
   （它们从来没进过对象库）。真正想稳，先 `git stash -u` 或建个临时分支。
5. **`--assume-unchanged` / `--skip-worktree` 会让 `git status` 说谎**，而且 `git add` 也跟着瞎。
   它们的用途是性能与稀疏检出，不是"忽略文件"。

## 八、复现

```bash
# 全部实验都在空仓库里，五分钟能跑完
git --version                     # 2.55.0
mkdir lab && cd lab && git init -q -b main .
printf 'hello git\n' > hello.txt && git hash-object -w hello.txt
# 之后按正文顺序：mktree → commit-tree → update-ref → cat-file → ls-files --debug → repack
```

## 结论速记

- git = 内容寻址的对象库 + 引用（文本指针）+ index（二进制清单）+ 一层命令前端。
- 对象只有四种；ID 覆盖 `<type> <size>\0` + 内容，所以同内容同 ID，改名/改权限不产生新 blob。
- commit 是两百字节文本：`tree` / `parent`（可多个）/ 作者 / 提交者 / 消息。**时间参与哈希**。
- 分支 = 41 字节文件；`pack-refs` 之后连文件都没有。更新引用是"锁文件 + rename"。
- `HEAD` 是 symref；detached HEAD 就是 HEAD 里直接写哈希。
- index 存三样东西：待提交清单、stat 缓存、冲突 stage。`git diff` 比 index↔工作区，
  `git diff --cached` 比 HEAD↔index。
- stat 缓存 → 改 mtime 不算修改；`--assume-unchanged` 会让 status/add 一起瞎。
- packfile = 逐对象 zlib + delta 链；实测 60 个对象 240 KiB → 8 KiB（30×）。delta 深度决定读取要回溯几次。
- reflog 存在 `.git/logs/`，是本地的、gc 不会立刻清的，所以误删提交能救；未跟踪文件救不回来。
- 每条命令都能翻译成"读写对象 + 移动引用"，翻译不了的那部分才是真正的"git 魔法"（大多是合并策略）。

<!-- source-index:begin -->

## 源码索引

对照版本：[`git/git@v2.55.0`](https://github.com/git/git/tree/v2.55.0)（git 2.55.0）。正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。

| 文件 | 位置 | 源码 |
| --- | --- | --- |
| `Documentation/gitformat-loose.adoc` | L29 | [查看](https://github.com/git/git/blob/v2.55.0/Documentation/gitformat-loose.adoc#L29) |
| `object-file.c` | L90 | [查看](https://github.com/git/git/blob/v2.55.0/object-file.c#L90) |
| `object-file.c` | L98 | [查看](https://github.com/git/git/blob/v2.55.0/object-file.c#L98) |
| `object-file.c` | L750 | [查看](https://github.com/git/git/blob/v2.55.0/object-file.c#L750) |
| `hash.h` | L192 | [查看](https://github.com/git/git/blob/v2.55.0/hash.h#L192) |
| `hash.h` | L201 | [查看](https://github.com/git/git/blob/v2.55.0/hash.h#L201) |
| `commit.c` | L516 | [查看](https://github.com/git/git/blob/v2.55.0/commit.c#L516) |
| `tree.c` | L175 | [查看](https://github.com/git/git/blob/v2.55.0/tree.c#L175) |
| `refs/files-backend.c` | L596 | [查看](https://github.com/git/git/blob/v2.55.0/refs/files-backend.c#L596) |
| `refs/files-backend.c` | L1933 | [查看](https://github.com/git/git/blob/v2.55.0/refs/files-backend.c#L1933) |
| `refs/files-backend.c` | L2005 | [查看](https://github.com/git/git/blob/v2.55.0/refs/files-backend.c#L2005) |
| `read-cache.c` | L1667 | [查看](https://github.com/git/git/blob/v2.55.0/read-cache.c#L1667) |
| `read-cache.c` | L1701 | [查看](https://github.com/git/git/blob/v2.55.0/read-cache.c#L1701) |
| `read-cache-ll.h` | L12 | [查看](https://github.com/git/git/blob/v2.55.0/read-cache-ll.h#L12) |
| `packfile.c` | L1225 | [查看](https://github.com/git/git/blob/v2.55.0/packfile.c#L1225) |
| `packfile.c` | L1288 | [查看](https://github.com/git/git/blob/v2.55.0/packfile.c#L1288) |
| `packfile.c` | L1378 | [查看](https://github.com/git/git/blob/v2.55.0/packfile.c#L1378) |

<!-- source-index:end -->
