# 20 · CPU、GPU 和 SIMT 编程模型

**一句话：** 功耗墙逼出 SIMD，再往前走一步就是用一个取指译码单元驱动成千上万个线程的 SIMT。

> 视频：[20 - CPU、SIMD 和 GPU](https://www.bilibili.com/video/BV1df536aEMk/)
> 讲义：[lect20.md](https://jyywiki.cn/OS/2026/lect20.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- CPU 的顺序执行只是精心维护的假象：指令级并行（ILP）让“每个程序都是并行程序”，BogoMips（`/proc/cpuinfo` 里 `while (loops--) cpu_relax();` 的每秒次数）就是这种并行的粗指标。
- 功耗 `P = C V² f` 造出功耗墙和暗硅时代，单位面积能翻转的门电路有限，于是有两条路：一条指令处理更多数据（SIMD），或用更多更简单的处理器。
- SIMD 从 MMX 的 64-bit `%mm` 一路长到 AVX-512 的 512-bit `%zmm`，加宽寄存器把指令调度开销摊薄；代价是碰上内存墙和热密度极限。
- 图形管线天生是“同一段代码作用于一大堆像素”，从 NES 的 PPU 到可编程 shader，最后绕回并发第一课：为每个像素 spawn 一个线程，即 CUDA 的编程模型。
- SIMT 用一个 program counter 管 32 个线程（warp），连续地址访问合成一次 128-byte store，于是有了 memory coalescing；代价是写错内存布局会让性能大幅下降。

## 1. CPU 内部的并行

`rv32ima_step` 是“无情的执行指令的机器”，顺序执行；但现代处理器内部并不是这样。逻辑门天然并行，一个周期可以译码两条指令、分析是否有数据依赖，没有依赖且寄存器堆有双端口就能同时执行。更进一步是把动态数据流分析做进 CPU，实现乱序发射、按序提交。

```text
BogoMips  : 38.40        # /proc/cpuinfo，每秒执行 while (loops--) cpu_relax(); 的次数
```

在单线程能效和性能之间，CPU 选择了后者：跑得越快浪费得越多，每个门电路翻转都产生热量，CPU 里的“编译器”（指令调度）会消耗巨量能量让计算尽快完成，但这并不等于“单位时间完成尽可能多的计算”。进入 Dark Silicon（暗硅）时代后，`P = C V² f` 成了硬约束：制程再先进，热功耗也限制了性能上限。约 1995–2005 年先进制程不断突破功耗墙、单核性能持续增长，如今则是频率墙、内存墙、I/O 墙，以及各种“税”（存储税、网络税、计算税）。

面对功耗墙，讲义给了两条路：

- **Approach I：让一条指令处理更多数据。** 调度一条指令浪费的能量大致是定数，做一次加法消耗的能量甚至远不如调度（队列操作、数据流分析、renaming），所以让一条指令多做事，调度代价就被分摊。
- **Approach II：用更多更简单的处理器。** 同等面积下处理器越简单数量越多，例子是 ARM big.LITTLE（2011）、Intel P-core/E-core。

## 2. SIMD：把调度开销摊薄

SIMD（Single Instruction, Multiple Data）把一个大操作数拆成几个小操作数：64-bit 当成 4 个 integer 做 pairwise 乘法。Intel MMX（MultiMedia eXtension）用 64-bit 的 `mm` 寄存器和 57 条指令实现 packed register 操作；寄存器越长，调度代价摊得越薄：

| 代际 | 寄存器 | 宽度 |
| --- | --- | --- |
| MMX | `%mm` | 64-bit |
| SSE | `%xmm` | 128-bit |
| AVX | `%ymm` | 256-bit |
| AVX-512 | `%zmm` | 512-bit |

同时支持更多数据类型（int8/16/32 → float32 → float64）和更多运算（三操作数模式）：shuffle `c[i] = a[b[i]]`，FMA `a * b + c` 一条指令完成。AVX-512 已经达到热密度极限。

讲义还提醒，编程里到处是“手工 SIMD”：

```c
// bitset
(arr[x / 8] >> (x % 8)) & 1
// lowbit
(x & -x) == (x & (~x + 1))

inline int popcount(uint32_t x) {
  x = (x & 0x55555555) + ((x & 0xaaaaaaaa) >> 1);
  x = (x & 0x33333333) + ((x & 0xcccccccc) >> 2);
  x = (x & 0x0f0f0f0f) + ((x & 0xf0f0f0f0) >> 4);
  x = (x & 0x00ff00ff) + ((x & 0xff00ff00) >> 8);
  x = (x & 0x0000ffff) + (x >> 16);
  return x;
}
```

但 SIMD 没完全解决问题：它仍在 CPU 里调度、参与缓存和动态流水线，和其他指令抢缓存、抢功耗。能不能让调度代价近乎归零？VLIW（Very Long Instruction Word）试图彻底消灭动态流水线、让编译器扛下所有静态调度，失败但可能因 LLM 复活；成功的路线是简化调度、横向扩展：单个大 CPU 变成多个并行小 CPU，还能更小吗？

## 3. 从游戏机到可编程 shader

Magnavox Odyssey（1972）没有声音，画面只是光点。游戏机遇到的性能问题是：CPU 无法根据“图形场景描述”完成绘制，而 `putchar(f(x, y) ? '*' : ' ')` 这类逐像素计算是 embarrassingly parallel 的。

NES（1983）的数字很能说明问题：MOS 6502 @ 1.79MHz，IPC ≈ 0.43；屏幕 256 × 240 = 61K 像素、64 色、60FPS，等于用约 10K 条指令渲染 61K 像素。做法是把场景描述成数据结构：以 8 × 8 的 tile 为基本绘制单位，Tile ROM + Tile Map（Name Tables）+ Attribute Tables，背景卷轴加动态前景（sprite）。

Sprite 是 `(x, y, tile, attr)`，256-byte Sprite RAM 存 64 个，属性字节的位含义是：

```text
76543210
||||||||
||||||++- Palette
|||+++--- Unimplemented
||+------ Priority
|+------- Flip horizontally
+-------- Flip vertically
```

PPU 是静态渲染管线：每个像素做的事完全一样——算背景颜色、算 sprite 颜色、合成（这套概念一直用到今天的 z-buffer）。这就是早期的 fixed-function pipeline GPU，每个“线程”动作完全相同：

```c
for (int row = 0; row < lines; row++) {
  #pragma omp parallel for
  for (int i = 0; i < 64; i++) {
    struct sprite *s = &SPRAM[i];
    if (s->y <= row && row < s->y + 8) { /* 绘制 sprite */ }
  }
  display_row(row);
}
```

2D 时代扩展到 texture；3D 时代扩展到 Vertex、Face、Texture、Material、Light、Camera。三角形剖分定理意味着你看到的一切都是三角形，3D 空间的各种变换（translation、camera projection）在 4D 齐次坐标下是线性的。2D 引擎模拟 3D 会出现贴图失真，因为缺少深度信息、affine 贴图在视觉上是错的。

然后是“从数据结构到编程语言”：可编程 shader。Vertex shader 可以改几何形状（水面波纹、毛发摆动），fragment/pixel shader 可以改颜色（normal mapping 在远距离观察时“骗过”光照计算）。实验 `gl-shader` 用“套娃”的方式把 GLSL shader 嵌进程序，走完整编译流程再作用到像素上。

## 4. GPGPU 与 SIMT

SC'01 的 *Fast matrix multiplies using graphics hardware* 用外积分解 `AB = ∑ A_{_,k} B_{k,_}` 把矩阵乘法伪装成图像计算，从此大家试图把物理模拟、天气预报都变成“画图”。回头一看，shader program 就是“为一大堆东西执行同一段代码”，又回到并发第一课：

### 关键代码 / 命令

```c
__device__ int *screen;

void T_kernel(int row, int col) {
  int color = f(row, col);              // 任意 C/C++ 代码
  screen[row * 1920 + col] = color;
}

for (int row = 0; row < 1080; ++row)
  for (int col = 0; col < 1920; ++col)
    spawn(T_kernel, row, col);
```

在 GPU 上启动 2,073,600 个线程，并行执行，允许访问 shared memory——恭喜，你发明了 CUDA 的编程模型。

**为什么能这么做？** 多处理器系统里每个 CPU 都有完整的取指、译码、执行单元，可以跑完全不同的程序；但这里的需求恰恰相反：每个线程执行**相同**的指令，只需要保留寄存器和运算器，共用同一个取指/译码单元，实现极致的节省。这就是 SIMT（Single Instruction, Multiple Threads）：一个“CPU”管理若干 `T_kernel`，只有一个 program counter。

难点在 shared-memory CPU 的实现。GeForce 8800（首个 CUDA GPU，G80，2006，65nm）有 128 个 core，同期 Intel 桌面 CPU 是 2C4T；它是 first GPU to support C，也是 first GPU to utilize a scalar thread processor，程序员不必手工管理向量寄存器。到 RTX 5080 已经有 10,752 个 CUDA core。

**单步执行 SIMT。** 假设 `(3,0), (3,1), …, (3,31)` 被分到同一个 core，构成一个 thread warp（32 线程）：

```c
screen[3 * 1920 + 0] = color_0;
screen[3 * 1920 + 1] = color_1;
screen[3 * 1920 + 2] = color_2;
// ...
```

`row`、`col`、`color` 都在各自独立的寄存器里，32 个连续地址的写就神奇地合成一次 128-byte store——memory coalescing。一个 Nvidia Stream Multiprocessor 可以保存多个（32 个）warp，遇到 load/store stall 就换另一个。

代价是 CUDA 程序难写：

```c
map[row * 1920 + col] = t;
map[row + col * 1080] = t;   // 等价的写法，性能可能大幅下降
```

难写意味着有收益。渲染 25600 × 25600 的 Mandelbrot：Ryzen 5 9600X 25.1s @ 65W，RTX 4060Ti（16GB）6.1s @ 42W——而且这已经是对 CUDA 不太友好的程序（不确定的 while 循环，最慢的那个线程会拖慢整个 warp）。GPU 也不擅长数据中心里的业务逻辑，它的优势在数据并行。

CUDA 版的 Mandelbrot 和原版 C 相比，`mandelbrot` 函数一行没改，只是加了 **kernel** 修饰；worker 线程被 `mandelbrot_kernel` 取代，它用 `blockIdx`、`blockDim`、`threadIdx` 算出线程对应的像素坐标。CUDA 就是另一种“启动百千万个轻量级线程”的机制。

## 自测

1. 为什么说“顺序执行只是一个精心维护的假象”？
   <details><summary>答案</summary>

   因为现代 CPU 在指令级就并行：一个周期可译码多条指令，分析数据依赖后乱序发射、按序提交；逻辑门本身也是并行的。程序员看到的“按顺序执行”是硬件维护出来的语义，实际执行可能同时进行多条无依赖指令（IPC > 1），BogoMips 和 `perf stat` 的 IPC 就是这种并行的观察窗口。

   </details>

2. 功耗墙为什么会催生 SIMD？
   <details><summary>答案</summary>

   因为 `P = C V² f`，频率不可能无限提高，单位面积能翻转的门电路有限。而调度一条指令的开销（队列、数据流分析、renaming）与它处理多少数据关系不大，所以让一条指令一次处理 4 个或 16 个数据元素，就把这部分固定开销摊薄，提升了 performance/watt。

   </details>

3. NES 只有 1.79MHz、IPC ≈ 0.43，怎么在 60FPS 下画 61K 像素？
   <details><summary>答案</summary>

   它不逐像素用软件算，而是把场景描述成数据结构，由 PPU 的固定功能管线完成：8×8 的 tile 来自 Tile ROM，用 Tile Map 和 Attribute Table 决定摆放与调色板，sprite 用 256-byte Sprite RAM（64 个）描述位置和翻转/优先级，PPU 每行扫描时把背景和 sprite 合成。CPU 只需更新这张“场景描述”，而不是自己画每个像素。

   </details>

4. SIMT 与 SIMD 的相同点和不同点是什么？
   <details><summary>答案</summary>

   相同点：都是一个指令流作用到多个数据/执行单元上，共用取指译码，靠“一次调度做多份活”省开销。不同点：SIMD 是同一线程内的向量寄存器（`%xmm`/`%ymm`），程序员或编译器显式打包数据；SIMT 是多个线程各有自己的寄存器和 PC 语义，硬件把 warp 内 32 个线程的同一指令一起发射，线程可以走不同分支但会被串行化（分支发散）。

   </details>

5. 为什么 `map[row * 1920 + col]` 和 `map[row + col * 1080]` 等价却性能差很多？
   <details><summary>答案</summary>

   因为前者在 warp 内是连续的：相邻线程的 `col` 递增，地址连续，硬件可以合并成一次 128-byte 的 store（memory coalescing）。后者是列优先布局，warp 内相邻线程地址相隔 1080 个元素，每次访问落在不同的 cache line，只能拆成多次访存，带宽利用率大幅下降。

   </details>

## 与实验 / 前后讲的关系

- 18 讲讲并行算法与数据结构，19 讲讲轻量执行流，本讲把执行单元压到 SIMT：一个取指单元带 32 个线程，是“最小”的并行线程模型。
- 与 lab：本讲对应 M6。把计算图切给大量同构的执行单元时，warp 内地址连续（coalescing）、避免分支发散、减少共享内存 bank 冲突，就是本讲 SIMT 模型直接给出的性能约束。
- 讲义的收尾是历史视角：需求驱动技术革新，CPU → 领域加速器 → GPGPU；CUDA 没有在科学计算领域掀起革命，却引领了人工智能时代。
- 讲义没有指定阅读章节；CUDA 编程模型可查 NVIDIA 的 *CUDA C Programming Guide*。