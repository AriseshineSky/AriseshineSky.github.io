/* bench_mutex.c — 三种锁的同一个 workload：临界区里只有一条 sum++
 *
 * 目的不是评出「最快的锁」，而是让 14 讲结尾的那句话可被检验：
 * 无竞争时 futex 锁 ≈ 一条原子指令；有竞争时自旋到底值不值，取决于临界区长度。
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "mutex.h"
#include "spinlock.h"

#define OPS_PER_THREAD 400000

typedef struct {
  int kind;                /* 0=spin 1=mutex 2=pthread */
  spinlock_t spin;
  mutex_t mtx;
  pthread_mutex_t pmtx;
} lockbox_t;

static long counter = 0;

static void *worker(void *arg) {
  lockbox_t *lb = arg;
  for (int i = 0; i < OPS_PER_THREAD; i++) {
    switch (lb->kind) {
      case 0:
        spin_lock(&lb->spin);
        counter++;
        spin_unlock(&lb->spin);
        break;
      case 1:
        mutex_lock(&lb->mtx);
        counter++;
        mutex_unlock(&lb->mtx);
        break;
      default:
        pthread_mutex_lock(&lb->pmtx);
        counter++;
        pthread_mutex_unlock(&lb->pmtx);
        break;
    }
  }
  return NULL;
}

static double now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static double run(int threads, lockbox_t *lb, long *out) {
  pthread_t th[64];
  for (int i = 0; i < threads; i++) pthread_create(&th[i], NULL, worker, lb);
  double t0 = now_ns();
  for (int i = 0; i < threads; i++) pthread_join(th[i], NULL);
  double t1 = now_ns();
  *out = counter;
  return (t1 - t0) / (double)(threads * OPS_PER_THREAD);   /* ns/op */
}

int main(void) {
  const char *names[] = {"spinlock", "mutex(futex)", "pthread_mutex"};
  int thread_counts[] = {1, 2, 4, 8, 10};

  printf("ops/thread=%d, 5 runs per cell (median), 10-core arm64, -O2\n\n", OPS_PER_THREAD);
  printf("%-16s %6s %14s %14s %10s %10s\n",
         "lock", "threads", "ns/op(med)", "range", "kernel waits", "spin tries");
  printf("---------------------------------------------------------------"
         "-------------------\n");

  for (int k = 0; k < 3; k++) {
    for (int t = 0; t < 5; t++) {
      lockbox_t lb;
      lb.kind = k;
      atomic_flag_clear(&lb.spin.flag);
      atomic_store(&lb.mtx.state, 0);
      atomic_store(&lb.mtx.waits, 0);
      atomic_store(&lb.mtx.spins, 0);
      pthread_mutex_init(&lb.pmtx, NULL);
      counter = 0;

      long got = 0;
      long want = (long)thread_counts[t] * OPS_PER_THREAD;
      int ok = 1;
      double samples[5];
      for (int r = 0; r < 5; r++) {
        counter = 0;
        atomic_store(&lb.mtx.waits, 0);
        atomic_store(&lb.mtx.spins, 0);
        samples[r] = run(thread_counts[t], &lb, &got);
        if (got != want) ok = 0;
      }
      /* 中位数：5 个样本里第 3 小 */
      for (int a = 0; a < 5; a++)
        for (int b = a + 1; b < 5; b++)
          if (samples[b] < samples[a]) { double tmp = samples[a]; samples[a] = samples[b]; samples[b] = tmp; }
      double ns = samples[2];

      printf("%-16s %6d %14.1f %5.0f–%-8.0f %10lu %10lu %s\n", names[k], thread_counts[t], ns,
             samples[0], samples[4],
             (unsigned long)atomic_load(&lb.mtx.waits),
             (unsigned long)atomic_load(&lb.mtx.spins),
             ok ? "" : "WRONG");
      pthread_mutex_destroy(&lb.pmtx);
    }
    printf("\n");
  }
  return 0;
}
