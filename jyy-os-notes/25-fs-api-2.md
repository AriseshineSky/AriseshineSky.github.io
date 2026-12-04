# 25 · 文件系统 API (2)

**一句话：** 把文件系统当成数据结构来设计 API，就能得到监控、快照、覆盖和完全自定义的文件系统。

> 视频：[25 - 文件系统 API (2)](https://www.bilibili.com/video/BV12gVs6SExQ/)
> 讲义：[lect25.md](https://jyywiki.cn/OS/2026/lect25.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 24 讲的 API 是“简单的一小步操作”：`mount`、`mkdir`、`unlinkat`、`link`、`setxattr`；本讲问的是更高层的问题——文件系统作为抽象数据类型还能支持什么操作。
- 轮询 `stat` 的时间戳能实现“文件变了通知我”，但目录里有几百万个文件时不可行；`inotify` 把这件事变成 `inotify_add_watch` 加事件流，`watchdog` 只是它的封装。
- 任何“监控”的本质都是从内核执行中提取信息；插入一个可编程 probe 就得到 eBPF：RISC-like 虚拟机、11 个寄存器、严格验证器保证有界执行。
- Git 是一个持久化数据结构：blob/tree/commit 三类对象加 refs，`git checkout -b` 只是新建一个指针文件，`rebase` 是重放 cherry-pick；`git worktree` 把“多线程”需求做成一目录一 HEAD。
- OverlayFS 用 upper/lower 拼出虚拟目录，删除靠 upper 里的 whiteout；FUSE 让你在用户态实现 `struct fuse_operations`，从此文件系统可以承载任意语义。

## 1. 监控：从轮询到事件

最原始的做法是取一份“最后修改时间”列表再比对：

```bash
diff <(stat -c '%n %y' **) <(sleep 2; date > a.txt; stat -c '%n %y' **)
```

问题是规模：目录里有几百万个文件时，每秒遍历一遍完全不现实。而“数据结构本来就支持 O(d) 的各类修改操作（包括 notify）”，文件系统的 API 没有暴露它而已。

`inotify` 暴露了：

### 关键代码 / 命令

```c
int inotify_init(void);                                    // 返回 fd
int inotify_add_watch(int fd, const char *pathname, uint32_t mask);
```

拿到 fd 之后 `read` 出来的是一串 `struct inotify_event`（含 watch 描述符、mask 和 name）。Python 的 watchdog 封装了它，其中 `Observer` 用 inotify，`PollingObserver` 退回轮询：

```python
observer = Observer()          # 换成 PollingObserver() 就是轮询实现
observer.schedule(event_handler, ".", recursive=True)
observer.start()
```

两者的差别正好可以用 `strace` 观察：一个阻塞在 `read` 上等事件，一个反复 `getdents`/`stat`。这也是讲义反复用的方法——不懂某个 API 的行为，就 `strace` 它。

更一般地，“任何监控”都是从**操作系统内核执行**中提取信息：`strace`、`ltrace`、`inotify` 都是某种特化。理想情况是插入一个可编程的 probe，那就是 eBPF（Extended Berkeley Packet Filter）：

- 一个轻量级 in-kernel “只读”虚拟机，RISC-like，`r0`–`r10` 共 11 个寄存器。
- 在 probe 入口执行，`r1` 指向 context 结构体。
- 通过 `BPF_CALL <helper>` 调用 `bpf_get_current_pid_tgid()`、`bpf_map_lookup_elem()` 等，side effect 严格可控。
- 有严格的验证器，只允许有界执行（bounded execution）——当然验证器本身也有过 bug。

讲义的反思很关键：把需求写成“一个 `diff <() <()` 的等价高效实现”，所有的模型都知道要用 inotify 或 eBPF，你不需要预先记住机制名。这就是**机制与策略的彻底分离**，也是“Specification is all you need”的意思——把系统描述清楚，实现可以由 AI 现场合成（just-in-time systems）。

## 2. 快照：文件系统上的持久化数据结构

前面反复出现的公式在这里兑现：random read + append-only write = 持久化数据结构。Git 就是最熟悉的例子——“我就是一个持久化数据结构”。

好处是历史全在：`git reflog` 包含所有历史 trees、commits，除了已经被 `git reset --hard` 清掉的工作区内容，只要不 `git gc` 都能恢复。三类对象直接存在 `.git/objects/` 下，且都是压缩存储：

```text
blob:   blob [length]\0[content]
tree:   [mode] [filename]\0[hash]\n...
commit: tree [hash]\nparent [hash]...
```

数据结构操作全是改指针：

| 操作 | 实际动作 |
| --- | --- |
| `git checkout -b new` | 新建 `refs/heads/new` 文件，内容是一个 commit hash |
| `git commit` | 创建 tree/commit object，更新 `refs/heads/[branch]` |
| `git stash` | `refs/stash` 下一个 detached commit，两个 parent：HEAD 和上一个 stash |
| `git checkout` | 改 HEAD（`HEAD` 只是文本 `ref: refs/heads/main`，可以 detach） |

因为 HEAD 就是文本文件，可以“依葫芦画瓢”造一个 TAIL 指向某个 commit，然后 `git diff HEAD TAIL`。分支分叉也一样朴素：共同祖先 CA 之后本地是 CA→A→B，远端是 CA→C→D。

- **Merge**：增加一个 E 节点，合并 B 和 D。
- **Rebase**：CA→C→D→A'→B'，本质是重放 `git diff CA A | git apply`。
- **Fast-forward**：本地没有 A/B 时直接 CA→C→D。

```bash
git reset --hard D
git cherry-pick A     # 等价于 git diff CA A | git apply
git cherry-pick B     # 等价于 git diff A  B | git apply
```

讲义对 rebase 的评价是“很危险”：自动 cherry-pick 一旦冲突基本就得放弃、退回 merge；即便成功，也可能埋下逻辑冲突的炸弹，必须回头 review。

**历史总在重演。** Git 是为单线程设计的：一个工作区、一个 HEAD、线性的 commit/stash/branch。但人有并发需求——紧急切到优先级更高的分支修 bug，于是 `git stash` 地狱。Git 2.5 的 worktree 用持久化数据结构解决它，因为快照本来就是不可变的：

```bash
git worktree add ../experiment    # 在另一个目录切换到 experiment 分支
cat ../experiment/.git            # 又是一个“指针”
```

讲义指出这在 Agent Swarm（test-time scaling）时代是刚需：sub-agent 在干净的 branch 上提交，主 agent 负责 merge。

文件系统级的快照同理：btrfs 用写时复制实现，一个 `ioctl(fd, BTRFS_IOC_SNAP_CREATE, ...)` 就建出快照。

## 3. 覆盖：把目录“拼”出来

一个有趣的想法：你看到的目录可以是拼凑出来的。把 `upper/` 和 `lower/` 叠在一起形成虚拟目录，写入全部落到 `upper/`，重名时优先看到 `upper/` 的版本。

两个 killer application：一是光盘打包（16 台刻录机共用同一个 lower，只有 `verify-key.exe` 不同）；二是试升级（怕 `sudo apt dist-upgrade` 就把系统跑在 overlayroot 上，满意了 rsync 提交）。

```bash
mount -t overlay overlay \
  -o lowerdir=L1:L2:...,upperdir=U,workdir=W \
  path_to_merged
```

几个容易忽略的行为：

- `workdir` 是文件系统内部使用的临时空间，用来实现原子性（例如 copy-up 时的 rename）。
- 只允许一个 upper，但可以有多个 lower，`L1:L2` 的顺序决定优先级。
- 在 merged 里删除 lower 的文件，会在 upper 里创建一个 **whiteout** 文件——否则下层文件会“复活”。

于是“网吧管理”和“系统一键还原”都成立了：考试机的 `/home` 是个 overlay，重启即恢复。Docker 的多层镜像也是同一机制：

```dockerfile
FROM ubuntu:22.04
RUN apt-get update
RUN apt-get install -y nginx
```

每一次 `RUN` 创建一个 layer：从文件系统角度，`RUN` 工作在 upper 上，这个 upper 又“增加”到下一次 `RUN` 的 lower stack 顶部。所以想加一个包，正确做法是**增加一个 `RUN`**，而不是回头修改已有的 `RUN` 参数（那会让后面所有层的缓存失效）。

## 4. 终极的虚拟化：FUSE

既然文件系统就是数据结构，“凭什么不能直接写一个 `fs.c` 实现文件系统？”答案是 FUSE（Filesystem in User Space）：内核把 `lookup`、`read`、`write` 等请求转发给用户态驱动，你只要实现 `struct fuse_operations` 即可——里面甚至有 `setxattr`。

从此文件系统不再是 CRUD，可以实现任意语义：

- `/proc` 里真正“隐藏”的目录：`getdents64` 看不到，但可以 `cd` 进去。
- `sshfs`：远程目录变成本地目录。
- `aitfs`：远程 git 仓库变成本地目录。
- `dbfs`：数据库作为存储，可以在一层不一致的文件系统之上实现强一致。
- `ffs`：把任意“数据库”（JSON 等）变成文件系统，一瞬间 UNIX 世界的所有命令行工具都能用。
- `ggfs`：Galgame 做成文件系统，是“everything is a file”的终极实现。

## 自测

1. 什么时候该用 `inotify`，什么时候轮询反而更合适？
   <details><summary>答案</summary>

   需要低延迟、低开销地响应大量文件变化时用 `inotify`（例如 dev server 热重载）。轮询适合：文件在别的机器上（网络文件系统的 inotify 通常不可靠）、只需要粗粒度检查、或目标文件很少。轮询的代价是 O(文件数) 的系统调用，inotify 的代价是 watch 数量和事件队列溢出（`IN_Q_OVERFLOW`）后必须自己重扫。

   </details>

2. `git checkout -b`、`git commit`、`git stash` 分别改了 `.git` 下的什么？
   <details><summary>答案</summary>

   `checkout -b` 新建 `refs/heads/<name>` 文件，写入当前 commit hash，并改 HEAD 指向它（HEAD 内容是 `ref: refs/heads/<name>`）。`commit` 新建 tree 与 commit 对象（压缩存放在 `.git/objects/`），再把分支 ref 更新到新 commit。`stash` 创建一个 detached commit 并让 `refs/stash` 指向它，这个 commit 有两个 parent：原 HEAD 和上一个 stash。

   </details>

3. rebase 和 merge 在数据结构上差在哪？为什么 rebase 更危险？
   <details><summary>答案</summary>

   merge 新增一个节点 E，保留原始的两个分支历史，是真正的“合并”。rebase 不改动已有对象，而是以 D 为基点把 A、B 的 diff 依次重新 apply，生成新的 A'、B' 并移动分支指针，历史变成一条直线。危险在于每次 apply 都可能冲突，冲突后要逐个解决；即使成功，语义冲突也可能被“成功应用”掩盖，所以必须重新 review。

   </details>

4. OverlayFS 里为什么要 whiteout？为什么只能有一个 upper？
   <details><summary>答案</summary>

   因为 merged 视图是 upper 覆盖 lower 的叠加，删除 lower 里的文件时如果什么都不做，下层文件依然存在并会显示出来。于是在 upper 里放一个 whiteout（字符设备 0/0 的占位）表示“这里被删了”。只能有一个 upper 是因为所有写操作都必须落到唯一可写层，多个 upper 会带来同名文件的合并与写入顺序问题；lower 可以是多层，因为它们只读。

   </details>

5. 讲义说“不用知道 inotify 和 eBPF”，那还需要学这些机制吗？
   <details><summary>答案</summary>

   需要知道“机制存在且可实现”，这样才能把需求描述准确（“等价于 `diff <() <()` 的高效实现”）；具体的 API 名和用法可以交给 AI 现场查。讲义的立场是 Specification is all you need：把要什么说清楚，实现可以合成。但判断“这个需求是否可实现、代价多大”仍然依赖对机制的了解。

   </details>

## 与实验 / 前后讲的关系

- 24 讲和本讲的分工：24 讲是**文件系统 API (1)**，处理命名空间与元数据，每个操作都是“简单的一小步”（`mkdirat`、`unlinkat`、`link`、`setxattr`），核心问题是“路径怎么找到文件”；本讲是 **API (2)**，把文件系统看作数据结构，设计出来的是事件（inotify）、历史（快照）、组合（overlay）、自定义语义（FUSE）这类更高层的操作，核心问题是“还能支持什么”。
- 与 lab：本讲对应 M9。做 M9 时真正要回答的不是“怎么实现一个 `read`”，而是“文件系统这个数据结构还能提供哪些操作”，本讲给出的是四类现成答案：监控、快照、覆盖、用户态自定义。
- 26 讲回到实现：inode、目录项、崩溃一致性，以及为什么“改一个字节”要付出整块写的代价；27 讲数据库则是“append-only + 索引”的另一个应用。
- 讲义没有给本讲的阅读材料；inotify 与 eBPF 的细节可查 `inotify(7)`、`inotify_init(2)` 与内核文档 `Documentation/bpf/`。