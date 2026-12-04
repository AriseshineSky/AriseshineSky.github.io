# 21 · 一个 Token 的旅程

**一句话：** 顺着一次 LLM 请求走完整个计算机系统栈，看课程里每个抽象落在哪一层。

> 视频：[21 - 一个 Token 的旅程](https://www.bilibili.com/video/BV1zS5R6tEWZ/)
> 讲义：[lect21.md](https://jyywiki.cn/OS/2026/lect21.md)
> 专栏：[jyy 操作系统原理 2026](/learning/jyy-os/)

## TL;DR

- 并发部分收尾：从 `spawn(T_worker)` 与 join 的计算图模型出发，异构任务靠协程、goroutine、Promise，同构短任务靠 SIMD/SIMT。
- 一次 LLM 请求在用户侧只是 `curl` 一个 HTTPS endpoint，背后依次是 DNS 解析、逐跳转发、负载均衡、业务节点鉴权计费。
- 数据中心按 CAP 定理必须在一致性、可用性、分区容忍之间取舍，UNIX 的 `open/read/write` 是“把数据带到计算”，分布式系统要反过来“把计算带到数据”。
- 推理的本质是从一个学到的函数里采样，核心是 attention 的 `Q·K` 与 `V` 加权，落到硬件就是矩阵乘法，和 `mandelbrot()` 一样可以用 SIMT 展开。
- 生成 token 分两步：Prefill 算出并缓存每层的 K/V（KV Cache），Decode 读完整 KV Cache 再产出下一个 token，因此显存带宽和容量决定了长上下文的成本。

## 1. 用户的视角：一次 `curl`

课堂用一个最小的 Python 客户端发起请求，再用 `strace` 拆开它：建立连接、发送 HTTP request、等待数据。官方文档里的原始调用是这样的：

```bash
curl https://api.deepseek.com/chat/completions \
  -H "Content-Type: application/json" \
  -H "Authorization: Bearer ${DEEPSEEK_API_KEY}" \
  -d '{
    "model": "deepseek-v4-flash",
    "messages": [{"role": "user", "content": "Hooo."}],
    "stream": true
  }'
```

返回的是 `text/event-stream`，即 server-sent events：服务端每算出一个 chunk 就推一行 `data: {...}`，最后一行为 `data: [DONE]`。`"stream": true` 决定了响应不是一次性算完再发，而是边算边发——这一条就串起了后面的 Prefill/Decode 模型，也解释了为什么用户感觉 token 是一个一个“蹦”出来的。

## 2. 数据怎么到达另一台机器

**第一步：DNS 解析。** `dig api.deepseek.com +short` 把域名变成 IP。这一步就已经在做负载均衡了：同一个域名解析出多个地址，客户端挑一个连。

**第二步：逐跳转发（packet forwarding）。** 你的机器 → 路由器 → ISP → … → 数据中心 → 服务器。默认网关（gateway）的语义是“不知道往哪走就往这扔”。`traceroute` 通过操纵 TTL 让沿途路由器产生 ICMP Time Exceeded，从而把路径一段段打印出来。讲义给的量级：局域网 <1ms，同城 <5ms，跨国 ~200ms——这 200ms 就是后面分布式系统要对付的延迟税。

到了数据中心，第一台机器很大概率是 Load Balancer，再转发到真正的业务节点。`curl -i` 能看到响应头里的 `server:` 字段区分服务：

```text
HTTP/2 200
server: openresty
content-type: text/event-stream
cache-control: no-cache
connection: keep-alive
```

`api.deepseek.com` 的 `server` 是 `openresty`，`www.deepseek.com` 是 `tencent-cos`——同一个公司的两个服务，背后是两套完全不同的基础设施。

## 3. 数据中心里的并发与 CAP

业务节点收到请求后，麻烦才真正开始：服务端要鉴权、计费、审计，后面还连着数据库、缓存、消息队列。这些都建立在课程前半段学的系统调用和并发编程之上，“把做过的实验拼起来，就是一个非常完整的 Computer Systems 的图景”。

讲义引 CISCO 的定义：数据中心是“a network of computing and storage resources that enable the delivery of *shared* applications and data”。上半场是应用后端（Yahoo! 静态页 → Web 2.0 → 移动互联网），下半场是 AI 推理：DeepSeekV4 Flash 是 284B-A13B，Pro 是 1.6T-A49B，A 后面是每 token 激活的参数，还不含 attention 成本。

并发在这层的形态：

- **C10K 问题**（Dan Kegel, 1999）：“It's time for web servers to handle ten thousand clients simultaneously”。天真的写法是每来一个请求就 `pthread_create`，软件写得不好就撑不住。它催生了 epoll、Nginx、事件驱动架构，以及 goroutine 这类并发模型。
- **C10M**（千万级）就必须走向分布式系统，参考 Google 2003 年的三件套。
- **吞吐与尾延迟**：QPS 之外 P99/P999 latency 同样关键，一次 fully locked hash table resize 就能造成线上事故。
- **DoS 与可靠性**：数千个请求同时到达等同于一次压力测试，还要 99.9999% 可用性和绝对的数据正确性。

CAP 定理说一致性（Consistency）、可用性（Availability）、分区容忍（Partition tolerance）不可兼得。具体到 LLM 请求：要按 key 反查账号做鉴权和计费（类似点赞/收藏），要写日志做审计和 429 Rate Limit；同一个 key 可以被多台机器同时使用，用户还能随时 disable——立刻撞上 CAP 的墙。课上的对照很直接：`mymalloc` 那套并发编程里已经吃过锁的苦，而分布式的锁开销从 ns 级涨到 ms 级，还有非确定的 delay/crash。

出路是重设接口而不是硬扛：

| | UNIX | 分布式系统 |
| --- | --- | --- |
| 数据与计算 | 管道流式处理，把数据带到计算 | 把计算分发到机器/线程 |
| 容错 | 假设机器和程序可靠 | 必须支持网络延迟与重算 |

于是有 GFS（数据依然是文件/byte array）、BigTable（文件上的 key-value 库，解决 CRUD/OLTP）、MapReduce（限制计算为能 scale out 的形式，解决后台索引/OLAP），以及最贴近今天写法的一层：**FaaS（Function as a Service）**。它的本质是“足够好的存储系统 + 描述数据上的计算图”，和 Promise 的答案一样；因为允许重试，大部分函数要实现幂等（idempotence）。

### 关键代码 / 命令

```js
const dynamo = new AWS.DynamoDB.DocumentClient();
exports.handler = async (event) => {
  const apiKey = event.headers['Authorization']?.replace('Bearer ', '');
  const user = await dynamo.send(new GetCommand({
    TableName: 'APIKeys', Key: { apiKey },
  })).Item;
  if (!user || user.disabled) return { statusCode: 401, body: '...' };
  return { statusCode: 200, body: do_llm_inference(...) };  // 就剩下它了
};
```

## 4. 从 Token 到 Tensor：SIMT 上的矩阵乘法

`do_llm_inference()` 做的是 next-token prediction：从一个“学到的”函数里采样。它是非常大的计算图，但存在一个很短的 generator（讲义指向 `gpt.c`）——这正是 Sutton 的 The Bitter Lesson：能随算力扩展的通用方法最终胜出。

计算图里的运算就是 attention。讲义的说法很好记：每一层 Transformer head 都是“一本书”，Q 是“我在找什么”（需要补全的句子），K 是书的目录（我有什么），V 是书的内容（具体内容，连这也是学出来的）。“看书”之后生成短时记忆，不必再看完整 context，直接经全连接层重写记忆。

实现上，把 `llm.c` 的 `attention_forward`、`matmul_forward` 拉出来看，“是不是和 `mandelbrot()` 很像”——同一段 kernel 作用到成千上万个输出元素：

```c
void matmul_forward(float* out, ..., int B, int T, int C, int OC) {
  int sqrt_block_size = 16;
  dim3 gridDim(CEIL_DIV(B * T, 8 * sqrt_block_size),
               CEIL_DIV(OC, 8 * sqrt_block_size));
  dim3 blockDim(sqrt_block_size, sqrt_block_size);
  matmul_forward_kernel4<<<gridDim, blockDim>>>(out, inp, weight, bias, C, OC);
  cudaCheck(cudaGetLastError());
}
```

`<<< >>>` 的语义：把参数发送到 GPU，GPU 开始执行，CPU 立即返回；GPU 内部按顺序执行所有 kernel。要再压榨性能，可以把 SIMD 引入 PTX（Tensor Core 的混合精度 FMA：`D (m×n) += A (m×k) × B (k×n)`），但真正的难题不是寻址指令，而是**内存移动与布局优化**：多维寻址、稀疏搬运、跨步访问、异步同步、布局转换、内存管理（`cp.async.bulk.tensor` 支持稀疏拷贝、zero-overhead 转置）。

## 5. Prefill、Decode 与旅程终点

生成一个 token 要做两件事：

- **Prefill**：对全部输入算出每一层的 attention “书库”，也就是 K 和 V，存进 KV Cache。
- **Decode**：读完整 KV Cache，取出 K/V，用当前 Q 算短时记忆，生成下一个 token，再把新的 K/V 追加进缓存。

所以同一个 prompt 的第二次生成并不重算前缀；而 context 变成 1M 之后，KV Cache 的容量和带宽就是瓶颈。讲义也提到 GPT2-XL（1.5B）1k context 这种规模“问题几乎解决了”，而 1.6T、1M context 是极难的工程问题：full attention 是 O(n²)，要 sparsify、low-rank、各种并行切分——TP（Tensor Parallelism）、PP（Pipeline Parallelism）、EP（Expert Parallelism）。

token 回来以后只是一**个整数**。后端继续干活：审计（模型经常生成到一半闭嘴）、记账（通常先 append 到 log，再延迟更新到 dashboard），最后拼成 JSONL 的 event-stream 原路返回：

```text
data: {"id":"8fd70919-...","object":"chat.completion.chunk","created":1778726742,
       "model":"deepseek-v4-flash","choices":[{"index":0,
       "delta":{"role":"assistant","content":null,"reasoning_content":""},
       "finish_reason":null}]}
```

旅程的训诫：Token 穿过的是整个系统栈，浏览器 HTTP → 数据中心负载均衡 → API 网关 → 分布式存储 → GPU 矩阵乘法。课堂不教具体技术，教的是在理解技术的过程中提炼出自己的“还原方法论”。

## 自测

1. `"stream": true` 在系统层面意味着什么？它和 KV Cache 是什么关系？
   <details><summary>答案</summary>

   stream 让服务端每产出一个 token 就发一个 SSE chunk（`data: {...}`），而不是攒完整个响应再返回，所以响应头是 `text/event-stream`。KV Cache 与是否 stream 无关：Prefill 把每层的 K/V 存下来，后续 Decode 复用，避免对相同前缀重算 O(n²) 的 attention。不 stream 只是把 chunk 攒起来一次性发，KV Cache 照样要用。

   </details>

2. 为什么 UNIX 的“把数据带到计算”在数据中心里行不通？
   <details><summary>答案</summary>

   因为数据和计算分布在成千上万台机器上，把 PB 级数据搬到计算节点会产生无法接受的网络开销和延迟。分布式系统反过来“把计算带到数据”：GFS 存 byte array，BigTable 在文件上做 CRUD，MapReduce 把计算限制成能 scale out 的形式，FaaS 则让函数跑到数据附近，并且靠幂等性支持重试。

   </details>

3. CAP 定理在 LLM API 的鉴权上具体卡在哪一步？
   <details><summary>答案</summary>

   一个 API key 可以被多台机器同时使用，用户还能随时 disable，于是“每个请求都要确认 key 有效”和“服务必须时刻可用”“网络分区随时发生”三者冲突。要么做跨机强同步（牺牲可用性/延迟），要么接受短暂的不一致（牺牲一致性）。讲义点出分布式锁从 ns 级涨到 ms 级，还有非确定的 delay/crash，这比 `mymalloc` 的并发问题更难。

   </details>

4. Prefill 和 Decode 分别做了什么？为什么长 context 时后者更贵？
   <details><summary>答案</summary>

   Prefill 处理整个输入 sequence，逐层算出 K 和 V 并写进 KV Cache。Decode 每步只处理一个新 token，但要把完整 KV Cache 读一遍来算 attention。context 越长，KV Cache 越大，Decode 的每步访存量越大、可并行的 batch 越小，所以显存容量和带宽成为瓶颈——这也是 O(n²) full attention 需要 sparsify、low-rank 的原因。

   </details>

5. 讲义说 attention 的 kernel“和 `mandelbrot()` 很像”，指什么？
   <details><summary>答案</summary>

   都是一种“同一段代码作用于大量互不依赖的输出元素”的结构：`mandelbrot()` 为每个像素算迭代，`matmul_forward` 为每个输出元素算一次内积。因此可以用 spawn 线程、SIMD 或 SIMT（`<<<gridDim, blockDim>>>`）任意一种并行化。当然要拿到极致性能不容易，瓶颈在内存布局和搬运，而不是指令数。

   </details>

## 与实验 / 前后讲的关系

- 本讲是并发编程部分的收尾：13–20 讲从多处理器、互斥、条件变量、信号量、并发 bug、并行数据结构、协程异步一路走到 SIMT，本讲把它们全部放进“一次 LLM 请求”这一个场景里。
- 映射表里本讲没有指定 lab。如果要动手复现讲义的观察，最小实验是 `strace -f` 一个 curl 或 Python requests 客户端，看 `connect`/`send`/`recv` 的时序，再 `dig` + `traceroute` 看域名解析与逐跳路径。
- 后续 22–27 讲回到单机：设备、存储、文件系统。本讲提到的“足够好的存储系统”就是 26 讲文件系统实现和 27 讲数据库系统要展开的内容。
- 讲义没有给本讲的阅读材料；attention 的原始论文是 *Attention Is All You Need*，硬件部分可参考 PTX ISA 文档中 Tensor Core 一节。