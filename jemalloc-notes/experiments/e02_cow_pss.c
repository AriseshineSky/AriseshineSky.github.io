/* e02：fork 后的 COW 与 PSS（第 8 章 §8.5）
 * 父进程先写好 64 MiB 私有堆，fork，子进程逐页写 1 字节；
 * 每一步都打印 smaps_rollup 的 Rss/Pss/Shared_Dirty/Private_Dirty。 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static void snapshot(const char *tag) {
    static const char *keys[] = {"Rss:", "Pss:", "Shared_Clean:",
                                 "Shared_Dirty:", "Private_Dirty:"};
    char path[64], line[256];

    snprintf(path, sizeof path, "/proc/%d/smaps_rollup", (int)getpid());
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); return; }

    printf("[%-24s]", tag);
    while (fgets(line, sizeof line, f))
        for (int i = 0; i < 5; i++)
            if (!strncmp(line, keys[i], strlen(keys[i])))
                printf("  %s", line);
    fclose(f);
    fflush(stdout);                      /* fork 之后必须手动冲刷，否则 _exit 会丢掉缓冲 */
}

int main(void) {
    const size_t SZ = 64UL << 20;
    char *p = malloc(SZ);
    if (!p) return 1;
    memset(p, 'a', SZ);

    snapshot("parent before fork");

    pid_t child = fork();
    if (child == 0) {
        snapshot("child after fork");    /* 全部 Shared_Dirty，Pss 约为 Rss 的一半 */
        for (size_t i = 0; i < SZ; i += 4096) p[i] = 'b';
        snapshot("child after 1 write/page");  /* 全部 Private_Dirty，Pss 回到全额 */
        _exit(0);
    }

    waitpid(child, NULL, 0);
    snapshot("parent after child exit");
    return 0;
}