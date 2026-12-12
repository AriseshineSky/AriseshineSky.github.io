/* kernel_wait.h — 内核「睡着了怎么被叫醒」的最小抽象
 *
 * futex(2) 的全部作用是：把「比较 + 睡眠」做成一个原子动作。
 * 用户态先读一眼 *addr，发现还是自己刚看到的旧值，就调用 k_wait(addr, old)；
 * 内核在把线程挂到等待队列之前会再比较一次，如果 *addr 已经变了就立刻返回
 * EAGAIN —— 这正是「不会丢失唤醒」的全部秘密，和 cond_wait 里 while 循环的理由一样。
 *
 * macOS 没有 futex，但内核有等价的 __ulock_wait/__ulock_wake（libpthread 自己在用）：
 * 语义同样是 compare-and-wait。用一层薄薄的宏包住，两边代码就只差这一处。
 */
#ifndef KERNEL_WAIT_H
#define KERNEL_WAIT_H

#include <stdint.h>

#if defined(__linux__)

#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

/* 返回 0 = 被唤醒；-1 且 errno = EAGAIN = 值已变，不必睡 */
static inline int k_wait(uint32_t *addr, uint32_t expected) {
  return (int)syscall(SYS_futex, addr, FUTEX_WAIT_PRIVATE, expected, NULL, NULL, 0);
}

static inline int k_wake_one(uint32_t *addr) {
  return (int)syscall(SYS_futex, addr, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
}

static inline int k_wake_all(uint32_t *addr) {
  return (int)syscall(SYS_futex, addr, FUTEX_WAKE_PRIVATE, INT32_MAX, NULL, NULL, 0);
}

#elif defined(__APPLE__)

/* Darwin 私有接口：不写头文件里，但 ABI 稳定，libpthread 自己调它 */
extern int __ulock_wait(uint32_t operation, void *addr, uint64_t value, uint32_t timeout_us);
extern int __ulock_wake(uint32_t operation, void *addr, uint64_t wake_value);

#define UL_COMPARE_AND_WAIT 0x00000001
#define ULF_WAKE_ALL 0x00000100
#define ULF_NO_ERRNO 0x01000000

static inline int k_wait(uint32_t *addr, uint32_t expected) {
  /* 超时 0 = 永久等待；返回非 0 表示值已变或出错 */
  return __ulock_wait(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, addr, expected, 0);
}

static inline int k_wake_one(uint32_t *addr) {
  return __ulock_wake(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, addr, 0);
}

static inline int k_wake_all(uint32_t *addr) {
  return __ulock_wake(UL_COMPARE_AND_WAIT | ULF_WAKE_ALL | ULF_NO_ERRNO, addr, 0);
}

#else /* 其它平台：退化成「自旋 + 让出 CPU」，只保证正确性，不保证性能 */

#include <sched.h>

static inline int k_wait(uint32_t *addr, uint32_t expected) {
  while (__atomic_load_n(addr, __ATOMIC_ACQUIRE) == expected) sched_yield();
  return -1;
}

static inline int k_wake_one(uint32_t *addr) { (void)addr; return 0; }
static inline int k_wake_all(uint32_t *addr) { (void)addr; return 0; }

#endif

#endif /* KERNEL_WAIT_H */