/* e15：malloc / brk / mmap 的成本量级（第 8 章 §8.9）
 * 编译时不要开优化：gcc -O0，否则 100 万次 malloc/free 会被优化掉。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

#define N 1000000

int main(void) {
    double t0 = now();
    for (int i = 0; i < N; i++) {
        void *p = malloc(64);
        *(char *)p = 1;
        free(p);
    }
    printf("malloc(64)+free           : %7.1f ns/op\n", (now() - t0) / N * 1e9);

    t0 = now();
    for (int i = 0; i < N / 100; i++) {
        void *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        munmap(p, 4096);
    }
    printf("mmap(4K)+munmap           : %7.1f ns/op\n", (now() - t0) / (N / 100) * 1e9);

    t0 = now();
    for (int i = 0; i < N / 100; i++) {
        char *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        *p = 1;                                   /* 多一次缺页 */
        munmap(p, 4096);
    }
    printf("mmap(4K)+touch+munmap     : %7.1f ns/op\n", (now() - t0) / (N / 100) * 1e9);

    t0 = now();
    for (int i = 0; i < N / 100; i++) brk((char *)sbrk(0) + 4096);   /* 只增不减 */
    printf("brk(+4K)                  : %7.1f ns/op\n", (now() - t0) / (N / 100) * 1e9);
    return 0;
}