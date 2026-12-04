# 22 · 输入/输出设备原理

**一句话：** 设备不过是总线上一组约定好功能的寄存器，操作系统把它包装成实现了 `file_operations` 的文件。

> 视频：[22 - 输入输出设备和驱动](https://www.bilibili.com/video/BV1dYLq6gE8W/)
> 讲义：[lect22.md](https://jyywiki.cn/OS/2026/lect22.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 设备 = 一组寄存器加几条握手信号线，用地址译码器（address decoder）挂到总线上，CPU 用 `in`/`out`/MMIO 指令直接读写。
- 极简设备是 GPIO（`/dev` 之外直接读写电平），复杂设备从 UART、8042 键盘控制器、ATA 磁盘控制器一直到 Canonical Device Model 的全部变体。
- DMA 是一个“只会 memcpy 的协处理器”：它替 CPU 搬运内存与 I/O 端口之间的数据；GPU/NPU 是同一条思路的异构加速器。
- PCIe 6.0 x16 带宽 128GB/s、单槽 75W 供电、自带 DMA 和消息中断；CXL 3.0 允许设备直接共享内存，内存层级因此改变。
- 程序不直接碰寄存器：Linux 要求驱动实现 `struct file_operations`，把 `read`/`write`/`mmap` 翻译成设备能懂的字节；设备的“非数据”功能全部走 `ioctl`。

## 1. 设备：计算与物理世界的桥梁

前面几讲讲的是 CPU、内存这些“看不见”的部分，这一讲回到你实际“看到”的计算机。讲义的定义：I/O 设备 = 一个能与 CPU 交换数据的接口/控制器，让计算机**感知外部状态**（眼睛、耳朵）和**对外实施动作**（手）。它的物理实现就是“几组约定好功能的线”，即寄存器；通过握手信号从线上读出或写入数据。

把这些寄存器“赋予”一个内存地址，就得到 Canonical Device Model：CPU 可以用指令（`in`/`out` 的 port I/O，或 MMIO 的普通 load/store）和设备交换数据，“是的，就这么简单”；设备也可以向 CPU 发中断——中断这部分实现在操作系统内部。

## 2. 简单设备：从 GPIO 到 ATA 磁盘

**GPIO（General Purpose Input/Output）** 是最简模型：Memory-mapped I/O 直接读写电平信号（Logic 1 = 3.3V）。理论上“实现核弹发射只需要一根线”，树莓派的点灯就是这么做的。这也说明计算机上任何 I/O 设备都能被程序直接控制，只是通常不推荐。

**UART（串口）**：Universal Asynchronous Receiver/Transmitter，PC 上叫 COM1，映射为 `/dev/ttyS0`，可以接真正的终端。它只剩读一个寄存器和写一个寄存器：

```c
#define COM1 0x3f8

static int uart_init() {
  outb(COM1 + 2, 0);          // 控制器相关细节
  outb(COM1 + 3, 0x80);       // 打开 DLAB
  outb(COM1 + 0, 115200 / 9600);
  // ...
}

static void uart_tx(AM_UART_TX_T *send) { outb(COM1, send->data); }

static void uart_rx(AM_UART_RX_T *recv) {
  recv->data = (inb(COM1 + 5) & 0x1) ? inb(COM1) : -1;  // 读寄存器
}
```

**键盘控制器**：IBM PC/AT 的 8042 PS/2 控制器，6 根线（Data、Clock、VCC、GND、两根预留），映射到 port `0x60`（data）和 `0x64`（status/command）。命令 `0xED` 控制 LED，`0xF3` 设置重复速度和重复延迟。要注意“设备协议”就是这些命令码，内核和 BIOS 都在用同一套。

**磁盘控制器**：ATA（Advanced Technology Attachment），IDE 接口的 40pin 数据线加 4pin 电源，primary 端口 `0x1f0`–`0x1f7`，secondary 是 `0x170`–`0x177`。读一个扇区就是把 LBA 拆成四个 8 位塞进寄存器，再发命令 `0x20`，最后用 `in_long` 从数据端口搬运：

### 关键代码 / 命令

```c
void readsect(void *dst, int sect) {
  waitdisk();
  out_byte(0x1f2, 1);                        // sector count = 1
  out_byte(0x1f3, sect);                     // sector
  out_byte(0x1f4, sect >> 8);                // cylinder (low)
  out_byte(0x1f5, sect >> 16);               // cylinder (high)
  out_byte(0x1f6, (sect >> 24) | 0xe0);      // drive
  out_byte(0x1f7, 0x20);                     // command: read
  waitdisk();
  for (int i = 0; i < SECTSIZE / 4; i++)
    ((uint32_t *)dst)[i] = in_long(0x1f0);   // 数据端口
}
```

## 3. 更有趣的设备：打印机与摄像头

**打印机**吃的是页面描述语言。PostScript 是 Adobe 在 1980 年代初做的 PDL，“类似于汇编语言”，常用 latex 这类“编译器”生成，PDF 是它的改进版；它的模型是图形状态机：路径构造、路径着色、文本渲染、外部对象。PCL 则是光栅命令流，一段典型的 PCL 直接指定分辨率、开始光栅、设定宽度、压缩模式、发数据：

```text
<ESC>*t300R      // Set resolution to 300 DPI
<ESC>*r1A        // Start raster graphics
<ESC>*b100W      // Set width of raster data (100 bytes)
<ESC>*b0M        // Compression mode 0 = uncompressed
<ESC>*b100V      // Send 100 bytes of raster data
<binary raster data>
<ESC>*rB         // End raster graphics
```

所以“打印机 = 汇编语言解释器”。历史上还有 lp/lpr（Line Printer Daemon）和现在的 IPP（AirPrint）。

**摄像头**：你买到的几乎都是“免驱”的，要感谢 UVC（USB Video Class）。它是一个标准化协议：枚举设备 → 协商格式/分辨率/帧率 → 传输开始 → 逐帧读取 MJPEG/H.264。本质仍然是交换字节流，还是 canonical device model。UVC 也衍生出一堆产品：行车记录仪、显微镜、内窥镜、平板扫描仪、眼球鼠标。Linux 侧把它抽象成 V4L2 与 `/dev/videoX`，用 `ioctl` 查询格式、设帧率、申请缓冲区，用 `mmap` 拿帧。

## 4. DMA、总线与加速器

如果允许设备访问**计算机内的资源**，边界就被打破了。**DMA（Direct Memory Access）** 是一个专门执行 memcpy 的协处理器：早期的“多处理器系统”，只能跑 hard-wired 程序，但能和 I/O 端口通信，于是大幅解放 CPU。讲义用一段循环描述 i8237 的行为：

```c
void T_i8237() {
  while (1) {
    for (int i = 0; i < 4; i++) {              // 4 个通道
      struct channel_t *ch = &channels[i];
      if (ch->count-- > 0) {
        if (ch->mode == READ) ch->io = ch->mem[ch->addr++];
        else                  ch->mem[ch->addr++] = ch->io;
        break;                                  // 固定优先级
      }
    }
  }
}
```

**GPU/NPU** 是同一模型的延伸。GPU 看起来像“一台完整的计算机”（能执行 `<<< >>>` 里的 kernel），但代码和数据都由 CPU 送过去（`cudaMalloc`、`cudaMemcpy`），搬数据靠 DMA，控制指令走 canonical device model。NPU 也一样，按 `snpe->execute(inputMap, outputMap)` 这种形状调用。

**总线**提供设备的注册和转发：把收到的总线地址和数据转发到相应设备。历史上的 ISA（IBM PC/AT）、Apple II 的 50-pin slot 都是为了“无穷无尽的 I/O 设备”。port I/O 的端口号其实就是总线上的地址——IBM PC 的 CPU 眼里只有一个 I/O 设备。USB 的热插拔即插即用是这段历史的著名名场面（Windows 98 装扫描仪）。

今天拿到“CPU 直连”待遇的是 PCIe：PC 上 CPU 负责内存一致性，ARM SoC 上内存和 PCIe 都挂高速总线。PCIe 6.0 x16 带宽 128GB/s（够喂 800Gbps 网卡），自带 DMA、能发消息中断（MSI），接口供 75W 电（所以显卡要 6-pin/8-pin 额外供电）。FPGA、显卡、网卡、NVMe、USB Bridge 都直插 PCIe，`lspci` 能看全。再往上 CXL（Compute Express Link）复用 PCIe 物理层，提供 CXL.io / CXL.cache / CXL.memory，3.0 允许设备直接共享内存——“设备”可以是 GPU、NPU，甚至另一台计算机上的内存，这就是 disaggregated datacenter。

## 5. 程序视角：`file_operations` 和 `ioctl`

操作系统设计者的立场：程序不该直接访问总线和设备寄存器——访问就共享，共享就要同步，同步就有 bug。而 CPU 和内存本身也是“I/O 设备”（取指令、写内存、load/store）；既然 CPU/内存能虚拟化，设备也能。

于是有了 everything is a file：`struct file_operations` 定义设备虚拟化之后的接口。

```c
struct file_operations {
  struct module *owner;
  loff_t (*llseek)(struct file *, loff_t, int);
  ssize_t (*read)(struct file *, char __user *, size_t, loff_t *);
  ssize_t (*write)(struct file *, const char __user *, size_t, loff_t *);
  // ...
};
```

对无法虚拟化的设备（例如 GPIO）就直接暴露寄存器；能虚拟化的就“二次开发”，把系统调用翻译成设备听得懂的数据，那只是普通内核代码。比如给 canonical device 加 `mmap`，Linux 的 `/dev/null`、`/dev/ptmx` 都是这么实现的，我们也可以自己写一个（讲义给了 launcher 这个设备驱动示例）。

设备不只是数据，还有**配置**：打印机的卡纸/清洁/自动装订、键盘的跑马灯和宏、磁盘的健康状况和缓存控制。这些全归 `ioctl`：

> The ioctl() system call manipulates the underlying device parameters of special files. ... The argument fd must be an open file descriptor.

它的参数、返回值和语义完全取决于驱动，是一层不断堆叠的复杂性：设备的复杂性无法降低（“就是有那么多功能”），UNIX 的负担就是这些 hidden specifications，procfs 就是例子。磁盘、终端、网卡、GPU 都靠它；KVM 通过 `/dev/kvm` 的 `ioctl` 让你在用户态跑一段代码直到 VM Exit。

GPU 是最典型的组合：`mmap` 把显存交给驱动，`ioctl` 提交命令（doorbell）。Linux 的 DRM 内核模块 → libdrm（封装 ioctl）→ Mesa（用户态 OpenGL/Vulkan）→ 应用，一层层把 ioctl 包起来。

## 自测

1. Canonical Device Model 里“设备”到底是什么？CPU 用什么方式访问它？
   <details><summary>答案</summary>

   是一组有约定功能的寄存器，通过地址译码器（address decoder）映射到总线上。CPU 可以用 port I/O（x86 的 `in`/`out`）或 MMIO（把寄存器映射进物理地址空间，用普通 load/store）读写；设备通过握手信号交换数据，并可向 CPU 发中断。

   </details>

2. `readsect` 为什么要先 `out_byte(0x1f2, 1)` 再写 LBA 的四个字节，最后才写命令 `0x1f7`？
   <details><summary>答案</summary>

   因为 ATA 是命令/参数寄存器模型：先填参数（扇区数、LBA 低中高、drive/head），最后写命令寄存器触发执行，设备才会去总线上认领这个请求并把数据放到数据端口 `0x1f0`。`waitdisk()` 轮询状态寄存器，等设备准备好再 `in_long` 搬数据。

   </details>

3. DMA 与“CPU 自己用 `in`/`out` 搬数据”相比，省的是什么？
   <details><summary>答案</summary>

   省的是 CPU 的指令周期。DMA 控制器自己遍历通道、在内存和 I/O 端口之间搬运，CPU 只需配置起始地址和长度然后继续算。代价是总线竞争和一致性（cache 中可能是旧数据），所以 DMA 前后需要同步。GPU/NPU 用的还是这套机制：`cudaMemcpy` 最终落到 DMA。

   </details>

4. 为什么操作系统要求驱动实现 `file_operations`，而不是让应用直接读端口？
   <details><summary>答案</summary>

   直接访问意味着共享，共享需要同步，同步引入 bug 和权限问题（任何进程都能写磁盘控制器）。`file_operations` 把设备变成“文件”：`read`/`write`/`llseek`/`mmap` 有统一语义，权限、命名空间、并发控制都能在 VFS 层统一处理。无法虚拟化的设备（如 GPIO）才退化到直接暴露寄存器。

   </details>

5. `ioctl` 为什么不能像 `read`/`write` 一样标准化？
   <details><summary>答案</summary>

   因为设备的配置项是设备特有的：打印机的装订、键盘的重复速率、磁盘的缓存策略互不相干，无法用统一的字节流语义表达。`ioctl(fd, request, ...)` 的 request 编码由各驱动定义，返回值也随设备而变，所以它天然是“每个设备一套 ABI”，这是 UNIX 抽象留下的负担。

   </details>

## 与实验 / 前后讲的关系

- 07 讲说“文件描述符是指向操作系统对象的指针”，讲了 everything is a file；本讲把“对象”展开成真实的设备模型。08 讲的终端、09/10 讲的 libc 缓冲，都建立在 tty 的 `ioctl` 之上。
- 与 lab：本讲对应 M7。AbstractMachine 的 ioe（I/O extension）就是 canonical device model 的封装：`io_read`/`io_write` 按设备寄存器偏移读写，串口、定时器、中断控制器、磁盘都按这个模型接入，M7 的难点正是把中断、DMA 与设备寄存器的时序对上。
- 下一讲 23 讲把存储设备单独拎出来：ATA 只是最底层的一层，块设备的抽象和 Flash 的 FTL 才是持久化的起点。
- 讲义指定的阅读材料是 OSTEP 第 36 章 I/O Devices。