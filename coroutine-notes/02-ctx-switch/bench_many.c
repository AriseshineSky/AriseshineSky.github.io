#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "co.h"

#define N 100000
static int alive;

static double now_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e9 + t.tv_nsec;
}
static long rss_kb(void) {
    FILE *f = fopen("/proc/self/status", "r");
    char line[256]; long v = 0;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, "VmRSS:", 6)) { sscanf(line + 6, "%ld", &v); break; }
    fclose(f); return v;
}
static void body(void *arg) {
    (void)arg;
    alive++;
    co_yield();
}
int main(void) {
    co **v = malloc(sizeof(co *) * N);
    long r0 = rss_kb();
    for (int i = 0; i < N; i++) v[i] = co_create("w", body, NULL, 8 * 1024, 0);
    long r1 = rss_kb();
    printf("100k coroutines: RSS +%ld MiB (%.2f KiB each)\n", (r1 - r0) / 1024,
           (double)(r1 - r0) / N);

    double t0 = now_ns();
    for (int i = 0; i < N; i++) co_resume(v[i]);        /* 每个跑一次并挂起 */
    double t1 = now_ns();
    printf("first resume x100k : %.0f ns each (含首次进栈)\n", (t1 - t0) / N);

    t0 = now_ns();
    for (int round = 0; round < 10; round++)
        for (int i = 0; i < N; i++) co_resume(v[i]);    /* 再各唤醒 10 次 */
    t1 = now_ns();
    printf("steady resume      : %.2f ns each  (%d switches)\n",
           (t1 - t0) / (10.0 * N), 10 * N);
    printf("alive=%d\n", alive);
    return 0;
}
