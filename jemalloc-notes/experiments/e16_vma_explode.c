/* e16：mprotect 让 VMA 爆炸（第 8 章 §8.1）
 * 一个 256 MiB 的映射，每隔一页改一次权限：相邻 VMA 不再同权限，无法合并。
 * 这一步会创建约 32768 个 VMA；把循环放大 2 倍就会撞上默认的 vm.max_map_count=65530。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <sys/mman.h>

static int count_vmas(void) {
    char line[512];
    int n = 0;
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return -1;
    while (fgets(line, sizeof line, f)) n++;
    fclose(f);
    return n;
}

int main(void) {
    const size_t SPAN = 256UL << 20;
    char *p = mmap(NULL, SPAN, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) { perror("mmap"); return 1; }
    printf("1 x 256 MiB mapping        : VMAs=%d\n", count_vmas());

    int calls = 0;
    for (size_t i = 0; i < SPAN; i += 8192, calls++)
        if (mprotect(p + i, 4096, PROT_READ) != 0) { perror("mprotect"); break; }

    printf("%d x mprotect(PROT_READ)   : VMAs=%d\n", calls, count_vmas());

    void *q = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    printf("another mmap(4K)           : %s\n", q == MAP_FAILED ? "failed" : "ok");
    return 0;
}