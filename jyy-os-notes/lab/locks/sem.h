/* sem.h — 计数信号量：P/V 直接实现在原子操作 + 内核等待上
 *
 * 16 讲给的 P/V 是「mutex + condvar」的语法糖；这里把它展开，
 * 用和 mutex 同一套原语实现，于是「互斥锁是 count=1 的信号量」这句话
 * 在实现层面也成立（只是这里为了对称，两者各写了一份）。
 *
 * 关键设计：
 *   - count > 0 时 P 只做一次 CAS，不进内核（"有空位就直接进停车场"）；
 *   - count == 0 时才登记 waiter 并睡在 count 上；
 *   - V 先把 count 加 1，再看有没有 waiter，有才 wake —— wake 的成本
 *     只在真的有人排队时才付。
 */
#ifndef SEM_H
#define SEM_H

#include <stdatomic.h>
#include "kernel_wait.h"

typedef struct {
  atomic_int count;      /* 剩余 token 数，允许为负吗？不允许：P 只在 count>0 时取走 */
  atomic_int waiters;    /* 已登记、准备睡的线程数（V 用它决定要不要 wake） */
  atomic_ulong waits;    /* 统计：进内核睡眠次数 */
  atomic_ulong wakes;    /* 统计：V 触发的唤醒调用次数 */
} sem_t;

static inline void sem_init(sem_t *s, int value) {
  atomic_store(&s->count, value);
  atomic_store(&s->waiters, 0);
  atomic_store(&s->waits, 0);
  atomic_store(&s->wakes, 0);
}

/* P / down / wait / acquire：拿走一个 token，没有就睡到有人还回来 */
static inline void sem_P(sem_t *s) {
  for (;;) {
    int c = atomic_load_explicit(&s->count, memory_order_relaxed);

    if (c > 0) {
      if (atomic_compare_exchange_weak_explicit(&s->count, &c, c - 1,
                                                memory_order_acquire,
                                                memory_order_relaxed))
        return;
      continue;                      /* 被别人抢先了，重读 */
    }

    /* c <= 0：没有 token。先登记，再复查一次 count，然后才睡。
     * 复查是必须的：V 可能在我登记之后、睡觉之前发生 —— 这时的
     * k_wait(count, 0) 会因为 count != 0 直接返回，不会丢失唤醒。 */
    atomic_fetch_add_explicit(&s->waiters, 1, memory_order_seq_cst);
    if (atomic_load_explicit(&s->count, memory_order_seq_cst) <= 0) {
      atomic_fetch_add_explicit(&s->waits, 1, memory_order_relaxed);
      k_wait((uint32_t *)&s->count, 0);
    }
    atomic_fetch_sub_explicit(&s->waiters, 1, memory_order_seq_cst);
  }
}

/* V / up / post / release：放回一个 token，有人等就叫醒一个 */
static inline void sem_V(sem_t *s) {
  atomic_fetch_add_explicit(&s->count, 1, memory_order_release);

  if (atomic_load_explicit(&s->waiters, memory_order_seq_cst) > 0) {
    atomic_fetch_add_explicit(&s->wakes, 1, memory_order_relaxed);
    k_wake_one((uint32_t *)&s->count);
  }
}

#endif /* SEM_H */
