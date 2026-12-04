/* e13：read+write / sendfile / copy_file_range 的成本对比（第 8 章 §8.8）
 * 用法：./e13 <大文件>（先确保 page cache 已经热，否则测的是磁盘）
 * 结论：热 cache 下三者差别很小；零拷贝省的是 CPU 与内存带宽，不是系统调用次数。
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/sendfile.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: %s <file>\n", argv[0]); return 1; }
    const char *src = argv[1];
    char dst[4096];                       /* 目标放在源文件同一目录：copy_file_range 不能跨文件系统 */
    snprintf(dst, sizeof dst, "%s.copy.out", src);
    struct stat st;
    if (stat(src, &st) != 0) { perror(src); return 1; }
    const int reps = 5;

    /* 预热 page cache */
    {
        int fd = open(src, O_RDONLY);
        char *b = malloc(1 << 20);
        while (read(fd, b, 1 << 20) > 0) {}
        close(fd);
        free(b);
    }

    size_t total = 0;
    double t0 = now();
    for (int r = 0; r < reps; r++) {
        int in = open(src, O_RDONLY), out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        char *buf = malloc(1 << 16);
        ssize_t n;
        while ((n = read(in, buf, 1 << 16)) > 0) total += write(out, buf, n);
        free(buf);
        close(in);
        close(out);
    }
    printf("read+write     : %.3f s for %zu MiB\n", now() - t0, total >> 20);

    total = 0;
    t0 = now();
    for (int r = 0; r < reps; r++) {
        int in = open(src, O_RDONLY), out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        off_t off = 0;
        ssize_t n;
        while ((n = sendfile(out, in, &off, 1 << 20)) > 0) total += n;
        close(in);
        close(out);
    }
    printf("sendfile       : %.3f s for %zu MiB\n", now() - t0, total >> 20);

    total = 0;
    t0 = now();
    for (int r = 0; r < reps; r++) {
        int in = open(src, O_RDONLY), out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        ssize_t n;
        while ((n = copy_file_range(in, NULL, out, NULL, 1 << 20, 0)) > 0) total += n;
        if (n < 0) perror("copy_file_range");
        close(in);
        close(out);
    }
    printf("copy_file_range: %.3f s for %zu MiB\n", now() - t0, total >> 20);

    unlink(dst);
    return 0;
}