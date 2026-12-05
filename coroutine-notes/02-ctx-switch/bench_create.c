#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "co.h"

#define N 100000
static double now_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e9 + t.tv_nsec;
}
static void nop(void *a) { (void)a; }

static long rss_kb(void) {
    FILE *f = fopen("/proc/self/status", "r");
    char line[256]; long v = 0;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, "VmRSS:", 6)) { sscanf(line + 6, "%ld", &v); break; }
    fclose(f); return v;
}

int main(void) {
    co **v = malloc(sizeof(co *) * N);
    long r0 = rss_kb();
    double t0 = now_ns();
    for (int i = 0; i < N; i++) v[i] = co_create("bench", nop, NULL, 8 * 1024, 0);
    double t1 = now_ns();
    long r1 = rss_kb();
    printf("create %d x 8 KiB : %.0f ns each, RSS +%ld MiB (%.1f KiB/coro)\n",
           N, (t1 - t0) / N, (r1 - r0) / 1024, (double)(r1 - r0) / N);

    t0 = now_ns();
    for (int i = 0; i < N; i++) co_destroy(v[i]);
    t1 = now_ns();
    printf("destroy: %.0f ns each\n", (t1 - t0) / N);
    return 0;
}
