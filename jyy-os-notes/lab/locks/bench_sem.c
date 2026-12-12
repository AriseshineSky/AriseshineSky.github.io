/* bench_sem.c — 信号量两件事：用 P/V 写有界缓冲区（正确性），
 * 以及测「线程交接」的延迟（同步原语真正的成本所在）。
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <stdatomic.h>

#include "mutex.h"
#include "sem.h"

/* ---------- 1. 有界缓冲区：mutex + empty/fill 两个信号量 ---------- */
#define ITEMS 400000
#define DEPTH 8

static sem_t empty, fill;
static mutex_t buf_lk;
static int buf[DEPTH];
static int head, tail;
static atomic_long consumed;
static atomic_long checksum;

static void *producer(void *arg) {
  long base = (long)arg * (ITEMS / 2);
  for (int i = 0; i < ITEMS / 2; i++) {
    sem_P(&empty);
    mutex_lock(&buf_lk);
    buf[tail] = (int)(base + i);
    tail = (tail + 1) % DEPTH;
    mutex_unlock(&buf_lk);
    sem_V(&fill);
  }
  return NULL;
}

static void *consumer(void *arg) {
  (void)arg;
  for (int i = 0; i < ITEMS / 2; i++) {
    sem_P(&fill);
    mutex_lock(&buf_lk);
    int v = buf[head];
    head = (head + 1) % DEPTH;
    mutex_unlock(&buf_lk);
    atomic_fetch_add(&consumed, 1);
    atomic_fetch_add(&checksum, v);
    sem_V(&empty);
  }
  return NULL;
}

/* ---------- 2. ping-pong：两个信号量做一次 happens-before 交接 ---------- */
#define ROUNDS 300000
static sem_t ping, pong;

static void *hopper(void *arg) {
  (void)arg;
  for (int i = 0; i < ROUNDS; i++) {
    sem_P(&ping);
    sem_V(&pong);
  }
  return NULL;
}

static double now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

int main(void) {
  /* --- 有界缓冲区 --- */
  sem_init(&empty, DEPTH);
  sem_init(&fill, 0);
  atomic_store(&buf_lk.state, 0);
  head = tail = 0;
  atomic_store(&consumed, 0);
  atomic_store(&checksum, 0);

  pthread_t p[2], c[2];
  double t0 = now_ns();
  pthread_create(&p[0], NULL, producer, (void *)0L);
  pthread_create(&p[1], NULL, producer, (void *)1L);
  pthread_create(&c[0], NULL, consumer, NULL);
  pthread_create(&c[1], NULL, consumer, NULL);
  for (int i = 0; i < 2; i++) pthread_join(p[i], NULL);
  for (int i = 0; i < 2; i++) pthread_join(c[i], NULL);
  double t1 = now_ns();

  long expect_sum = ((long)ITEMS - 1) * (long)ITEMS / 2;
  printf("bounded buffer: 2 producers + 2 consumers, depth=%d, items=%d\n", DEPTH, ITEMS);
  printf("  consumed=%ld/%d  checksum=%ld (expect %ld)  %s\n",
         (long)atomic_load(&consumed), ITEMS, (long)atomic_load(&checksum), expect_sum,
         (atomic_load(&consumed) == ITEMS && atomic_load(&checksum) == expect_sum) ? "OK" : "MISMATCH");
  printf("  throughput: %.2f M items/s  |  sem_P sleeps=%lu  sem_V wakes=%lu\n\n",
         ITEMS / ((t1 - t0) / 1e9) / 1e6,
         (unsigned long)atomic_load(&empty.waits) + (unsigned long)atomic_load(&fill.waits),
         (unsigned long)atomic_load(&empty.wakes) + (unsigned long)atomic_load(&fill.wakes));

  /* --- ping-pong 交接延迟 --- */
  sem_init(&ping, 0);
  sem_init(&pong, 0);
  pthread_t h;
  pthread_create(&h, NULL, hopper, NULL);

  double s0 = now_ns();
  for (int i = 0; i < ROUNDS; i++) {
    sem_V(&ping);
    sem_P(&pong);
  }
  double s1 = now_ns();
  pthread_join(h, NULL);

  printf("handoff: %d round trips between two threads\n", ROUNDS);
  printf("  %.1f ns per handoff  (one P + one V + context switch)\n",
         (s1 - s0) / (double)ROUNDS);
  return 0;
}
