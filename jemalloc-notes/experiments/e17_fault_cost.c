/* e17：THP 与 4 KiB 页的缺页成本（第 8 章 §8.4）
 * 每 4 KiB 触碰一次 1 GiB 内存，比较 THP=always 与 MADV_NOHUGEPAGE。
 * 注意：这个数字主要是"清零带宽 + 页表/TLB"，不是页表操作的纯成本。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <sys/mman.h>
#include <time.h>

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void bench(const char *tag, size_t SZ, int nohuge) {
    char *p = mmap(NULL, SZ, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) { perror("mmap"); return; }
    if (nohuge) madvise(p, SZ, MADV_NOHUGEPAGE);

    double t0 = now();
    for (size_t i = 0; i < SZ; i += 4096) p[i] = 1;
    double dt = now() - t0;

    printf("%-12s %4zu MiB: %7.2f ms, %6.1f ns/4K-touch\n",
           tag, SZ >> 20, dt * 1e3, dt / (SZ / 4096) * 1e9);
    munmap(p, SZ);
}

int main(void) {
    bench("THP on", 1024UL << 20, 0);
    bench("NOHUGEPAGE", 1024UL << 20, 1);
    return 0;
}