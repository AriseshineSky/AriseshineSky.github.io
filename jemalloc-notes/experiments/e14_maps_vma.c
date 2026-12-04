/* e14：/proc/self/maps 的行格式与 VMA 合并（第 8 章 §8.1）
 * 1000 次 mmap(4 KiB) 只会多出 2 个 VMA：相邻、同权限、同类型的匿名映射会被合并。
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
    char line[512];
    FILE *f = fopen("/proc/self/maps", "r");
    int shown = 0;
    while (f && fgets(line, sizeof line, f) && shown < 12) {
        fputs(line, stdout);
        shown++;
    }
    if (f) fclose(f);
    printf("... total VMAs = %d\n", count_vmas());

    for (int i = 0; i < 1000; i++)
        if (mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED) {
            perror("mmap");
            break;
        }

    printf("after 1000 mmap(4K): total VMAs = %d\n", count_vmas());
    return 0;
}