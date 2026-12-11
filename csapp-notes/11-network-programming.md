# 11 · 网络编程：socket 就是文件描述符

**一句话：** 网络程序是两个进程通过一条 TCP 连接互发字节；客户端 `socket` + `connect`，服务器 `socket` + `bind` + `listen` + `accept`，拿回来的都是文件描述符，剩下的读写交给第 10 章的 RIO，真正容易错的是字节序、地址结构和 HTTP 这层文本约定。

> 教材：CS:APP3e 第 11 章 Network Programming（11.1–11.7）
> 讲义：[`21-netprog1.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/21-netprog1.pdf) [`22-netprog2.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/22-netprog2.pdf)（第 21–22 讲，2015-11-10 / 2015-11-12）
> 视频：[15-213 Fall 2015 录像](https://scs.hosted.panopto.com/Panopto/Pages/Sessions/List.aspx#folderID=%22b96d90ae-9871-4fae-91e2-b1627b43e25e%22)
> 专栏：[CS:APP 双语笔记](/learning/csapp/)
> LAB：[Proxy Lab](https://csapp.cs.cmu.edu/3e/proxylab.pdf)

## TL;DR

- 一条连接由四元组唯一确定：(客户端 IP:临时端口, 服务器 IP:知名端口)；讲义给的例子是 `(128.2.194.242:51213, 208.216.181.15:80)`，端口是 16 位，`/etc/services` 里 7/echo、22/ssh、25/smtp、80/http
- IP 地址是 32 位，内存里**永远**是网络字节序（大端）；x86-64 是小端，所以端口要 `htons`、地址要 `htonl`，漏掉就得到一个连不上的地址
- 服务器调用顺序是 `socket → bind → listen → accept`，客户端是 `socket → connect`；`accept` 每次返回一个**新的**已连接描述符，`listenfd` 整个生命周期只有一个
- `getaddrinfo` 返回一条 `addrinfo` 链表，每项自带 `socket` 的三个参数和 `connect`/`bind` 的两个参数：客户端遍历到 `connect` 成功，服务器遍历到 `bind` 成功
- HTTP/1.0 一次事务一个连接，响应体长度靠 `Content-Length` 或"读到 EOF"判断；HTTP/1.1 加了持久连接、必需的 `Host` 头和 `chunked` 编码
- Proxy Lab 是三件事叠起来：解析请求行并转发、并发（每连接一线程或 `select`）、LRU 缓存（总上限 1 MiB、单对象上限 100 KiB，且必须允许多个线程同时读）

<details markdown="1">
<summary>English</summary>

- A connection is uniquely identified by a 4-tuple: (client IP:ephemeral port, server IP:well-known port); the lecture's example is `(128.2.194.242:51213, 208.216.181.15:80)`, ports are 16 bits, and `/etc/services` maps 7/echo, 22/ssh, 25/smtp, 80/http
- An IP address is 32 bits and **always** sits in memory in network byte order (big-endian); x86-64 is little-endian, so ports need `htons` and addresses need `htonl` — skip it and you get an address that cannot connect
- The server calls `socket → bind → listen → accept`, the client calls `socket → connect`; `accept` returns a **new** connected descriptor each time, while `listenfd` exists only once for the server's lifetime
- `getaddrinfo` returns a linked list of `addrinfo`, each item carrying the three `socket` arguments plus the two `connect`/`bind` arguments: clients walk until `connect` succeeds, servers until `bind` succeeds
- HTTP/1.0 uses one connection per transaction and the body length comes from `Content-Length` or from "read until EOF"; HTTP/1.1 adds persistent connections, a mandatory `Host` header, and `chunked` encoding
- Proxy Lab stacks three things: parse and forward the request line, concurrency (one thread per connection or `select`), and an LRU cache (1 MiB total, 100 KiB per object, with concurrent readers required)

</details>

## 1. 客户端-服务器模型（11.1）

几乎所有网络应用都长成同一个形状：**服务器进程管理某种资源，被动地被客户端的请求激活**；客户端发起请求，服务器替它操作资源，然后把结果发回来。讲义用自动售货机打比方——机器守着货，你投币（请求），它出货（响应）。四个步骤固定：客户端发请求、服务器处理、服务器回响应、客户端处理响应。

要点是"客户端/服务器"说的是**角色不是机器**：两边都是进程，可以跑在同一台主机上（`localhost` 就是这种情形），也可以隔着半个地球。区别只在谁先开口：客户端调 `connect`，服务器 `bind` + `listen` 之后阻塞在 `accept`。

所以写服务器的骨架永远是同一个循环：`accept` 拿一个连接 → 读请求 → 写响应 → `close`，然后回到 `accept`。

<details markdown="1">
<summary>English</summary>

Almost every network application has the same shape: **a server process manages some resource and is activated by client requests**; a client asks, the server manipulates the resource on its behalf, and sends the result back. The lecture uses the vending machine analogy — the machine holds the goods, you insert a coin (request), it dispenses (response). Four steps are fixed: the client sends a request, the server handles it, the server sends a response, the client handles the response.

The point is that "client/server" names **roles, not machines**: both are processes, they may run on the same host (`localhost` is exactly this case) or half a world apart. The only difference is who speaks first: the client calls `connect`, the server calls `bind` + `listen` and then blocks in `accept`.

So the skeleton of a server is always the same loop: `accept` a connection → read the request → write the response → `close`, then back to `accept`.

</details>

## 2. 从以太网段到 internet（11.2）

网络是按地理范围分层的盒子和线：SAN 覆盖机房，LAN 覆盖一栋楼或一个校园（最典型的例子是 Ethernet），WAN 覆盖国家或世界。讲义没有按 OSI 七层模型讲，而是从最小的以太网段一层层往上搭：

**Ethernet 段**是最低层：几台主机用双绞线接到一个 hub 上，hub 把每个端口收到的每个 bit 老老实实复制到其他所有端口，所以**每台主机都能看到每一个 bit**。每块适配器有一个唯一的 48 位 MAC 地址（例如 `00:16:ea:e3:54:e6`），主机之间以**帧**为单位发比特。讲义顺带注明：hub 正在退场，bridge/switch 便宜到可以替代它。

**桥接段**用 bridge 把多个段连起来（跨建筑或校园）。bridge 会学习哪些主机在哪个端口后面，然后**有选择地**转发帧，而不是无脑复制。

**internet** 是"网络的网络"：互不兼容的 LAN（Ethernet、Fibre Channel、802.11、T1、DSL）由路由器连起来。它没有固定拓扑，容量参差不齐，包靠一跳一跳地穿过不同网络，**不同包可能走不同路径**。

让这一切可行的是**协议**：一套主机和路由器都遵守的规则。它提供两样东西——统一的地址格式（每台主机至少一个唯一地址）和标准的传输单元（packet = header + payload，header 里放长度、源地址、目的地址）。跨网传输靠**封装**：发送方每过一层加一个头，接收方每出一层去掉一个头（internet packet 头 PH、帧头 FH）。

讲义明确跳过了四件事：不同网络的最大帧长（分段）、路由器怎么知道往哪转发、拓扑变化怎么通知、丢包怎么办——那是计算机网络课的内容，不是这本课的范围。

<details markdown="1">
<summary>English</summary>

Networks are layered boxes and wires organized by geography: a SAN spans a machine room, a LAN a building or campus (Ethernet is the prominent example), a WAN a country or the world. The lecture does not use the OSI seven-layer model; it builds upward from the smallest piece, an Ethernet segment:

An **Ethernet segment** is the bottom layer: hosts connect by twisted pairs to a hub, and the hub slavishly copies every bit from each port to every other port, so **every host sees every bit**. Each adapter has a unique 48-bit MAC address (e.g. `00:16:ea:e3:54:e6`), and hosts send bits in units called frames. The lecture notes that hubs are on their way out — bridges/switches got cheap enough to replace them.

A **bridged segment** joins several segments with bridges (spanning a building or campus). Bridges learn which hosts are reachable from which ports and then copy frames **selectively** instead of blindly.

An **internet** is a network of networks: incompatible LANs (Ethernet, Fibre Channel, 802.11, T1, DSL) joined by routers. It has no particular topology and wildly uneven capacities; packets hop from network to network, and **different packets may take different routes**.

What makes this work is a **protocol**: a set of rules obeyed by hosts and routers alike. It provides two things — a uniform naming scheme (every host gets at least one unique address) and a standard transfer unit (a packet = header + payload, where the header carries size, source and destination). Crossing networks relies on **encapsulation**: the sender prepends a header per layer, the receiver strips one per layer (PH for the internet packet header, FH for the frame header).

The lecture explicitly glosses over four questions: differing maximum frame sizes (segmentation), how routers know where to forward, how topology changes are announced, and what happens when packets are lost — that is computer networking's territory, not this course's.

</details>

## 3. 全球 IP 因特网（11.3）

程序员眼里的 Internet 只有三件事：主机映射到一组 32 位 IP 地址；IP 地址映射到一组域名；一台主机上的进程能通过**连接**和另一台上的进程通信。

**地址。** 原始协议叫 IPv4，地址 32 位；1996 年 IETF 引入 128 位的 IPv6，但讲义（2015 年）说绝大多数流量仍是 IPv4——当时只有 4% 的用户用 IPv6 访问 Google。所以这里讲 IPv4，但代码要写成协议无关的（`getaddrinfo` 负责这件事）。32 位地址存在 `struct in_addr { uint32_t s_addr; }` 里，内存中是网络字节序。点分十进制只是给人的写法：`0x8002C2F2 = 128.2.194.242`（0x80=128、0x02=2、0xc2=194、0xf2=242）。地址空间按类划分（A/B/C/D/E），网络号写成 `w.x.y.z/n`：CMU 是 `128.2.0.0/16`，16 位网络号加 16 位主机号，正好是 B 类。另有保留给内网的三段：`10.0.0.0/8`、`172.16.0.0/12`、`192.168.0.0/16`，配合防火墙与代理使用。

**域名与 DNS。** DNS 是一个全球分布式的数据库，程序员可以把它看作几百万条 host entry：每条 entry 是"一组域名 ↔ 一组 IP"的等价类。于是有四种情形：一对一（`whaleshark.ics.cs.cmu.edu` → `128.2.210.175`）、多名一址（`cs.mit.edu` 与 `eecs.mit.edu` 都是 `18.62.1.6`）、一名多址（`www.twitter.com` 返回四个地址）、以及名字合法但查不到地址（`nslookup ics.cs.cmu.edu` 直接 No answer）。`localhost` 恒为回环地址 `127.0.0.1`，`hostname` 查本机的真实域名。

**连接与端口。** 连接有三条性质：点对点（连一对进程）、全双工（同一时刻双向流动）、可靠（字节按发送顺序到达）。socket 是连接的**端点**，socket 地址就是 `IP:port`。端口是 16 位整数，分两类：**临时端口**由客户端内核在发起连接时自动分配，**知名端口**绑定到服务器的某项服务（80 给 Web 服务器）。映射关系在每台 Linux 的 `/etc/services` 里。一条连接因此由 socket 对唯一确定：

`(128.2.194.242:51213, 208.216.181.15:80)` —— 左边是客户端主机地址加内核分配的临时端口，右边是服务器地址加知名端口。

<details markdown="1">
<summary>English</summary>

To a programmer the Internet is only three facts: hosts map to a set of 32-bit IP addresses; IP addresses map to a set of domain names; and a process on one host can talk to a process on another **over a connection**.

**Addresses.** The original protocol is IPv4 with 32-bit addresses; the IETF introduced 128-bit IPv6 in 1996, but the lecture (2015) notes the vast majority of traffic was still IPv4 — only 4% of users reached Google over IPv6 at the time. So we study IPv4 while writing protocol-independent code (`getaddrinfo` does that job). A 32-bit address lives in `struct in_addr { uint32_t s_addr; }`, in network byte order in memory. Dotted decimal is only a human notation: `0x8002C2F2 = 128.2.194.242` (0x80=128, 0x02=2, 0xc2=194, 0xf2=242). The address space is divided into classes (A/B/C/D/E) and a network is written `w.x.y.z/n`: CMU is `128.2.0.0/16`, 16 network bits plus 16 host bits, which is exactly a class B. Three ranges are reserved for private (unrouted) use: `10.0.0.0/8`, `172.16.0.0/12`, `192.168.0.0/16`, used behind firewalls and proxies.

**Domain names and DNS.** DNS is a huge worldwide distributed database that programmers can view as millions of host entries; each entry is an equivalence class of "a set of domain names ↔ a set of IP addresses". That gives four situations: one-to-one (`whaleshark.ics.cs.cmu.edu` → `128.2.210.175`), many names to one address (`cs.mit.edu` and `eecs.mit.edu` are both `18.62.1.6`), one name to many addresses (`www.twitter.com` returns four), and a valid name that maps to nothing (`nslookup ics.cs.cmu.edu` answers "No answer"). `localhost` always maps to the loopback address `127.0.0.1`, and `hostname` prints the local host's real domain name.

**Connections and ports.** A connection is point-to-point (one pair of processes), full-duplex (data flows both ways at once), and reliable (bytes arrive in the order sent). A socket is an **endpoint** of a connection, and a socket address is an `IP:port` pair. A port is a 16-bit integer in two flavors: an **ephemeral port** is assigned automatically by the client's kernel when it requests a connection, and a **well-known port** is bound to a service a server provides (port 80 for Web servers). The mapping lives in `/etc/services` on each Linux machine. A connection is therefore identified by its socket pair:

`(128.2.194.242:51213, 208.216.181.15:80)` — left is the client host plus a kernel-assigned ephemeral port, right is the server address plus its well-known port.

</details>

## 4. 套接字接口：调用顺序与字节序（11.4.1–11.4.7）

**两种地址结构。** `struct sockaddr` 是一个 16 字节的通用壳子（`sa_family` 加 `sa_data[14]`），存在的唯一理由是 80 年代初的 C 没有通用 `(void *)` 指针。IPv4 真正的布局是 `struct sockaddr_in`：2 字节 `sin_family`（恒为 `AF_INET`）、2 字节 `sin_port`（网络序）、4 字节 `sin_addr`（网络序）、8 字节 `sin_zero` 补到 16 字节。传给 `connect`/`bind`/`accept` 时必须强转成 `(SA *)`——教材沿用 Stevens 的约定 `typedef struct sockaddr SA;`。

**调用顺序。** 客户端和服务器走两条不同的路，顺序不能换：

| 步骤 | 客户端 | 服务器 |
| --- | --- | --- |
| 1 | `getaddrinfo(host, port, ...)` | `getaddrinfo(NULL, port, AI_PASSIVE, ...)` |
| 2 | `socket(family, type, protocol)` | `socket(...)` + `setsockopt(SO_REUSEADDR)` |
| 3 | `connect(clientfd, addr, addrlen)` | `bind(listenfd, addr, addrlen)` |
| 4 | 用 `rio_writen`/`rio_readlineb` 交换数据 | `listen(listenfd, backlog)` |
| 5 | `close(clientfd)` | `accept(listenfd, ...)` 得到 `connfd`，服务完 `close(connfd)` |

两列的行号不对齐：客户端的 `connect` 与服务器的 `accept` 是同一个握手的两端，服务器在 `accept` 之前还要多走 `bind`/`listen` 两步。`listen` 把 `socket` 造出来的**主动**套接字改造成监听套接字，`backlog` 是内核在开始拒绝之前愿意排队的未完成请求数提示。`accept` 阻塞等待请求，把客户端地址填进 `addr`，返回一个新的**已连接描述符** `connfd`。区分两种描述符是并发服务器的前提：`listenfd` 只有一份，`connfd` 每个客户端一份，服务完就关。

**getaddrinfo。** 它取代了过时的 `gethostbyname`/`getservbyname`，可重入（多线程可用）、协议无关（IPv4 与 IPv6 同一套代码），代价是接口复杂。`hints` 里填 `ai_socktype = SOCK_STREAM`、`ai_flags = AI_NUMERICSERV | AI_ADDRCONFIG`，服务器再加 `AI_PASSIVE` 并把 host 传 `NULL`。返回的链表每项都直接可用：`ai_family`/`ai_socktype`/`ai_protocol` 喂给 `socket`，`ai_addr`/`ai_addrlen` 喂给 `connect` 或 `bind`。用完 `freeaddrinfo`；`getnameinfo` 是反向操作，`gai_strerror` 把错误码翻成消息。

**字节序。** 道理很简单：同一个整数在两台机器上必须解释成同一个值，所以协议头里的整数统一用**大端**（网络字节序）；而 x86-64 是**小端**，直接把主机值塞进 `sockaddr_in` 会得到完全不同的地址。16 位端口用 `htons`/`ntohs`，32 位地址用 `htonl`/`ntohl`（在大端主机上这些函数是空操作）。实测（`gcc (GCC) 16.2.1`，x86-64 Linux）：

```c
/* netorder.c -- gcc -Og -o netorder netorder.c && ./netorder */
#include <stdio.h>
#include <stdint.h>
#include <arpa/inet.h>

static void show(const char *tag, const void *p, int n)
{
    const unsigned char *b = p;
    printf("%-12s", tag);
    for (int i = 0; i < n; i++)
        printf(" %02x", b[i]);
    printf("\n");
}

int main(void)
{
    uint32_t addr = 0x8002C2F2;   /* 128.2.194.242 in host order */
    uint16_t port = 80;

    show("addr(host)", &addr, 4);          /* x86-64 stores little-endian */
    addr = htonl(addr);
    show("addr(htonl)", &addr, 4);
    show("port(host)", &port, 2);
    port = htons(port);
    show("port(htons)", &port, 2);
    return 0;
}
/* measured output:
   addr(host)   f2 c2 02 80
   addr(htonl)  80 02 c2 f2
   port(host)   50 00
   port(htons)  00 50                                          */
```

`0x8002C2F2` 在小端机器上存成 `f2 c2 02 80`，`htonl` 之后才变成协议要的 `80 02 c2 f2`；端口 80 是 `0x0050`，`htons` 之后内存里是 `00 50`。

<details markdown="1">
<summary>English</summary>

**Two address structures.** `struct sockaddr` is a 16-byte generic shell (`sa_family` plus `sa_data[14]`) that exists only because early-1980s C had no generic `(void *)` pointer. The real IPv4 layout is `struct sockaddr_in`: 2 bytes of `sin_family` (always `AF_INET`), 2 bytes of `sin_port` (network order), 4 bytes of `sin_addr` (network order), and 8 bytes of `sin_zero` padding it to 16 bytes. You must cast to `(SA *)` for `connect`/`bind`/`accept` — the textbook adopts Stevens's `typedef struct sockaddr SA;`.

**Order of calls.** Client and server take two different paths, and the order is not interchangeable:

| Step | Client | Server |
| --- | --- | --- |
| 1 | `getaddrinfo(host, port, ...)` | `getaddrinfo(NULL, port, AI_PASSIVE, ...)` |
| 2 | `socket(family, type, protocol)` | `socket(...)` + `setsockopt(SO_REUSEADDR)` |
| 3 | `connect(clientfd, addr, addrlen)` | `bind(listenfd, addr, addrlen)` |
| 4 | exchange data with `rio_writen`/`rio_readlineb` | `listen(listenfd, backlog)` |
| 5 | `close(clientfd)` | `accept(listenfd, ...)` returns `connfd`, then `close(connfd)` |

The row numbers do not line up: the client's `connect` and the server's `accept` are the two ends of the same handshake, and the server takes two extra steps (`bind`/`listen`) before it gets to `accept`. `listen` converts the **active** socket created by `socket` into a listening socket, and `backlog` is a hint about how many outstanding requests the kernel queues before refusing. `accept` blocks for a request, fills the client address into `addr`, and returns a new **connected descriptor** `connfd`. Distinguishing the two descriptors is what makes concurrent servers possible: there is one `listenfd`, and one `connfd` per client, closed when that client is done.

**getaddrinfo.** It replaces the obsolete `gethostbyname`/`getservbyname`, is reentrant (usable from threads) and protocol-independent (one code path for IPv4 and IPv6), at the cost of a fussy interface. In `hints` you set `ai_socktype = SOCK_STREAM` and `ai_flags = AI_NUMERICSERV | AI_ADDRCONFIG`; servers add `AI_PASSIVE` and pass `NULL` as the host. Every item of the returned list is directly usable: `ai_family`/`ai_socktype`/`ai_protocol` feed `socket`, `ai_addr`/`ai_addrlen` feed `connect` or `bind`. Release the list with `freeaddrinfo`; `getnameinfo` is the inverse, and `gai_strerror` turns an error code into a message.

**Byte order.** The reasoning is simple: the same integer must be interpreted as the same value on both machines, so integers in protocol headers are uniformly **big-endian** (network byte order); x86-64 is **little-endian**, so dropping a host value straight into `sockaddr_in` yields a completely different address. Use `htons`/`ntohs` for 16-bit ports and `htonl`/`ntohl` for 32-bit addresses (these are no-ops on a big-endian host). Measured (`gcc (GCC) 16.2.1`, x86-64 Linux):

```c
/* netorder.c -- gcc -Og -o netorder netorder.c && ./netorder */
#include <stdio.h>
#include <stdint.h>
#include <arpa/inet.h>

static void show(const char *tag, const void *p, int n)
{
    const unsigned char *b = p;
    printf("%-12s", tag);
    for (int i = 0; i < n; i++)
        printf(" %02x", b[i]);
    printf("\n");
}

int main(void)
{
    uint32_t addr = 0x8002C2F2;   /* 128.2.194.242 in host order */
    uint16_t port = 80;

    show("addr(host)", &addr, 4);          /* x86-64 stores little-endian */
    addr = htonl(addr);
    show("addr(htonl)", &addr, 4);
    show("port(host)", &port, 2);
    port = htons(port);
    show("port(htons)", &port, 2);
    return 0;
}
/* measured output:
   addr(host)   f2 c2 02 80
   addr(htonl)  80 02 c2 f2
   port(host)   50 00
   port(htons)  00 50                                          */
```

On a little-endian machine `0x8002C2F2` is stored as `f2 c2 02 80` and only becomes the protocol's `80 02 c2 f2` after `htonl`; port 80 is `0x0050`, which sits in memory as `00 50` after `htons`.

</details>

## 5. echo 客户端与服务器（11.4.8–11.4.9）

教材把 `getaddrinfo` 的遍历包装成两个函数，都放在 `csapp.c` 里：`open_clientfd(host, port)` 遍历链表直到某次 `socket` 加 `connect` 成功；`open_listenfd(port)` 遍历到 `socket` 加 `setsockopt(SO_REUSEADDR)` 加 `bind` 成功，最后补一个 `listen`。两者都与 IP 版本无关。`SO_REUSEADDR` 那一步是为了免掉重启服务器时的 "Address already in use"——TCP 连接在 `close` 之后还会在 TIME_WAIT 里待一会儿。

服务器主例程与回显函数（把讲义 `echoserveri.c` 的 `main` 与 `echo.c` 的 `echo` 放在同一个块里）：

```c
/* echoserveri.c + echo.c -- gcc -pthread -o echoserveri echoserveri.c echo.c csapp.c
 * run: ./echoserveri 15213   test: telnet 127.0.0.1 15213 */
void echo(int connfd)
{
    size_t n;
    char buf[MAXLINE];
    rio_t rio;

    Rio_readinitb(&rio, connfd);
    while((n = Rio_readlineb(&rio, buf, MAXLINE)) != 0) {
        printf("server received %d bytes\n", (int)n);
        Rio_writen(connfd, buf, n);
    }
}

int main(int argc, char **argv)
{
    int listenfd, connfd;
    socklen_t clientlen;
    struct sockaddr_storage clientaddr;   /* Enough room for any addr */
    char client_hostname[MAXLINE], client_port[MAXLINE];

    listenfd = Open_listenfd(argv[1]);
    while (1) {
        clientlen = sizeof(struct sockaddr_storage);   /* Important! */
        connfd = Accept(listenfd, (SA *)&clientaddr, &clientlen);
        Getnameinfo((SA *) &clientaddr, clientlen,
                    client_hostname, MAXLINE, client_port, MAXLINE, 0);
        printf("Connected to (%s, %s)\n", client_hostname, client_port);
        echo(connfd);
        Close(connfd);
    }
    exit(0);
}
```

三处细节都是踩过的坑：`clientlen` 必须每轮重置（`accept` 会写它，不重置第二轮的缓冲区尺寸就是错的）；`accept` 用 `sockaddr_storage` 而不是 `sockaddr_in`，因为它对任何地址族都够大；`connfd` 在循环内关闭，`listenfd` 不关。客户端对称地写：`Fgets` 读一行、`Rio_writen` 发出去、`Rio_readlineb` 读回显、`Fputs` 打到终端，直到 stdin 的 EOF。服务器的 `while` 循环也是在 EOF 结束的，而 EOF 由客户端 `close(clientfd)` 引起——所以 echo 服务器的生命周期完全由客户端决定。本机实测（`gcc (GCC) 16.2.1`）：编译通过，`./echoserveri 15213` 配合 `printf 'Hi there!\nHowdy!\n' | nc 127.0.0.1 15213` 原样收到两行。讲义用 `telnet` 做同样的测试，它对所有传 ASCII 的服务器（echo、Web、邮件）都适用。

<details markdown="1">
<summary>English</summary>

The textbook wraps the `getaddrinfo` walk in two helpers, both in `csapp.c`: `open_clientfd(host, port)` walks the list until some `socket` plus `connect` succeeds, and `open_listenfd(port)` walks it until `socket` plus `setsockopt(SO_REUSEADDR)` plus `bind` succeeds, then adds `listen`. Both are independent of the IP version. The `SO_REUSEADDR` step avoids "Address already in use" when restarting a server — a TCP connection lingers in TIME_WAIT for a while after `close`.

The server's main routine and echo function (the lecture's `main` from `echoserveri.c` and `echo` from `echo.c`, combined in one block):

```c
/* echoserveri.c + echo.c -- gcc -pthread -o echoserveri echoserveri.c echo.c csapp.c
 * run: ./echoserveri 15213   test: telnet 127.0.0.1 15213 */
void echo(int connfd)
{
    size_t n;
    char buf[MAXLINE];
    rio_t rio;

    Rio_readinitb(&rio, connfd);
    while((n = Rio_readlineb(&rio, buf, MAXLINE)) != 0) {
        printf("server received %d bytes\n", (int)n);
        Rio_writen(connfd, buf, n);
    }
}

int main(int argc, char **argv)
{
    int listenfd, connfd;
    socklen_t clientlen;
    struct sockaddr_storage clientaddr;   /* Enough room for any addr */
    char client_hostname[MAXLINE], client_port[MAXLINE];

    listenfd = Open_listenfd(argv[1]);
    while (1) {
        clientlen = sizeof(struct sockaddr_storage);   /* Important! */
        connfd = Accept(listenfd, (SA *)&clientaddr, &clientlen);
        Getnameinfo((SA *) &clientaddr, clientlen,
                    client_hostname, MAXLINE, client_port, MAXLINE, 0);
        printf("Connected to (%s, %s)\n", client_hostname, client_port);
        echo(connfd);
        Close(connfd);
    }
    exit(0);
}
```

Three details are scars from real bugs: `clientlen` must be reset every round (`accept` writes it back, so not resetting it makes the second round's buffer size wrong); `accept` takes a `sockaddr_storage` rather than a `sockaddr_in` because it is large enough for any address family; and `connfd` is closed inside the loop while `listenfd` never is. The client mirrors this: `Fgets` a line, `Rio_writen` it, `Rio_readlineb` the echo, `Fputs` it to the terminal, until stdin hits EOF. The server's `while` loop also ends at EOF, and that EOF comes from the client's `close(clientfd)` — the echo server's lifetime is entirely up to the client. Measured locally (`gcc (GCC) 16.2.1`): it builds, and `./echoserveri 15213` with `printf 'Hi there!\nHowdy!\n' | nc 127.0.0.1 15213` echoes both lines verbatim. The lecture uses `telnet` for the same test; it works against any server that speaks ASCII (echo, Web, mail).

</details>

## 6. HTTP：请求行、头、空行（11.5）

Web 客户端和服务器用 HTTP 说话：建立 TCP 连接、客户端请求内容、服务器回内容、（最终）关闭连接。内容是一串字节加一个 MIME 类型（`text/html`、`text/plain`、`image/gif`、`image/png`、`image/jpeg`）。

URL 的切法决定了谁用哪一段：客户端用前缀 `http://www.cmu.edu:80` 推断协议、主机、端口；服务器用后缀 `/index.html` 决定是静态还是动态，并在文件系统里定位文件（开头的 `/` 是内容根目录；最小后缀 `/` 由服务器展开成默认文件名，通常是 `index.html`）。静态内容是文件里的字节，动态内容是被服务器执行的程序现场产生的——约定是程序放在 `cgi-bin` 目录里（讲义也承认这只是约定，没有硬性规则）。

**请求**是请求行加零个或多个请求头，最后是一个空行：

```
GET /hub/index.html HTTP/1.1
Host: www.cmu.edu
User-Agent: Mozilla/5.0 (...)
                                    <- empty line ends the headers
```

请求行是 `<method> <uri> <version>`；方法有 GET、POST、OPTIONS、HEAD、PUT、DELETE、TRACE；`<uri>` 对服务器是 URL 后缀，对代理是完整 URL。头部是 `<name>: <data>`。标准规定每一行以 `\r\n` 结尾，**空行**（单独的 `\r\n`）结束头部。

**响应**是状态行加零个或多个响应头，然后空行，然后体：

```
HTTP/1.0 200 OK
Content-Length: 120
Content-Type: text/html

<html>...
```

状态行是 `<version> <code> <msg>`：200 正常、301 资源搬家、404 找不到。两个头决定怎么读体：`Content-Type` 给 MIME，`Content-Length` 给字节数。**读多少字节**有三种答案：有 `Content-Length` 就按它读；有 `Transfer-Encoding: chunked` 就一块一块读（每块前面是十六进制长度，长度 0 的块表示结束）；HTTP/1.0 且没有长度头，就只能读到连接关闭为止——这正是代理必须自己处理的情况。

HTTP/1.0 和 1.1 的差别值得单独记：1.0 每个事务开一条新连接；1.1 支持持久连接（`Connection: Keep-Alive`）、**强制要求 `Host` 头**（一个 IP 上放多个网站靠它区分）、支持 `chunked` 编码、并加了缓存相关的支持。

<details markdown="1">
<summary>English</summary>

Web clients and servers speak HTTP: establish a TCP connection, the client requests content, the server responds with content, and (eventually) the connection closes. The content is a sequence of bytes plus a MIME type (`text/html`, `text/plain`, `image/gif`, `image/png`, `image/jpeg`).

How a URL is split decides who uses which part: the client uses the prefix `http://www.cmu.edu:80` to infer the protocol, the host, and the port; the server uses the suffix `/index.html` to decide static versus dynamic and to locate the file (the leading `/` is the content home directory, and the minimal suffix `/` is expanded to the configured default file, usually `index.html`). Static content is bytes stored in a file; dynamic content is produced on the fly by a program the server runs — the convention is to keep such programs in a `cgi-bin` directory (the lecture admits this is only a convention, with no hard and fast rule).

A **request** is a request line plus zero or more request headers, then an empty line:

```
GET /hub/index.html HTTP/1.1
Host: www.cmu.edu
User-Agent: Mozilla/5.0 (...)
                                    <- empty line ends the headers
```

The request line is `<method> <uri> <version>`; methods include GET, POST, OPTIONS, HEAD, PUT, DELETE, TRACE; `<uri>` is a URL suffix for a server and a full URL for a proxy. A header is `<name>: <data>`. The standard requires each line to end with `\r\n`, and an **empty line** (a bare `\r\n`) terminates the headers.

A **response** is a status line plus zero or more response headers, then an empty line, then the body:

```
HTTP/1.0 200 OK
Content-Length: 120
Content-Type: text/html

<html>...
```

The status line is `<version> <code> <msg>`: 200 is fine, 301 means the resource moved, 404 means not found. Two headers decide how to read the body: `Content-Type` gives the MIME type, `Content-Length` the byte count. **How many bytes to read** has three answers: with `Content-Length`, read that many; with `Transfer-Encoding: chunked`, read chunk by chunk (each chunk is prefixed with its length in hex, and a zero-length chunk ends the body); with HTTP/1.0 and no length header, read until the connection closes — exactly the case a proxy must handle itself.

The HTTP/1.0 versus 1.1 difference deserves its own line: 1.0 opens a new connection per transaction; 1.1 supports persistent connections (`Connection: Keep-Alive`), **requires a `Host` header** (which is how several sites share one IP), supports `chunked` encoding, and adds cache-related support.

</details>

## 7. Tiny 服务器与并发模型（11.5.4、11.6）

Tiny 是教材的示例 Web 服务器：顺序（一次一个请求）、同时服务静态与动态内容、能对真实浏览器吐 text/HTML/GIF/PNG/JPEG，讲义说它约 239 行带注释的 C。操作流程简单：接受连接、读请求、切成三段，方法不是 GET 就报错；URI 里有 `cgi-bin` 就走动态内容，否则走静态内容。

静态内容用 mmap 而不是 read/write 循环——把文件映射进地址空间，再一次 `rio_writen` 发出去，省掉用户态缓冲区这一趟：

```c
sprintf(buf, "HTTP/1.0 200 OK\r\n");
sprintf(buf, "%sServer: Tiny Web Server\r\n", buf);
sprintf(buf, "%sConnection: close\r\n", buf);
sprintf(buf, "%sContent-length: %d\r\n", buf, filesize);
sprintf(buf, "%sContent-type: %s\r\n\r\n", buf, filetype);
Rio_writen(fd, buf, strlen(buf));
srcfd = Open(filename, O_RDONLY, 0);
srcp = Mmap(0, filesize, PROT_READ, MAP_PRIVATE, srcfd, 0);
Close(srcfd);
Rio_writen(fd, srcp, filesize);
Munmap(srcp, filesize);
```

动态内容靠 CGI 的三件套：子进程通过**环境变量** `QUERY_STRING` 拿到参数（`?` 之后、`&` 分隔、空格编码成 `+` 或 `%20`），服务器用 `dup2(fd, STDOUT_FILENO)` 把子进程的 stdout 变成 socket，再 `execve`；父进程 `Wait(NULL)` 收尸。注意**只有 CGI 子进程知道体的类型和长度**，所以 `Content-length`/`Content-type` 这两个头必须由子进程自己打印（写完要 `fflush`）。

Tiny 有两个明确局限：它会被畸形请求搞崩（比如用 `\n` 而不是 `\r\n` 结束行），真服务器要按 RFC 1945 完整解析；它是顺序的，一个客户端卡住（比如发完请求就不动）会让排在后面的所有客户端一起等——TCP 的 listen backlog 只能缓冲连接请求，缓冲不了"服务器忙"。三种并发模型（每连接一进程、每连接一线程、事件驱动）的取舍可以先记住一句话：进程隔离最干净但控制开销最大，事件驱动开销最小但吃不到多核，线程居中，代价是共享容易出错——第 12 章用一张表把它们摊开。

<details markdown="1">
<summary>English</summary>

Tiny is the textbook's sample Web server: sequential (one request at a time), serving both static and dynamic content, feeding real browsers text/HTML/GIF/PNG/JPEG; the lecture says it is about 239 lines of commented C. Its operation is simple: accept a connection, read the request, split it into three fields, error out unless the method is GET; if the URI contains `cgi-bin` serve dynamic content, otherwise static content.

Static content uses mmap instead of a read/write loop — map the file into the address space and send it with one `rio_writen`, saving the trip through a user-space buffer:

```c
sprintf(buf, "HTTP/1.0 200 OK\r\n");
sprintf(buf, "%sServer: Tiny Web Server\r\n", buf);
sprintf(buf, "%sConnection: close\r\n", buf);
sprintf(buf, "%sContent-length: %d\r\n", buf, filesize);
sprintf(buf, "%sContent-type: %s\r\n\r\n", buf, filetype);
Rio_writen(fd, buf, strlen(buf));
srcfd = Open(filename, O_RDONLY, 0);
srcp = Mmap(0, filesize, PROT_READ, MAP_PRIVATE, srcfd, 0);
Close(srcfd);
Rio_writen(fd, srcp, filesize);
Munmap(srcp, filesize);
```

Dynamic content relies on three pieces of CGI: the child gets its arguments through the **environment variable** `QUERY_STRING` (everything after `?`, separated by `&`, spaces encoded as `+` or `%20`), the server turns the child's stdout into the socket with `dup2(fd, STDOUT_FILENO)`, then `execve`s it; the parent `Wait(NULL)`s. Note that **only the CGI child knows the body's type and length**, so the `Content-length`/`Content-type` headers must be printed by the child itself (and it must `fflush`).

Tiny has two admitted limits: it can be broken by malformed requests (say, lines ended with `\n` instead of `\r\n`), while a real server parses per RFC 1945; and it is sequential, so one stuck client (say, one that sends a request and then says nothing) makes every client behind it wait — the TCP listen backlog buffers connection requests, not a busy server. The trade-offs among the three concurrency models (process per connection, thread per connection, event-driven) fit in one sentence: processes isolate cleanly but cost the most to control, event-driven costs least but cannot use multiple cores, and threads sit in between at the price of easy-to-get-wrong sharing — Chapter 12 lays them out in a table.

</details>

## 8. Proxy Lab：真实约束

代理是客户端和源服务器之间的中间人：对客户端它像服务器，对服务器它像客户端。四步走：客户端把请求发给代理、代理向源服务器发请求、服务器回给代理、代理回给客户端。它的用处正是"请求和响应都要经过它"——缓存、日志、匿名化、过滤、转码。讲义里那张缓存示意图讲的是同一件事：局域网快而便宜，全球网络慢而贵，缓存把重复的对象留在近处。

Proxy Lab 分三部分，每一部分都有硬约束：

| 部分 | 硬约束 | 具体数字/接口 |
| --- | --- | --- |
| Part I 顺序代理 | 读完整请求并解析请求行；建立到源服务器的连接；转发响应 | 只要求支持 HTTP/1.0 `GET`；浏览器发的 1.1 请求要**降级成 1.0 转发**；行尾必须是 `\r\n`，空行结束头部 |
| 头部处理 | 必须发 `Host`；浏览器自带的头原样转发 | 固定加 `Connection: close` 与 `Proxy-Connection: close`；URL 里带端口（`http://host:8080/...`）时连那个端口，否则连 80 |
| Part II 并发 | 每个新连接一个线程（或预线程化），线程必须 detached | 课本 `open_clientfd`/`open_listenfd` 基于 `getaddrinfo`，因此线程安全 |
| Part III 缓存 | 内存缓存加近似 LRU 淘汰（读和写都算"使用"） | `MAX_CACHE_SIZE = 1 MiB`（只算对象字节，不算元数据）、`MAX_OBJECT_SIZE = 100 KiB`（超过就不缓存） |
| 缓存同步 | 多个线程必须能**同时读**，写只能一个线程 | 一把大锁不合格；用 `pthread_rwlock`、分区缓存，或自己用信号量写读者-写者 |

真正的坑按踩到的频率排：只读第一行不够，要按行读到空行才算读完头部；把响应体当文本读（`rio_readlineb`）会毁掉二进制内容，一张图之后全烂；响应长度有三种情况（`Content-Length`、`chunked`、读到 EOF），只处理第一种在真实网站上必挂；往已被对端关闭的 socket 写会触发 `SIGPIPE`，默认直接杀死进程，必须 `signal(SIGPIPE, SIG_IGN)` 并处理 `EPIPE`；`read` 也可能返回 `-1` 且 `errno == ECONNRESET`，不能因此退出；`csapp.c` 里那些出错就 `exit(1)` 的包装函数不能用在代理里——服务器一旦开始接连接就不该退出；忘了 `detach` 的线程会泄漏，忘了 `close` 的 fd 也会泄漏。

<details markdown="1">
<summary>English</summary>

A proxy is an intermediary between a client and an origin server: to the client it acts like a server, to the server like a client. Four steps: the client sends its request to the proxy, the proxy sends a request to the origin server, the server replies to the proxy, the proxy replies to the client. Its usefulness comes precisely from sitting on the path — caching, logging, anonymization, filtering, transcoding. The cache picture in the lecture says the same thing: the local network is fast and cheap, the global network is slow and expensive, and a cache keeps repeated objects close by.

Proxy Lab has three parts, each with hard constraints:

| Part | Hard constraint | Concrete numbers/interfaces |
| --- | --- | --- |
| Part I sequential proxy | Read the whole request, parse the request line, connect to the origin server, forward the response | Only HTTP/1.0 `GET` is required; a browser's 1.1 request must be **forwarded as 1.0**; lines end with `\r\n` and an empty line ends the headers |
| Header handling | Always send `Host`; forward the browser's own headers unchanged | Always add `Connection: close` and `Proxy-Connection: close`; if the URL carries a port (`http://host:8080/...`) connect there, otherwise to 80 |
| Part II concurrency | One thread per new connection (or prethreading), threads must be detached | The textbook's `open_clientfd`/`open_listenfd` are built on `getaddrinfo` and are therefore thread-safe |
| Part III cache | In-memory cache with approximately LRU eviction (both reads and writes count as use) | `MAX_CACHE_SIZE = 1 MiB` (object bytes only, metadata excluded), `MAX_OBJECT_SIZE = 100 KiB` (larger objects are not cached) |
| Cache synchronization | Multiple threads must be able to **read simultaneously**, only one may write | One big exclusive lock is not acceptable; use `pthread_rwlock`, a partitioned cache, or hand-rolled readers-writers with semaphores |

The real pitfalls, roughly by frequency: reading only the first line is not enough — you must read lines up to the empty one to consume the headers; treating the response body as text (`rio_readlineb`) corrupts binary content and everything after an image turns to garbage; body length has three cases (`Content-Length`, `chunked`, read to EOF), and handling only the first fails on real sites; writing to a socket the peer already closed raises `SIGPIPE`, which kills the process by default, so you must `signal(SIGPIPE, SIG_IGN)` and handle `EPIPE`; `read` can also return `-1` with `errno == ECONNRESET`, which must not be fatal; the `exit(1)`-on-error wrappers in `csapp.c` are unusable in a proxy, because a server must not die once it starts accepting; threads you forget to detach leak, and fds you forget to close leak too.

</details>

## 与 LAB

| LAB | 入口 | 关键约束 | 常见坑 |
| --- | --- | --- | --- |
| Proxy Lab | [writeup](https://csapp.cs.cmu.edu/3e/proxylab.pdf) / [handout](https://csapp.cs.cmu.edu/3e/proxylab-handout.tar) | 顺序代理、并发代理、LRU 缓存三步；`MAX_CACHE_SIZE` 1 MiB、`MAX_OBJECT_SIZE` 100 KiB；读者必须能并发读 | 用 stdio 或 `rio_readlineb` 处理二进制体；只按 `Content-Length` 判定长度；忽略 `SIGPIPE`；缓存用一把大锁 |

<details markdown="1">
<summary>English</summary>

| Lab | Entry | Key constraints | Common pitfalls |
| --- | --- | --- | --- |
| Proxy Lab | [writeup](https://csapp.cs.cmu.edu/3e/proxylab.pdf) / [handout](https://csapp.cs.cmu.edu/3e/proxylab-handout.tar) | Three steps: sequential proxy, concurrent proxy, LRU cache; `MAX_CACHE_SIZE` 1 MiB, `MAX_OBJECT_SIZE` 100 KiB; readers must be able to read concurrently | Using stdio or `rio_readlineb` on binary bodies; deciding length from `Content-Length` alone; ignoring `SIGPIPE`; protecting the cache with one big lock |

</details>

## 参考

- 教材：第 11 章 11.1 The Client-Server Programming Model、11.2 Networks、11.3 The Global IP Internet（11.3.1 IP Addresses、11.3.2 Internet Domain Names、11.3.3 Internet Connections）、11.4 The Sockets Interface（11.4.1–11.4.9）、11.5 Web Servers（11.5.1–11.5.4）、11.6 Putting It Together: The Tiny Web Server、11.7 Summary
- 讲义：[`21-netprog1.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/21-netprog1.pdf)（第 21 讲，2015-11-10）、[`22-netprog2.pdf`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/lectures/22-netprog2.pdf)（第 22 讲，2015-11-12）
- 一手材料：[官方 LAB 页](https://csapp.cs.cmu.edu/3e/labs.html)、代码包 [`22-netprog2.tar`](https://www.cs.cmu.edu/afs/cs/academic/class/15213-f15/www/code/22-netprog2.tar)（`csapp.c`/`csapp.h`/`hostinfo.c`/`echoclient.c`/`echoserveri.c`/`echo.c`/`tiny/`）、[proxylab.pdf](https://csapp.cs.cmu.edu/3e/proxylab.pdf)、RFC 1945（HTTP/1.0）、RFC 2616（HTTP/1.1）
