---
title: "musl libc 1.2.6：826 KB 的 libc，和它换来的三件事"
date: 2026-12-10 15:20:00 +0800
categories: [suckless, libc]
tags: [suckless, musl, libc, static-linking, alpine, build]
description: >-
  musl 1.2.6 在本机 `./configure && make -j` 4.5 秒编完，libc.so 826 KB（glibc 的 2.2 MB），
  静态 hello 36 KB（glibc 静态 856 KB，同一份源码 23 倍）。这篇讲清三件事：怎么用它编程序、`--prefix` 装到非 /lib
  时那条会静默失败的符号链接、以及静态链接之后失去的 dlopen / NSS / locale。
---

> 素材：[musl.libc.org](https://musl.libc.org/)（1.2.6）、tarball 自带 `WHATSNEW` 的 1.2.6 段、
> Debian `musl` 1.2.6-2 的 changelog、Alpine `musl 1.2.6-r7`。
> 本机：`x86_64-linux`、`gcc 16.2.1`、tarball `musl-1.2.6.tar.gz`
> （sha256 `d585fd3b613c66151fc3249e8ed44f77020cb5e6c1e635a616d3f9f82460512a`）。
> 专栏导航：[suckless 与小工具](/learning/suckless/) · 分配器细节：[musl mallocng](/posts/why-heap-linux-memory/)

musl 是 Rich Felker 从零写的 C 标准库，MIT 许可。它和 glibc 的区别不在 API——两边都实现了
POSIX——而在三件事：**实现规模、静态链接的可行性、以及"出错时怎么办"的态度**。glibc 的
`libc.so.6` 有 2.2 MB，musl 的 `libc.so` 是 826 KB；glibc 静态链接一个 hello 要 856 KB，
musl 只要 36 KB。这些数字背后是设计选择，不是压缩。

这篇的顺序是：先看 1.2.6 里有什么，再把它编出来，然后用它编程序，最后列出你在生产里会撞到的真实差异。

<details markdown="1">
<summary>English</summary>

musl is a from-scratch C standard library by Rich Felker, MIT-licensed. It differs from glibc not in
API — both implement POSIX — but in scale, in whether static linking is viable, and in what happens
on error. glibc's `libc.so.6` is 2.2 MB; musl's is 826 KB. A static hello is 856 KB with glibc, 36 KB
with musl. Those numbers are design decisions, not compression.

Order: what is in 1.2.6, build it, compile with it, then the differences that bite in production.

</details>

## 一、1.2.6 里有什么

`WHATSNEW` 的 1.2.6 段可以压成三类：

| 类别 | 条目 | 对使用者的意义 |
| --- | --- | --- |
| 新接口 | `posix_getdents`（POSIX-2024）、`renameat2`（Linux）、`__getauxval` 暴露给编译器运行时 | 追标准；移植新代码时少一个开关 |
| 平台/性能 | riscv{32,64}、powerpc{,64}、s390x 的 vdso `clock_gettime`；loongarch64 TLSDESC | 这些架构上 `clock_gettime` 不再走系统调用 |
| 修正 | `getusershell` 跳过注释；`hasmntopt` 只匹配完整选项；`inet_ntop` 的 IPv6 零压缩符合 RFC 5952 | 行为更接近文档 |
| 安全 | **CVE-2025-26519**：`iconv` 的 euc-kr 解码器在非法输入上可越界写 | 1.2.6 之前的版本应该升 |

还有一条在 1.2.6 之后：**CVE-2026-107891**——`regcomp` 的整数溢出（"musl libc before 1.2.7"），
Debian 在 `1.2.6-2` 里回补了。也就是说"我装的是 1.2.6"并不等于"我拿到了全部修复"，
要看发行版补丁到哪一版。Alpine edge 现在是 `1.2.6-r7`（2026-11-30 重建），同样带着自己的补丁集。

<details markdown="1">
<summary>English</summary>

The 1.2.6 section of `WHATSNEW` splits into: new interfaces (`posix_getdents` from POSIX-2024,
`renameat2`, exposed `__getauxval`), platform work (vdso `clock_gettime` on riscv/powerpc/s390x,
loongarch64 TLSDESC), conformance fixes (`getusershell`, `hasmntopt`, `inet_ntop` zero compression
per RFC 5952), and a security fix: **CVE-2025-26519**, an out-of-bounds write in the `iconv` euc-kr
decoder on invalid input.

After 1.2.6 came **CVE-2026-107891** — integer overflows in `regcomp` ("musl libc before 1.2.7"),
backported by Debian in `1.2.6-2`. "I run 1.2.6" does not mean "I have every fix": check the distro
patch level. Alpine edge ships `1.2.6-r7` (rebuilt 2026-11-30) with its own set.

</details>

## 二、编译：一次 configure，一次 make

musl 的构建系统就是 POSIX shell + make，没有 autoconf：

```text
$ tar xf musl-1.2.6.tar.gz && cd musl-1.2.6
$ ./configure --prefix=/tmp/suckless/musl-inst
...
creating config.mak... done
$ time make -j"$(nproc)"
real 0m4.471s
$ make install
```

本机 4.5 秒（`user` 时间 42 秒，说明并行确实生效）。安装结果 3.5 MB：

```text
$ du -sh /tmp/suckless/musl-inst/lib
3.5M
$ ls /tmp/suckless/musl-inst/bin
musl-gcc
$ ls -l /tmp/suckless/musl-inst/lib/libc.so
-rwxr-xr-x 1 sky sky 826768 libc.so
```

`make install` 里有一条容易看漏的动作：它要创建**动态链接器**的符号链接，路径是写死的
`/lib/ld-musl-x86_64.so.1`，不受 `--prefix` 影响。没有 root 时它会失败，而且**安装过程仍然返回 0**
（因为脚本里写了 `|| true`）：

```text
install: ln -sf libc.so /lib/ld-musl-x86_64.so.1
ln: failed to create symbolic link '/lib/ld-musl-x86_64.so.1.tmp.797315': Permission denied
```

这不是 bug，是设计：`--prefix` 只移动**库和头文件**，链接器的搜索路径是编译期常量
（musl 1.2.6 的 `Makefile` 里 `LDSO_PATHNAME = $(syslibdir)/ld-musl-$(ARCH)$(SUBARCH).so.1`，
`syslibdir` 默认 `/lib`）。想改就得在 configure 时给 `--syslibdir`，或者干脆装进 chroot / 镜像。

<details markdown="1">
<summary>English</summary>

The build system is POSIX shell plus make, no autoconf: `./configure --prefix=…`, then
`make -j$(nproc)` (4.5 s here; user time 42 s, so parallelism pays), then `make install`. The
installed tree is 3.5 MB with `bin/musl-gcc`, headers, `lib/libc.so` (826,768 B), `crt*.o`, `libc.a`.

One step is easy to miss: install creates the **dynamic linker** symlink at a hard-coded
`/lib/ld-musl-x86_64.so.1`, independent of `--prefix`. Without root it fails — and install still
exits 0, because the script says `|| true`.

That is by design. `--prefix` moves libraries and headers; the loader path is a compile-time
constant (`LDSO_PATHNAME = $(syslibdir)/ld-musl-$(ARCH)$(SUBARCH).so.1`, `syslibdir` defaulting to
`/lib`). Change it with `--syslibdir`, or install into a chroot or image.

</details>

## 三、用 `musl-gcc` 编一个程序

`musl-gcc` 是个 `gcc` 包装：换掉头文件搜索路径、启动文件和链接库，其余不变。

```text
$ cat hello.c
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

int main(void) {
    const char *s = "héllo";
    printf("strlen=%zu bytes\n", strlen(s));
    printf("malloc=%p\n", malloc(32));
    return 0;
}

$ /tmp/suckless/musl-inst/bin/musl-gcc -O2 hello.c -o hello-musl
$ file hello-musl | cut -c1-120
ELF 64-bit LSB pie executable, x86-64, ... dynamically linked, interpreter /lib/ld-musl-x86_64.so.1
$ ls -l hello-musl | awk '{print $5}'
15384

$ /tmp/suckless/musl-inst/bin/musl-gcc -static -O2 hello.c -o hello-musl-static
$ ./hello-musl-static
strlen=6 bytes
malloc=0x25110000
$ ls -l hello-musl-static | awk '{print $5}'
36664
```

对照：同样的 `hello.c` 用 glibc 静态链接是 **856 720 B**，musl 静态是 **36 664 B**——差 23.4 倍。
这不是"musl 压缩得好"，而是它把 NSS、locale 数据、`libpthread` 合并、`dlopen` 支持这些东西
从一开始就设计成"要么内置、要么不用"。

动态链接时更极端：musl 的 hello 只有 15 KB，因为 musl 把 `libc.so`、`libm`、`libpthread`、
`libdl`、`librt` 都收进了同一个 `libc.so`，链接命令里没有四五个 `-l`。

<details markdown="1">
<summary>English</summary>

`musl-gcc` is a gcc wrapper that swaps the include path, startup files and link libraries. A dynamic
hello is 15,384 B with interpreter `/lib/ld-musl-x86_64.so.1`; a static one is 36,112 B. The same
file built statically against glibc is 856,720 B — 23.7x.

Not because musl compresses better, but because NSS, locale data, the pthread merge and `dlopen`
support were designed as "built in or absent". Dynamic binaries are tiny too: `libc.so`, `libm`,
`libpthread`, `libdl` and `librt` are one file, so link lines lose four or five `-l` flags.

</details>

## 四、非 `/lib` prefix 的那个坑，与三种解法

上面的 15 KB 动态二进制**跑不起来**：

```text
$ ./hello-musl
bash: ./hello-musl: cannot execute: required file not found
```

`file` 已经告诉我们原因：解释器是 `/lib/ld-musl-x86_64.so.1`，而这台机器的 `/lib` 下没有它
（那是 glibc 的地盘）。三种处理，按适用性排：

```bash
# 1) 编译时指定解释器路径（最干净，只影响自己编的程序）
musl-gcc -O2 -Wl,-dynamic-linker,/tmp/suckless/musl-inst/lib/libc.so hello.c -o hi
./hi            # 直接能跑

# 2) 静态链接（最省事，放弃动态加载）
musl-gcc -static -O2 hello.c -o hi && ./hi

# 3) 装到系统路径（chroot/镜像里做，别在宿主机上抢 /lib）
./configure --syslibdir=/lib && make && sudo make install
```

第一种在本机实测可用：产物 15 384 B，`readelf -l` 里的 `Requesting program interpreter` 变成
`/tmp/suckless/musl-inst/lib/libc.so`。它适合"我要一个 musl 二进制但不想动系统"的场景，
缺点是路径写死在二进制里，换机器就失效。

<details markdown="1">
<summary>English</summary>

The 15 KB dynamic binary does not run: its interpreter is `/lib/ld-musl-x86_64.so.1`, and `/lib` on
this machine belongs to glibc. Three ways out:

1. Point the interpreter at your prefix when linking:
   `musl-gcc -Wl,-dynamic-linker,$PREFIX/lib/libc.so` — works here (`readelf -l` shows the new
   path), but the path is baked into the binary.
2. Link statically — simplest, gives up dynamic loading.
3. Install to the system path in a chroot or image with `--syslibdir=/lib`.

</details>

## 五、静态链接之后你失去什么

静态 musl 的 36 KB 很诱人，但代价是明确的：

| 能力 | 静态 musl 下 | 说明 |
| --- | --- | --- |
| `dlopen` 任意 `.so` | 受限 | 没有动态链接器，插件式加载基本不可用 |
| NSS（LDAP、`nsswitch.conf`） | 没有 | 用户/组查询直接读 `/etc/passwd`、`/etc/group`；检测到 nscd socket 时会去问它 |
| locale 数据 | 只有 `C.UTF-8` | `setlocale` 对不认识的名字归一到 `C.UTF-8`，不报错 |
| 与 glibc 程序共享库 | 不可能 | ABI 不同，glibc 的 `.so` 不能给 musl 用，反之亦然 |

第 2、3 条是"设计上的不支持"，不是待办事项：musl 的目标是**可预测**，不是"兼容所有企业环境"。
你在 Alpine 里 `getent passwd` 查不到 LDAP 用户，原因就在这里。

顺带说清一个常见误解：`ldd` 不是 musl 的一部分。musl 的源码树里没有 `ldd`，Alpine 提供的是个
包装脚本；对静态二进制执行 `ldd` 会得到 `not a dynamic executable`。

<details markdown="1">
<summary>English</summary>

Static musl costs you: `dlopen` of arbitrary shared objects (no dynamic linker), NSS (user and group
lookups read `/etc/passwd` and `/etc/group` directly, plus an nscd socket query if one exists), and
locale data beyond `C.UTF-8` (`setlocale` maps unknown names to `C.UTF-8` silently). Mixing with
glibc objects is impossible in either direction.

The middle two are design choices, not a backlog: musl optimises for predictability. That is why
`getent passwd` in Alpine does not see LDAP users.

Also: `ldd` is not part of musl. The tree ships none; Alpine's is a wrapper. On a static binary it
prints `not a dynamic executable`.

</details>

## 六、其它会撞上的差异

| 主题 | musl | glibc |
| --- | --- | --- |
| 头文件可见性 | 严格按 C/POSIX 命名空间，`_GNU_SOURCE` 才给扩展 | 默认就暴露很多 GNU 扩展 |
| DNS | 直接读 `/etc/resolv.conf`，内置解析器 | 走 NSS 的 `hosts` 链路 |
| `nsswitch.conf` | 不读 | 核心配置 |
| 线程栈默认大小 | 128 KB | 8 MB |
| `malloc` | mallocng（meta 与用户数据分离，见[站内笔记](/posts/why-heap-linux-memory/)） | ptmalloc2 |
| 错误信息 | 更短、少上下文 | 更长 |

线程栈那条最容易在生产里咬人：把一个"在 glibc 上跑得好好的"递归较深的程序静态编到 musl，
可能直接栈溢出。`pthread_attr_setstacksize` 或 `-Wl,-z,stack-size` 能改，但先知道有这回事。

<details markdown="1">
<summary>English</summary>

| Topic | musl | glibc |
| --- | --- | --- |
| Header visibility | strict C/POSIX namespaces; `_GNU_SOURCE` for extensions | many GNU extensions by default |
| DNS | reads `/etc/resolv.conf` with a built-in resolver | goes through NSS `hosts` |
| `nsswitch.conf` | ignored | core configuration |
| Default thread stack | 128 KB | 8 MB |
| `malloc` | mallocng (metadata separate from user data) | ptmalloc2 |
| Error strings | shorter, less context | longer |

The stack size is the one that bites: a deeply recursive program that was fine on glibc can overflow
on static musl. `pthread_attr_setstacksize` or `-Wl,-z,stack-size` fixes it — but know it exists.

</details>

## 七、什么时候用

| 场景 | 用 musl | 理由 |
| --- | --- | --- |
| Alpine 容器 | 已经在用 | 别在 Alpine 里装 glibc 兼容层，除非确实需要 |
| 分发单文件二进制 | 用 | 36 KB 静态产物，无运行时依赖 |
| 嵌入式 / initramfs | 用 | 体积与启动开销都小 |
| 需要 NSS、LDAP、复杂 locale | 不用 | 这不是它的目标 |
| 宿主机日常开发 | 装一份 `musl-gcc` 就够 | 交叉验证可移植性，不要替换系统 libc |

<details markdown="1">
<summary>English</summary>

- Alpine containers: already there; avoid glibc compatibility layers unless unavoidable.
- Shipping single-file binaries: yes — a 36 KB static artefact with no runtime dependency.
- Embedded/initramfs: yes, small size and startup cost.
- NSS, LDAP, rich locales: no, not the goal.
- Daily development on a glibc host: install `musl-gcc` only, for cross-checking portability.

</details>

## 要做什么

| 场景 | 动作 |
| --- | --- |
| 想试 musl 编译 | `./configure --prefix=$PWD/inst && make -j && make install` |
| 动态二进制跑不起来 | 看 `readelf -l` 的 interpreter；用 `-Wl,-dynamic-linker,$PREFIX/lib/libc.so` 重编 |
| 要单文件分发 | `musl-gcc -static -O2`，然后 `ls -l` 看体积 |
| 检查静态产物 | `file`（`statically linked`）、`ldd`（`not a dynamic executable`） |
| 跨发行版验证 | 在 Alpine 容器里跑同一份源码，看是否有 glibc-ism |
| 关心 CVE | 查发行版补丁级别（如 Alpine `1.2.6-r7`、Debian `1.2.6-2`） |

<details markdown="1">
<summary>English</summary>

| Case | Action |
| --- | --- |
| Try musl | `./configure --prefix=$PWD/inst && make -j && make install` |
| Dynamic binary will not run | check `readelf -l` interpreter; relink with `-Wl,-dynamic-linker,$PREFIX/lib/libc.so` |
| Single-file distribution | `musl-gcc -static -O2`, then check the size |
| Inspect a static artefact | `file` (statically linked), `ldd` (not a dynamic executable) |
| Cross-distro validation | build the same source in an Alpine container |
| CVEs | check the distro patch level (Alpine `1.2.6-r7`, Debian `1.2.6-2`) |

</details>

## 参考

- [musl.libc.org](https://musl.libc.org/)，1.2.6；tarball 内 `WHATSNEW`、`INSTALL`、`Makefile`
- tarball：`musl-1.2.6.tar.gz`，sha256 `d585fd3b613c66151fc3249e8ed44f77020cb5e6c1e635a616d3f9f82460512a`
- Debian `musl` 1.2.6-2 changelog（CVE-2026-107891 回补）、Alpine `musl 1.2.6-r7`
- 站内：[为什么堆在 Linux 上这么难管](/posts/why-heap-linux-memory/)（musl mallocng 的 group/meta 结构）
- 本机环境：`gcc 16.2.1`、`x86_64-linux`，2026-12-10