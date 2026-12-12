/* mutex.h — 三态 futex 互斥锁（Drepper《Futexes are tricky》里的方案 2）
 *
 * 状态机：
 *   0  未加锁
 *   1  已加锁，但没有等待者
 *   2  已加锁，且可能有等待者在睡
 *
 * 三态的意义：unlock 时只看一眼就能知道「要不要进内核叫醒别人」。
 * 只有 2 才需要 k_wake，而 2 只在真的发生过竞争时才会出现 —— 所以
 * 无竞争的加解锁全程零系统调用。
 */
#ifndef MUTEX_H
#define MUTEX_H

#include <stdatomic.h>
#include <stdint.h>
#include <sched.h>
#include "kernel_wait.h"
#include "spinlock.h"   /* 只为复用 cpu_relax() */

typedef struct {
  atomic_uint state;        /* 0 / 1 / 2 */
  atomic_ulong waits;       /* 进内核睡眠的次数（只用于观察，不影响正确性） */
  atomic_ulong spins;       /* 自旋阶段的 CAS 尝试次数 */
} mutex_t;

#define MUTEX_INIT { .state = 0, .waits = 0, .spins = 0 }

/* 竞争时先自旋一小会儿：临界区往往只有几条指令，
 * 与其立刻进内核（几微秒），不如先赌对方马上放锁（几十纳秒）。 */
#define MUTEX_SPIN_LIMIT 64

static inline void mutex_lock(mutex_t *m) {
  unsigned expected = 0;

  /* fast path：一条 cmpxchg 就拿到锁 */
  if (atomic_compare_exchange_strong_explicit(&m->state, &expected, 1,
                                              memory_order_acquire,
                                              memory_order_relaxed))
    return;

  /* 中间态：自旋试探，避免为一个短临界区付出系统调用的代价 */
  for (int i = 0; i < MUTEX_SPIN_LIMIT; i++) {
    if (atomic_load_explicit(&m->state, memory_order_relaxed) == 0) {
      expected = 0;
      if (atomic_compare_exchange_weak_explicit(&m->state, &expected, 1,
                                                memory_order_acquire,
                                                memory_order_relaxed))
        return;
    }
    atomic_fetch_add_explicit(&m->spins, 1, memory_order_relaxed);
    cpu_relax();
  }

  /* slow path：把状态改成 2（宣告「有人在等」），然后睡在当前值上。
   * 注意是 exchange 而不是 store：如果换回来的是 0，说明锁刚好空出来，
   * 我们直接把 2 换成了「自己持有 + 有等待者」的 2，不必睡。 */
  while (atomic_exchange_explicit(&m->state, 2, memory_order_acquire) != 0) {
    atomic_fetch_add_explicit(&m->waits, 1, memory_order_relaxed);
    k_wait((uint32_t *)&m->state, 2);   /* 值变了就立刻返回，不会丢唤醒 */
  }
}

static inline void mutex_unlock(mutex_t *m) {
  /* 换回 1（无人等）→ 直接清零；换回 2（有人等）→ 清零后叫醒一个。
   * 这里必须先把状态清成 0 再唤醒：被唤醒者要能重新竞争，而不是
   * 傻等一个永远不会变成 0 的值。 */
  if (atomic_fetch_sub_explicit(&m->state, 1, memory_order_release) != 1) {
    atomic_store_explicit(&m->state, 0, memory_order_release);
    k_wake_one((uint32_t *)&m->state);
  }
}

#endif /* MUTEX_H */
