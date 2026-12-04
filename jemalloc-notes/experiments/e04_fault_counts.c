/* e04：read() 与 mmap 的缺页次数、fault-around（第 8 章 §8.4）
 * 用法：
 *   ./e04 <file> read         # malloc 缓冲 + read()，看 THP 下的大页缺页
 *   ./e04 <file> mmap-priv    # MAP_PRIVATE + 每 4 KiB 触碰一次
 *   ./e04 <file> mmap-shared  # MAP_SHARED + 每 4 KiB 触碰一次
 *   NOHUGEPAGE=1 ./e04 ...    # 关掉 THP 再做一遍，对比缺页次数
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* /proc/self/stat 的 minflt 是第 10 个字段、majflt 是第 12 个（comm 之后按空格切） */
static long nfault(int which) {
    static char buf[8192];
    FILE *f = fopen("/proc/self/stat", "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);

    long v[32] = {0};
    char *p = strrchr(buf, ')');
    int idx = 3;
    for (char *t = strtok(p + 2, " "); t && idx < 32; t = strtok(NULL, " "), idx++)
        v[idx] = atol(t);
    return v[which];
}

static void report(const char *tag, long f0) {
    printf("[%-24s] faults=+%ld\n", tag, nfault(10) - f0);
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s <file> read|mmap-priv|mmap-shared\n", argv[0]);
        return 1;
    }
    int nohuge = getenv("NOHUGEPAGE") != NULL;
    struct stat st;
    if (stat(argv[1], &st) != 0) { perror(argv[1]); return 1; }
    size_t sz = st.st_size;
    long f0 = nfault(10);

    if (!strcmp(argv[2], "read")) {
        int fd = open(argv[1], O_RDONLY);
        char *buf = malloc(sz);
        if (nohuge) madvise(buf, sz, MADV_NOHUGEPAGE);
        ssize_t r = read(fd, buf, sz);
        printf("read() %zd bytes, first=%d\n", r, buf[0]);
        report("after read()", f0);
        free(buf);
        close(fd);
    } else if (!strcmp(argv[2], "mmap-priv") || !strcmp(argv[2], "mmap-shared")) {
        int shared = !strcmp(argv[2], "mmap-shared");
        int fd = open(argv[1], shared ? O_RDWR : O_RDONLY);
        int prot = shared ? (PROT_READ | PROT_WRITE) : PROT_READ;
        char *p = mmap(NULL, sz, prot, shared ? MAP_SHARED : MAP_PRIVATE, fd, 0);
        if (p == MAP_FAILED) { perror("mmap"); return 1; }
        if (nohuge) madvise(p, sz, MADV_NOHUGEPAGE);
        volatile unsigned long sum = 0;
        for (size_t i = 0; i < sz; i += 4096) sum += p[i];
        printf("%s, sz=%zu MiB, sum=%lu\n", argv[2], sz >> 20, sum);
        report("after mmap+touch", f0);
        munmap(p, sz);
        close(fd);
    } else {
        fprintf(stderr, "unknown mode: %s\n", argv[2]);
        return 1;
    }

    report("end", f0);
    return 0;
}