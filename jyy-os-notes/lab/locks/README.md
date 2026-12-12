# lab/locks — 手写互斥锁与信号量

配套笔记：[31 (Aside) · 用 C 实现互斥锁和信号量](../../31-locks-in-c.md)

```bash
make run        # 编译并跑两组基准
```

| 文件 | 内容 |
| --- | --- |
| `kernel_wait.h` | `k_wait/k_wake_one/k_wake_all` 的薄封装：Linux `futex`、macOS `__ulock`，其余平台退化为自旋 |
| `spinlock.h` | `atomic_flag` 自旋锁 + `cpu_relax()` |
| `mutex.h` | 三态（0/1/2）futex 互斥锁，带短自旋与慢路径计数 |
| `sem.h` | 计数信号量：`sem_P` / `sem_V`，直接建在原子操作 + `k_wait` 上 |
| `bench_mutex.c` | 自旋锁 / 自研 mutex / `pthread_mutex` 的对照：5 次取中位数、极差、内核等待次数 |
| `bench_sem.c` | 有界缓冲区（2 生产者 + 2 消费者，含校验和）与两线程 P/V 交接延迟 |

设计取舍见笔记第 3、4 节；第 5 节是实测数据，第 6 节是三个坑（丢唤醒、惊群、内存序）。

注意：`bench_*` 是可执行文件，不要提交（`make clean` 或依赖 `.gitignore`）。
