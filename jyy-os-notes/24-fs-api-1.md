# 24 · 文件系统 API (1)

**一句话：** 在块设备之上盖一棵目录树，用路径代替 id，把文件当作可以随意读写的字节序列。

> 视频：[24 - 文件系统 API (1)](https://www.bilibili.com/video/BV1hAGr6vEi9/)
> 讲义：[lect24.md](https://jyywiki.cn/OS/2026/lect24.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 块设备只给你 `read_block`/`write_block`，让进程直接 `open("/dev/mmcblk0p1", O_RDWR)` 加 `lseek` 就会全乱套，所以需要一层抽象：文件系统。
- 文件是“支持 `read`、`write`、`lseek`、`ftruncate` 的字节序列”，是磁盘上的虚拟内存；管理众多文件的答案是**目录树**，靠信息的局部性做层次索引。
- 每个设备、每个分区都是一棵独立的目录树，`mount` 把块设备上的树“放到”某个目录上；没有块设备时用 loop 设备把一个文件伪装成块设备。
- 硬链接让一个文件被多个目录项引用，`ls -i` 能看到同一个 inode 号，`unlink` 只是 refcount--；软链接是一个存放路径字符串的文件，可以跨文件系统、可以链接目录。
- 文件的“personality”在元数据里：`ls -l` 的 mode/owner/size/mtime，扩展属性 xattr 是任意 key-value，ACL 提供比 user/group/other 更细的权限控制。

## 1. 从块设备到文件

23 讲留下的接口只有两个：`read_block(id)` 和 `write_block(id, data)`，“剩下的复杂性就不用你操心了”——设备上专门有一台计算机（FTL 等）处理这些请求。

那为什么不干脆让进程直接操作块设备？`open("/dev/mmcblk0p1", O_RDWR)` 再 `lseek` 到某个偏移确实能读写整个分区，但“那不就全乱套了吗”：没有任何机制阻止两个进程往同一块写，也没有东西记录“哪些块属于哪个文件”。

正确的做法是沿用整门课的主线——抽象数据类型（Abstract Data Type）。物理内存是 random access 的 `char[]`，在上面依次叠出虚拟内存和 `mmap`、`malloc`/`free`、`list`/`set`/`map`。既然能在 RAM 上实现数据结构，没道理不能在磁盘上实现，“无非就是 block v.s. word 访问的区别”。

磁盘对应的“虚拟磁盘”就是字节序列（`vector<char>`），也就是**文件**（file）：文字、符号固定于纸张等载体上的信息记录。`hello.c`、`a.out` 都是“支持 `read`、`write`、`lseek`、`ftruncate` 的字节序列”。这些是标准 POSIX 语义：`open` 返回文件描述符（进程内最小的未用整数），`read`/`write` 从当前偏移读写并推进偏移，`lseek` 只改偏移不产生 I/O，`ftruncate` 改长度。

新问题是怎么**管理**系统中众多文件。讲义的态度很直接：对人类来说 pid 已经是个很糟糕的抽象了，如果再来一个 fid 就全乱套。所以文件名而不是文件 id 才是给人用的接口。

## 2. 目录树：一次图书馆式的妥协

管理文件的办法是“建一个图书馆”，背后的原理是**信息的局部性**：系统中的文件组织成层次索引结构，找东西时只需要沿着一条路径下钻。

```text
.
└── 学习资料
    ├── .
    ├── ..
    ├── .学习资料(隐藏)
    ├── ……
    └── 操作系统
```

隐藏 `.` 开头的文件**不是操作系统的行为**，只是 `ls` 为了偷懒不显示。busybox 的 `ls.c` 里就是几行条件：

```c
while ((entry = readdir(dir)) != NULL) {
  if (entry->d_name[0] == '.') {
    if (!(option_mask32 & (OPT_a | OPT_A))) continue;
    if (!(option_mask32 & OPT_a) &&
        (!entry->d_name[1] ||
         (entry->d_name[1] == '.' && !entry->d_name[2]))) continue;
  }
  // ...
}
```

系统中不止一个存储设备，而**每个设备、每个分区都是一棵目录树**：`/dev/nvme0n1p1`（Namespace 1, Partition 1）、优盘、网络（WebDAV）。操作系统的第一件事是管理这些“文件系统”对象。

Windows 的做法不同：所有对象的根是 `\`，例如 `\Device\HarddiskVolume1`、`\Driver\Ntfs`；`\\` 是 UNC（Universal Naming Convention）网络路径，`\\server\share` 实际映射到 `\Device\LanmanRedirector\server\share`。这个 `\` 不能 `cd`，但可以用 API 访问：

```c
HANDLE hDevice = CreateFile("\\\\.\\PhysicalDrive0",
    GENERIC_READ | GENERIC_WRITE,
    FILE_SHARE_READ | FILE_SHARE_WRITE,
    NULL, OPEN_EXISTING, 0, NULL);
```

盘符 `A:\`、`C:\` 是历史遗留问题，实际路径是 `\??\C:\`，而 `\??` 是 per-user 的命名空间。

Linux 这边则从无到有建树：最小的启动只有 initramfs 和 `/dev/console`，`mount` 把**块设备**上的目录树“放到”一个**目录**里。

```bash
mount -t iso9660 /dev/cdrom /mnt/cdrom    # UDF 则用于 DVD/Blue-Ray
```

`mount` 命令(util-linux)会先探测文件系统类型,最终调 mount 系统调用。ISO 9660 就是一种“数据结构”，卷描述符里的字段位置全是硬编码的：

### 关键代码 / 命令

```c
struct iso9660_primary_descriptor {
  uint8_t type;            /* ISO9660_VD_PRIMARY */
  char standard_id[5];     /* 必须是 "CD001" */
  // ...
  char system_id[32];      /* 系统标识符，如 "Win32"、"LINUX" */
  char volume_id[32];      /* 卷标识符（光盘名称） */
  // ...
};
```

**挂载一个文件怎么办？** `fs.img` 不是块设备，`mount` 却只认块设备。答案是 loopback（回环）设备：驱动把设备的 `read`/`write` 翻译成对文件的 `read`/`write`（`drivers/block/loop.c`），所以它实现的是 `block_device_operations` 而不是 `file_operations`。用 `strace` 能看到流程里出现 `ioctl(3, LOOP_CTL_GET_FREE)` 和 `ioctl(4, LOOP_SET_FD, 3)`，`lsblk` 则能看到多出来的 loop 设备。

树放好之后，位置仍然需要约定，这就是 FHS（Filesystem Hierarchy Standard）：“enables software and user to predict the location of installed files and directories”。macOS 是 UNIX 内核（BSD）但不遵循 Linux 的 FHS，所以路径习惯完全不同。

## 3. 目录树 API

目录树的操作就是增删改查，而且都不需要“打开再读写”：

```c
int mkdirat(int dirfd, const char *pathname, mode_t mode);
int unlinkat(int fd, const char *path, int flag);
ssize_t getdents64(int fd, void *dirp, size_t count);
```

`getdents64` 的形状很能说明问题：目录不是字节序列，不能 `read` 出人类可读的文本，只能按“目录项”批量取出 `d_ino`/`d_type`/`d_name`。`*at` 系系统调用的 `dirfd` 是相对路径的基准。

`bash -c 'echo /etc/**/*'` 就是在这层之上递归 `getdents` 加模式匹配。讲义把 glob 归进 Agent 的“四大技能”（Read、Write、Grep、Glob）。

## 4. 硬链接与软链接

需求来自版本管理：系统里可能同时有 `libc-2.27.so`、`libc-2.26.so`，但程序要链接的永远是 `libc.so.6`，能否避免复制一份？

**硬链接（hard link）** 让一个文件被多个目录项引用，是文件系统实现的特性：`ls -i` 能看到多个名字共享同一个 inode 号。限制也很硬：不能链接目录、不能跨文件系统。删除的系统调用因此叫 `unlink`——它做的是引用计数减一，计数归零才真正释放数据；今天的万能版本是 `unlinkat`，也能删空目录。所以 fid 其实存在，只是藏在文件系统内部。

**软链接（symbolic link）** 是另一个思路：它是一个**文件**，内容是另一个文件的绝对或相对路径，引用时按这段文本跳转。几乎没有任何限制：可以跨文件系统、可以链接目录，甚至可以构成环。代价是解析要多一次 I/O，且路径失效就断链。讲义把 Windows 的“快捷方式”拿来对照：快捷方式要处理文件重命名、移动、U 盘驱动器号变化，为了解决问题带来了更多问题。

软链接的“无限制”本身是可编程的：可以用它构造近乎任意的目录结构，包括图（状态机），操作系统仍能正确解析。Nix 把这套用到极致：`/nix/store/b6gvzjyb2pg0kjfwrjmg1vfhh54ad73z-firefox-33.1` 这种由 hash 决定的路径把**所有软件包的所有版本**集中存放，再用符号链接拼出环境，于是 `nix-shell -p python3 nodejs` 可以随时随地构建，`nix-env --switch-generation` 可以随时回滚。这在数据结构上就是 persistent data structure：`/nix/store` 只增不减（append-only），符号链接提供 random read；对比 apt 的原地修改。

## 5. 文件的元数据

软件是物理世界在信息世界的投影，所以 byte array 也需要“personality”：

```text
$ ls -l example.txt
-rw-r--r-- 1 alice staff 1024 Mar 10 12:34 example.txt
 mode link owner group size modified name
```

- **Type**：`d` 目录、`l` 链接、`p` 管道、`c` 字符设备、`b` 块设备，普通文件是 `-`。
- **Mode**：rwx 三组（user/group/other），`0o755` = `rwx`(111) `r-x`(101) `r-x`(101)。
- **Links**：引用计数（硬链接数，包括目录的 `.` 与子目录的 `..`）。

更细的属性放在扩展属性（xattr）里：每个文件可以维护一个任意 key-value 字典。

```c
ssize_t fgetxattr(int fd, const char *name, void value[.size], size_t size);
int fsetxattr(int fd, const char *name, const void value[.size], size_t size, int flags);
```

macOS 用 `com.apple.metadata` 记录下载文件的来源 URL。讲义称它是“好用不火”的特性：致命缺陷在于它是后加的，不是所有文件系统都支持，`cp` 要加 `--preserve=xattr` 才保留，兼容性奇差。

权限再细一层是 ACL(Access Control List),格式是 `[d:]name:perms`,用 `setfacl -m u:jyy:r file` 设置,`getfacl file` 查看。讲义用它举例：知道 fine-grained access control 可行，需要时才能想到它。

## 自测

1. 为什么不把 `/dev/nvme0n1p1` 直接交给应用读写？
   <details><summary>答案</summary>

   因为块设备没有“文件”的概念：没有偏移到文件的映射、没有权限和命名、没有并发保护。任何进程都能覆盖别人的数据，也没有人负责回收块。文件系统提供的正是这些：把 block array 变成有名字、有边界、有权限的字节序列。

   </details>

2. `mount` 为什么必须要求块设备？`fs.img` 这种文件怎么挂上去？
   <details><summary>答案</summary>

   因为 mount 的语义是“取一个设备的目录树，挂到某个目录”。文件不是设备，所以要先创建一个 loopback 设备：loop 驱动实现块设备操作，把 `read_block`/`write_block` 翻译成被映射文件上的 `read`/`write`（`LOOP_SET_FD` 建立这个绑定）。

   </details>

3. 硬链接和符号链接在“删除”和“跨文件系统”上的行为差异从何而来？
   <details><summary>答案</summary>

   硬链接只是目录项指向同一个 inode，删除是 `unlink`（refcount--），计数归零才释放数据；它必须是同一文件系统内的 inode 号，所以不能跨文件系统，也不允许链接目录（否则祖先关系成环）。符号链接是独立文件,内容是路径文本,删除链接不影响目标;解析时按路径再找一次,所以可以跨文件系统、可以链接目录、也可能断链。

   </details>

4. 隐藏文件是内核行为吗？`/proc/[tid]` 的“隐藏”和它有什么不同？
   <details><summary>答案</summary>

   不是。`.` 开头只是命名约定，`ls` 自己过滤掉，`getdents` 照样返回。`/proc/[tid]` 是另一种隐藏：目录确实存在、也能 `chdir` 进去，但 `getdents` 根本不列出它——这是文件系统实现（procfs）层面的行为，应用无法用选项打开。

   </details>

5. 为什么 xattr 是“后加的特性”就难以普及？
   <details><summary>答案</summary>

   因为它要求文件系统在磁盘格式里预留存放 key-value 的位置，老的文件系统和跨平台拷贝工具（`cp`、`tar`、网络传输）默认不搬运它。于是元数据会在复制中静默丢失，应用就不敢依赖它。ACL 有同样的处境：格式支持了，但备份、迁移、打包工具必须显式配合。

   </details>

## 与实验 / 前后讲的关系

- 07 讲说“文件描述符是指向操作系统对象的指针”，本讲展开其中最重要的一类对象；23 讲的块设备是本讲的地基，25 讲继续在同一棵目录树上做更高层的操作。
- 与 lab：本讲对应 M8。目录树、`mount`、链接和元数据这一层决定了实验里“文件”能表达什么；如果 lab 只给你块级接口，要复现的就是本讲的两次跳跃——字节序列，以及路径索引。
- 与 26 讲的分工：本讲是人类用的 API（路径、链接、权限），26 讲才讲这些 API 怎么落到磁盘上的 inode、目录块和崩溃一致性；25 讲则转向“程序/AI Agent 用的 API”。
- 讲义给出的阅读材料是 OSTEP 的 Files and Directories 一章，以及第 53–55 章的安全相关内容（讲义标注不在考试范围）。