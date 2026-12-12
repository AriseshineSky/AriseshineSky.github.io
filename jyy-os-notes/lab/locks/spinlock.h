/* spinlock.h — 最朴素的锁：一条原子指令 + 空转
 *
 * 代价全在「空转」两个字上：抢不到锁的线程仍然占着 CPU，还在反复写同一条
 * cache line（"一核有难，八核围观"）。只在临界区短到几十个周期时才划算。
 */
#ifndef SPINLOCK_H
#define SPINLOCK_H

#include <stdatomic.h>

typedef struct {
  atomic_flag flag;
} spinlock_t;

#define SPINLOCK_INIT \
  { .flag = ATOMIC_FLAG_INIT }

static inline void cpu_relax(void) {
#if defined(__x86_64__)
  __builtin_ia32_pause();          /* 让超线程兄弟核心拿到流水线 */
#elif defined(__aarch64__)
  __asm__ __volatile__("yield");   /* 提示处理器：这段在等 */
#endif
}

static inline void spin_lock(spinlock_t *lk) {
  while (atomic_flag_test_and_set_explicit(&lk->flag, memory_order_acquire))
    cpu_relax();
}

static inline void spin_unlock(spinlock_t *lk) {
  atomic_flag_clear_explicit(&lk->flag, memory_order_release);
}

#endif /* SPINLOCK_H */
