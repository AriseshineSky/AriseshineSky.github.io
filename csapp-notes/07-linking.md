# 07 · 链接：符号解析 + 重定位

**一句话：** 链接器只做两件事——把每个符号引用绑定到唯一定义（符号解析），再把 `.o` 里的相对地址改写成最终地址（重定位）；共享库把这两步推迟到加载时或运行时。

> 教材：CS:APP3e 第 7 章 Linking（7.1–7.15）
> 讲义：[`13-linking.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/13-linking.pdf)（第 13 讲，2015-10-13）
> 视频：[15-213 Fall 2015 录像](https://scs.hosted.panopto.com/Panopto/Pages/Sessions/List.aspx#folderID=%22b96d90ae-9871-4fae-91e2-b1627b43e25e%22)
> 专栏：[CS:APP 双语笔记](/learning/csapp/)
> LAB：无 —— 第 7 章不带 LAB；`objdump`/`readelf` 技能在 Bomb Lab 与 Attack Lab 里兑现

## TL;DR

- `gcc` 只是编译驱动程序：`gcc -v` 能看到真正干活的 `cc1`（编译）、`as`（汇编）、`collect2`（包装 `ld` 链接）；预处理（`#include`/`#define` 展开）由 `cpp` 完成，现代 GCC 已并入 `cc1`
- 三种目标文件都是 ELF：可重定位 `.o`、可执行 `a.out`、共享 `.so`；`.bss` 类型是 `NOBITS`，有节头但不占文件字节
- 符号解析三规则：不允许多个强符号；强 + 弱选强；多个弱任选其一。函数与已初始化全局是强符号，未初始化全局是弱符号；GCC 10 起默认 `-fno-common`，两个未初始化同名全局直接报 `multiple definition`
- 重定位算术：`R_X86_64_PC32`/`PLT32` 写入 `S + A − P`，`R_X86_64_32` 写入 `S + A`；本机实测 `call sum` 处填 `0x401130 − 4 − 0x401125 = 0x7`
- 静态库 `.a` 用 `ar rs` 打包；链接器按命令行顺序扫描，只取出能解析当前未决引用的成员——所以库要放在目标文件后面，循环依赖用 `-Wl,--start-group … --end-group`
- 共享库用 `-shared -fpic` 生成；PIC 靠 RIP 相对寻址 + GOT，PLT 做惰性绑定，`LD_BIND_NOW=1` 可关闭；插桩三时机：编译期宏、链接期 `--wrap`、运行期 `LD_PRELOAD`

<details markdown="1">
<summary>English</summary>

- `gcc` is only a compiler driver: `gcc -v` reveals the real workers `cc1` (compile), `as` (assemble), and `collect2` (a wrapper around `ld`); preprocessing (`#include`/`#define` expansion) is done by `cpp`, which modern GCC integrates into `cc1`
- All three object file kinds are ELF: relocatable `.o`, executable `a.out`, shared `.so`; `.bss` has type `NOBITS` — it has a section header but occupies no file bytes
- Three symbol-resolution rules: no multiple strong symbols; strong + weak picks strong; multiple weaks pick an arbitrary one. Functions and initialized globals are strong, uninitialized globals weak; since GCC 10 the default `-fno-common` turns two tentative definitions of the same name into a `multiple definition` error
- Relocation arithmetic: `R_X86_64_PC32`/`PLT32` write `S + A − P`, `R_X86_64_32` writes `S + A`; measured locally, the `call sum` site is filled with `0x401130 − 4 − 0x401125 = 0x7`
- Static libraries `.a` are built with `ar rs`; the linker scans the command line in order and pulls only members that resolve currently undefined references — so libraries go after object files, and circular dependencies need `-Wl,--start-group … --end-group`
- Shared libraries are built with `-shared -fpic`; PIC relies on RIP-relative addressing + GOT, the PLT does lazy binding, and `LD_BIND_NOW=1` disables it; interposition happens at three times: compile-time macros, link-time `--wrap`, run-time `LD_PRELOAD`

</details>

## 1. 编译驱动与三种目标文件（7.1–7.3）

`gcc -Og -o prog main.c sum.c` 背后是流水线：`cpp` 预处理 → `cc1` 生成 `.s` → `as` 生成 `.o` → `ld` 合并成可执行文件。`gcc -v` 会打印每一步的真实命令行（本机 GCC 16.2.1 实测可见 `cc1`、`as`、`collect2`；`collect2` 再调 `ld`，并传 `-dynamic-linker /lib64/ld-linux-x86-64.so.2`）。链接的价值：模块化（改一个文件只重编重链它）与效率（库代码只链入被用到的部分）。三种目标文件：可重定位 `.o`（每个 `.c` 恰好产出一个）、可执行文件（地址已定，可直接加载）、共享 `.so`（加载时或运行时再链接，Windows 叫 DLL）。示例取自讲义代码包 `13-linking.tar`：

```c
/* main.c */
int sum(int *a, int n);
int array[2] = {1, 2};
int main()
{
    int val = sum(array, 2);
    return val;
}
/* sum.c */
int sum(int *a, int n)
{
    int i, s = 0;
    for (i = 0; i < n; i++)
        s += a[i];
    return s;
}
/* gcc -Og -fno-pie -no-pie -o prog main.c sum.c && ./prog; echo $?  → 3 */
```

<details markdown="1">
<summary>English</summary>

Behind `gcc -Og -o prog main.c sum.c` is a pipeline: `cpp` preprocesses → `cc1` emits `.s` → `as` emits `.o` → `ld` merges everything into an executable. `gcc -v` prints the real command line of each step (on this machine, GCC 16.2.1, you can see `cc1`, `as`, and `collect2`; `collect2` then invokes `ld`, passing `-dynamic-linker /lib64/ld-linux-x86-64.so.2`). Why linkers: modularity (change one file, recompile and relink only it) and efficiency (only the library code actually used gets linked in). Three object file kinds: relocatable `.o` (exactly one per `.c`), executable (addresses fixed, directly loadable), and shared `.so` (linked at load time or run time; called DLLs on Windows). The example comes from the lecture code tarball `13-linking.tar`:

```c
/* main.c */
int sum(int *a, int n);
int array[2] = {1, 2};
int main()
{
    int val = sum(array, 2);
    return val;
}
/* sum.c */
int sum(int *a, int n)
{
    int i, s = 0;
    for (i = 0; i < n; i++)
        s += a[i];
    return s;
}
/* gcc -Og -fno-pie -no-pie -o prog main.c sum.c && ./prog; echo $?  → 3 */
```

</details>

## 2. ELF 布局与符号表（7.4–7.5）

ELF 统一三种目标文件。可重定位文件视图：ELF 头（字长、字节序、文件类型、机器）→ `.text`（代码）→ `.rodata`（只读数据）→ `.data`（已初始化全局）→ `.bss`（未初始化全局）→ `.symtab` → `.rela.text`/`.rela.data`（重定位信息）→ `.debug`（`-g` 才有）→ 节头表（每节的偏移与大小）。`.bss` 与 `.data` 的关键差别在磁盘上：`readelf -S` 里 `.data` 是 `PROGBITS`（占文件字节），`.bss` 是 `NOBITS`——本机实测 `int inited=1; int uninited;` 编出的 `.o`，两节 Size 都是 4，但 `.bss` 不占文件空间，加载时才清零分配（"Better Save Space"）。

符号表 `.symtab` 每项含名字、值（节内偏移）、大小、类型、绑定、所在节。`readelf -s main.o` 实测（节选）：

```
   Num:    Value          Size Type    Bind   Vis      Ndx Name
     3: 0000000000000000    24 FUNC    GLOBAL DEFAULT    1 main
     4: 0000000000000000     8 OBJECT  GLOBAL DEFAULT    3 array
     5: 0000000000000000     0 NOTYPE  GLOBAL DEFAULT  UND sum
```

`main`/`array` 是本模块定义的全局符号，`sum` 是外部符号（`UND`）。`static` 把绑定从 `GLOBAL` 变 `LOCAL`，别的模块看不见——这是隐藏实现的首选手段。注意区分：局部非 `static` 变量在栈上，不进符号表；局部 `static` 变量在 `.data`/`.bss`，编译器给每个定义生成唯一本地名（如 `x.1`、`x.2`）。链接器符号的 local ≠ 程序变量的 local。

<details markdown="1">
<summary>English</summary>

ELF unifies all three object kinds. The relocatable view: ELF header (word size, byte order, file type, machine) → `.text` (code) → `.rodata` (read-only data) → `.data` (initialized globals) → `.bss` (uninitialized globals) → `.symtab` → `.rela.text`/`.rela.data` (relocation info) → `.debug` (only with `-g`) → section header table (offset and size of each section). The key on-disk difference between `.bss` and `.data`: in `readelf -S`, `.data` is `PROGBITS` (occupies file bytes) while `.bss` is `NOBITS` — measured locally, an `.o` built from `int inited=1; int uninited;` shows Size 4 for both sections, yet `.bss` takes no file space; it is zero-allocated at load time ("Better Save Space").

Each `.symtab` entry carries name, value (offset within its section), size, type, binding, and section. Measured `readelf -s main.o` (excerpt):

```
   Num:    Value          Size Type    Bind   Vis      Ndx Name
     3: 0000000000000000    24 FUNC    GLOBAL DEFAULT    1 main
     4: 0000000000000000     8 OBJECT  GLOBAL DEFAULT    3 array
     5: 0000000000000000     0 NOTYPE  GLOBAL DEFAULT  UND sum
```

`main`/`array` are global symbols defined by this module; `sum` is external (`UND`). `static` changes the binding from `GLOBAL` to `LOCAL`, hiding the symbol from other modules — the preferred way to hide implementation. Note the distinction: local non-`static` variables live on the stack and never enter the symbol table; local `static` variables live in `.data`/`.bss`, and the compiler gives each definition a unique local name (e.g. `x.1`, `x.2`). A local linker symbol is not a local program variable.

</details>

## 3. 符号解析：强弱符号与静态库（7.6）

强符号：函数与已初始化全局；弱符号：未初始化全局。三规则：① 多个强符号 → 链接错误；② 一强多弱 → 选强，弱引用全部解析到强定义；③ 多个弱 → 任选其一（讲义提示可用 `-fno-common` 改变）。规则②是经典陷阱：讲义的 `p1.c` 定义 `int x=7; int y=5;`，`p2.c` 定义 `double x;` 并写 `x=1.0`——`x` 解析到 4 字节强符号，`p2` 却写 8 字节，把相邻的 `y` 覆盖掉。本机加 `-fcommon` 实测输出 `x=0 y=1072693248`：`1.0` 的位模式是 `0x3FF0000000000000`，小端下低 4 字节给 `x`（=0），高 4 字节 `0x3FF00000` = 1072693248 盖进 `y`，`ld` 还会警告对齐不一致。版本注意：GCC 10 起默认 `-fno-common`，两个 `int x;` 直接报 `multiple definition of 'x'`（本机实测），规则③的"任选"已不再是默认行为。防御：少用全局；用 `static`；定义就初始化；引用外部全局用 `extern`。

静态库是归档：`ar rs libvector.a addvec.o multvec.o` 把若干 `.o` 打包加索引，`ar t` 列成员。链接器算法：按命令行顺序扫描 `.o` 与 `.a`，维护未决引用列表；遇到归档成员，只有它能解析某个未决引用时才被取出；扫描结束仍有未决引用就报错。推论：**库放最后**。本机实测（`main2.c` 引用 `addvec`）：

```
gcc -o bad -L. -l:libvector.a main2.o   # 库在前 → undefined reference to `addvec'
gcc -o good -L. main2.o -l:libvector.a  # 库在后 → 链接成功
gcc -o good2 -Wl,--start-group main2.o -L. -l:libvector.a -Wl,--end-group  # 循环依赖
```

<details markdown="1">
<summary>English</summary>

Strong symbols: functions and initialized globals; weak symbols: uninitialized globals. Three rules: ① multiple strong symbols → link error; ② one strong plus weaks → pick the strong one, all weak references resolve to it; ③ multiple weaks → pick an arbitrary one (the lecture notes `-fno-common` changes this). Rule ② is the classic trap: the lecture's `p1.c` defines `int x=7; int y=5;`, `p2.c` defines `double x;` and writes `x=1.0` — `x` resolves to the 4-byte strong symbol, but `p2` writes 8 bytes, clobbering the adjacent `y`. Measured locally with `-fcommon`, the output is `x=0 y=1072693248`: the bit pattern of `1.0` is `0x3FF0000000000000`; little-endian, the low 4 bytes land in `x` (=0) and the high 4 bytes `0x3FF00000` = 1072693248 overwrite `y`, and `ld` even warns about the alignment mismatch. Version note: since GCC 10 the default is `-fno-common`, so two `int x;` definitions fail with `multiple definition of 'x'` (measured locally); rule ③'s "arbitrary pick" is no longer the default. Defense: avoid globals; use `static`; initialize every definition; use `extern` when referencing an external global.

A static library is an archive: `ar rs libvector.a addvec.o multvec.o` concatenates `.o` files with an index; `ar t` lists members. The linker's algorithm: scan `.o` and `.a` files in command-line order, maintaining a list of unresolved references; an archive member is pulled in only if it resolves some currently unresolved reference; any reference left at the end of the scan is an error. Corollary: **libraries go last**. Measured locally (`main2.c` references `addvec`):

```
gcc -o bad -L. -l:libvector.a main2.o   # 库在前 → undefined reference to `addvec'
gcc -o good -L. main2.o -l:libvector.a  # 库在后 → 链接成功
gcc -o good2 -Wl,--start-group main2.o -L. -l:libvector.a -Wl,--end-group  # 循环依赖
```

</details>

## 4. 重定位：S + A − P（7.7）

汇编器不知道 `sum` 与 `array` 的最终地址，就在 `.rela.text` 里留重定位条目：位置（节内偏移）、类型、符号、加数 A。`objdump -r -d main.o` 实测（GCC 16.2.1，`-Og -fno-pie -no-pie`）：

```
   9:	bf 00 00 00 00       	mov    $0x0,%edi
			a: R_X86_64_32	array
   e:	e8 00 00 00 00       	call   13 <main+0x13>
			f: R_X86_64_PLT32	sum-0x4
```

链接器合并各 `.o` 的同名节、给符号定最终地址后，按条目改写指令。设 S = 符号最终地址，P = 被改写位置（重定位字段）的地址，A = 加数：`R_X86_64_32` 写入 `S + A`（绝对 32 位）；`R_X86_64_PC32` 与 `R_X86_64_PLT32` 写入 `S + A − P`（PC 相对）。PLT32 算术与 PC32 相同，只是允许链接器为外部函数改走 PLT；2015 讲义的工具链对 `call` 生成 PC32，本机 GCC 16 生成 PLT32。本机算例：`call` 在 `0x401124`，字段从 `0x401125` 起（P），`sum` 定在 `0x401130`（S），A = −4（`call` 的下一条指令是 P+4，故减 4）：`0x401130 − 4 − 0x401125 = 0x7`，于是 `e8 07 00 00 00`；`array` 定在 `0x404010`，`mov $0x404010,%edi`。讲义同构算例：`0x4004e8 = 0x4004e3 + 0x5`。PC 相对重定位正是位置无关代码的基础。

<details markdown="1">
<summary>English</summary>

The assembler does not know the final addresses of `sum` and `array`, so it leaves relocation entries in `.rela.text`: location (offset in the section), type, symbol, addend A. Measured `objdump -r -d main.o` (GCC 16.2.1, `-Og -fno-pie -no-pie`):

```
   9:	bf 00 00 00 00       	mov    $0x0,%edi
			a: R_X86_64_32	array
   e:	e8 00 00 00 00       	call   13 <main+0x13>
			f: R_X86_64_PLT32	sum-0x4
```

After merging same-named sections from all `.o` files and assigning final addresses, the linker patches the instructions per entry. Let S = final symbol address, P = address of the patched field, A = addend: `R_X86_64_32` writes `S + A` (absolute 32-bit); `R_X86_64_PC32` and `R_X86_64_PLT32` write `S + A − P` (PC-relative). PLT32 uses the same arithmetic as PC32 but lets the linker route external calls through a PLT entry; the 2015 lecture toolchain emitted PC32 for `call`, while GCC 16 on this machine emits PLT32. Local arithmetic: the `call` sits at `0x401124`, its field starts at `0x401125` (P), `sum` lands at `0x401130` (S), A = −4 (the next instruction after `call` is P+4, hence −4): `0x401130 − 4 − 0x401125 = 0x7`, giving `e8 07 00 00 00`; `array` lands at `0x404010`, giving `mov $0x404010,%edi`. The lecture's isomorphic example: `0x4004e8 = 0x4004e3 + 0x5`. PC-relative relocation is exactly what makes position-independent code possible.

</details>

## 5. 可执行文件、加载与共享库（7.8–7.11）

可执行文件多了程序头表（segment header table）：把节按权限聚成段，告诉加载器每段的虚拟地址、文件大小与内存大小。`readelf -l prog` 实测有 `INTERP` 段，内容 `[Requesting program interpreter: /lib64/ld-linux-x86-64.so.2]`。加载流程：shell 调 `execve` → 内核映射代码段/数据段、建栈 → 发现解释器就把控制交给动态链接器 `ld-linux.so` → 它映射所需 `.so`、完成剩余重定位 → 跳到入口。静态链接的缺点：每个可执行文件都带一份 libc 副本，库修 bug 要全部重链。共享库方案：

```
gcc -Og -shared -fpic -o libvector.so addvec.c multvec.c
gcc -Og -o prog2l main2.c ./libvector.so && ./prog2l   # z = [4 6]
ldd prog2l   # 列出 ./libvector.so、libc.so.6 与 ld-linux-x86-64.so.2
```

`prog2l` 只是部分链接：`.so` 的代码与重定位信息加载时才并入。多个进程可共享同一份 `.so` 代码页。运行时链接用 `dlopen`/`dlsym`（讲义 `dll.c`）：`dlopen("./libvector.so", RTLD_LAZY)` 拿句柄，`dlsym(handle, "addvec")` 拿函数指针，`dlerror()` 查错，`dlclose` 卸载——插件机制的基础。

<details markdown="1">
<summary>English</summary>

Executables add a program header table (segment header table): sections are grouped into segments by permission, telling the loader each segment's virtual address, file size, and memory size. Measured `readelf -l prog` shows an `INTERP` segment reading `[Requesting program interpreter: /lib64/ld-linux-x86-64.so.2]`. Loading: the shell calls `execve` → the kernel maps code/data segments and sets up the stack → seeing an interpreter, it hands control to the dynamic linker `ld-linux.so` → which maps the needed `.so` files, finishes the remaining relocations → jumps to the entry point. Static linking's drawbacks: every executable carries its own libc copy, and a library bug fix forces relinking everything. The shared-library solution:

```
gcc -Og -shared -fpic -o libvector.so addvec.c multvec.c
gcc -Og -o prog2l main2.c ./libvector.so && ./prog2l   # z = [4 6]
ldd prog2l   # 列出 ./libvector.so、libc.so.6 与 ld-linux-x86-64.so.2
```

`prog2l` is only partially linked: the `.so`'s code and relocation info are merged in at load time. Multiple processes can share one copy of the `.so`'s code pages. Run-time linking uses `dlopen`/`dlsym` (the lecture's `dll.c`): `dlopen("./libvector.so", RTLD_LAZY)` returns a handle, `dlsym(handle, "addvec")` a function pointer, `dlerror()` reports errors, `dlclose` unloads — the basis of plugin mechanisms.

</details>

## 6. PIC、GOT/PLT 与插桩（7.12–7.13）

PIC（位置无关代码）让 `.so` 可映射到任意地址：代码用 RIP 相对寻址，全局数据经 GOT（全局偏移表）间接访问，GOT 每项由动态链接器填真实地址。本机 `objdump -d libvector.so` 实测 `addvec` 取全局计数：`mov 0x2ec6(%rip),%rdi`——先 RIP 相对取 GOT 槽，再解引用。外部函数调用走 PLT（过程链接表）：`objdump -d prog2l` 里 `printf@plt` 是 `jmp *0x2fca(%rip) # 4000 <printf@GLIBC_2.2.5>`，首次调用时 GOT 槽指回 PLT 的解析桩，触发动态链接器填地址（惰性绑定），之后直接跳转；`LD_BIND_NOW=1 ./prog2l` 强制加载时全部绑定（本机实测正常输出）。

插桩（interpositioning）三时机，讲义用 malloc/free 追踪演示：编译期——`#define malloc(size) mymalloc(size)` 宏替换，`gcc -Wall -I. -o intc int.c mymalloc.o`；链接期——`gcc -Wl,--wrap,malloc -Wl,--wrap,free`，引用 `malloc` 解析到 `__wrap_malloc`，引用 `__real_malloc` 解析回 `malloc`；运行期——`gcc -DRUNTIME -shared -fpic -o mymalloc.so mymalloc.c -ldl`，包装函数内 `dlsym(RTLD_NEXT, "malloc")` 拿 libc 原版，再 `LD_PRELOAD="./mymalloc.so" ./intr` 让动态链接器优先在 `mymalloc.so` 里解析符号。版本注意：前两种本机实测正常；讲义的运行期版本在本机 glibc 2.44 上启动阶段即段错误（gdb 实测），把包装里的 `printf` 换成 `write` 输出则正常——`printf` 自身会调 `malloc`，包装里用它有重入风险。

<details markdown="1">
<summary>English</summary>

PIC (position-independent code) lets a `.so` map at any address: code uses RIP-relative addressing, global data is reached indirectly through the GOT (global offset table), and the dynamic linker fills each GOT entry with the real address. Measured `objdump -d libvector.so`: `addvec` reads its global counter via `mov 0x2ec6(%rip),%rdi` — a RIP-relative load of a GOT slot, then a dereference. External calls go through the PLT (procedure linkage table): in `objdump -d prog2l`, `printf@plt` is `jmp *0x2fca(%rip) # 4000 <printf@GLIBC_2.2.5>`; on the first call the GOT slot points back to the PLT's resolution stub, invoking the dynamic linker to fill the address (lazy binding), after which the jump is direct; `LD_BIND_NOW=1 ./prog2l` forces all binding at load time (verified working locally).

Interpositioning happens at three times; the lecture demonstrates with malloc/free tracing. Compile time: `#define malloc(size) mymalloc(size)` macro substitution, `gcc -Wall -I. -o intc int.c mymalloc.o`. Link time: `gcc -Wl,--wrap,malloc -Wl,--wrap,free` resolves references to `malloc` as `__wrap_malloc` and references to `__real_malloc` back to `malloc`. Run time: `gcc -DRUNTIME -shared -fpic -o mymalloc.so mymalloc.c -ldl`; the wrapper calls `dlsym(RTLD_NEXT, "malloc")` for the libc original, and `LD_PRELOAD="./mymalloc.so" ./intr` makes the dynamic linker resolve symbols in `mymalloc.so` first. Version note: the first two work locally; the lecture's run-time version segfaults during startup on this machine's glibc 2.44 (verified with gdb), while replacing `printf` inside the wrapper with `write` works — `printf` itself calls `malloc`, so using it inside a malloc wrapper risks recursion.

</details>

## 7. 工具速查（7.14–7.15）

| 工具 | 命令示例 | 输出形状（本机实测） |
| --- | --- | --- |
| `ar` | `ar rs libvector.a addvec.o multvec.o`；`ar t libvector.a` | 创建/更新归档；`t` 逐行列成员名 |
| `strings` | `strings prog` | 逐行打印可打印字符串（如 `libc.so.6`） |
| `nm` | `nm main.o` | 每行"值 类型字母 名字"：`T main`、`D array`、`U sum` |
| `objdump` | `objdump -r -d main.o`；`objdump -d prog` | 反汇编，`-r` 穿插重定位条目 |
| `readelf` | `readelf -h/-S/-s/-l/-d prog` | ELF 头 / 节表 / 符号表 / 程序头 / 动态段 |
| `size` | `size prog` | 一行 `text data bss dec hex filename`（实测 1193 496 8 1697 6a1） |
| `ldd` | `ldd prog2l` | 逐行依赖 `.so` 与映射地址 |

所以程序员要做什么：遇到 `undefined reference` 先查链接顺序与库成员；遇到"变量被神秘改写"先查强弱符号；读二进制用 `objdump -d` + `readelf -r`，不要猜。

<details markdown="1">
<summary>English</summary>

| Tool | Example command | Output shape (measured locally) |
| --- | --- | --- |
| `ar` | `ar rs libvector.a addvec.o multvec.o`; `ar t libvector.a` | Creates/updates archives; `t` lists member names, one per line |
| `strings` | `strings prog` | Printable strings, one per line (e.g. `libc.so.6`) |
| `nm` | `nm main.o` | One line per symbol: "value type-letter name": `T main`, `D array`, `U sum` |
| `objdump` | `objdump -r -d main.o`; `objdump -d prog` | Disassembly; `-r` interleaves relocation entries |
| `readelf` | `readelf -h/-S/-s/-l/-d prog` | ELF header / section table / symbol table / program headers / dynamic section |
| `size` | `size prog` | One line `text data bss dec hex filename` (measured 1193 496 8 1697 6a1) |
| `ldd` | `ldd prog2l` | One line per dependent `.so` with its mapped address |

So what should a programmer do: on `undefined reference`, check link order and archive members first; on "a variable mysteriously changed", check strong/weak symbols first; read binaries with `objdump -d` + `readelf -r`, never guess.

</details>

## 与 LAB

| LAB | 入口 | 关键约束 | 常见坑 |
| --- | --- | --- | --- |
| （第 7 章没有 LAB） | [官方 LAB 页](https://csapp.cs.cmu.edu/3e/labs.html) | 无 | 以为链接有专门 LAB；本章工具技能在 Bomb/Attack Lab 里用到 |
| 相关：Bomb Lab | [bomblab.pdf](https://csapp.cs.cmu.edu/3e/bomblab.pdf) / [bomb.tar](https://csapp.cs.cmu.edu/3e/bomb.tar) | 用 `objdump -d` 反汇编拆弹 | 把可重定位 `.o` 当可执行文件跑；看不懂重定位前的 0 地址 |
| 相关：Attack Lab | [attacklab.pdf](https://csapp.cs.cmu.edu/3e/attacklab.pdf) / [target1.tar](https://csapp.cs.cmu.edu/3e/target1.tar) | 理解代码段布局与栈 | 混淆文件偏移与虚拟地址 |

<details markdown="1">
<summary>English</summary>

| Lab | Entry | Key constraints | Common pitfalls |
| --- | --- | --- | --- |
| (Chapter 7 has no lab) | [Official lab page](https://csapp.cs.cmu.edu/3e/labs.html) | None | Assuming linking has a dedicated lab; the tooling skills are used in the Bomb and Attack Labs |
| Related: Bomb Lab | [bomblab.pdf](https://csapp.cs.cmu.edu/3e/bomblab.pdf) / [bomb.tar](https://csapp.cs.cmu.edu/3e/bomb.tar) | Defuse phases by disassembling with `objdump -d` | Trying to run a relocatable `.o` as an executable; misreading zero addresses before relocation |
| Related: Attack Lab | [attacklab.pdf](https://csapp.cs.cmu.edu/3e/attacklab.pdf) / [target1.tar](https://csapp.cs.cmu.edu/3e/target1.tar) | Understand code-segment layout and the stack | Confusing file offsets with virtual addresses |

</details>

## 参考

- 教材：第 7 章 7.1 Compiler Drivers / 7.2 Static Linking / 7.3 Object Files / 7.4 Relocatable Object Files / 7.5 Symbols and Symbol Tables / 7.6 Symbol Resolution / 7.7 Relocation / 7.8 Executable Object Files / 7.9 Loading Executable Object Files / 7.10 Dynamic Linking with Shared Libraries / 7.11 Loading and Linking Shared Libraries from Applications / 7.12 Position-Independent Code (PIC) / 7.13 Library Interpositioning / 7.14 Tools for Manipulating Object Files / 7.15 Summary
- 讲义：[`13-linking.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/13-linking.pdf)（第 13 讲，2015-10-13；GOT/PLT 细节与 `LD_BIND_NOW`、`S+A−P` 公式属教材 7.7.2/7.12 内容，f15 讲义未展开）
- 代码：[`13-linking.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/13-linking.tar)（`main.c`/`sum.c`/`main2.c`/`addvec.c`/`multvec.c`/`dll.c`/`interpose/`）
- 一手材料：[官方 LAB 页](https://csapp.cs.cmu.edu/3e/labs.html)、[教材前言与目录](https://csapp.cs.cmu.edu/3e/pieces/preface3e.pdf)
- 本机环境：x86-64 Linux，gcc (GCC) 16.2.1 20260810，glibc 2.44；命令均实测

<details markdown="1">
<summary>English</summary>

- Textbook: chapter 7, 7.1 Compiler Drivers / 7.2 Static Linking / 7.3 Object Files / 7.4 Relocatable Object Files / 7.5 Symbols and Symbol Tables / 7.6 Symbol Resolution / 7.7 Relocation / 7.8 Executable Object Files / 7.9 Loading Executable Object Files / 7.10 Dynamic Linking with Shared Libraries / 7.11 Loading and Linking Shared Libraries from Applications / 7.12 Position-Independent Code (PIC) / 7.13 Library Interpositioning / 7.14 Tools for Manipulating Object Files / 7.15 Summary
- Lecture: [`13-linking.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/13-linking.pdf) (lecture 13, 2015-10-13; GOT/PLT details, `LD_BIND_NOW`, and the `S+A−P` formula belong to textbook 7.7.2/7.12 and are not expanded in the f15 slides)
- Code: [`13-linking.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/13-linking.tar) (`main.c`/`sum.c`/`main2.c`/`addvec.c`/`multvec.c`/`dll.c`/`interpose/`)
- Primary sources: [official lab page](https://csapp.cs.cmu.edu/3e/labs.html), [preface and table of contents](https://csapp.cs.cmu.edu/3e/pieces/preface3e.pdf)
- Local environment: x86-64 Linux, gcc (GCC) 16.2.1 20260810, glibc 2.44; all commands measured

</details>
