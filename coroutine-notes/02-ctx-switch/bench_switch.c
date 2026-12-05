#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include "co.h"

#define N 1000000
static double now_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e9 + t.tv_nsec;
}

static void body(void *arg) {
    (void)arg;
    for (int i = 0; i < N; i++) co_yield();
}

int main(int argc, char **argv) {
    size_t sz = argc > 1 ? (size_t)atoi(argv[1]) * 1024 : 64 * 1024;
    co *c = co_create("pong", body, NULL, sz, 0);
    double t0 = now_ns();
    for (int i = 0; i < N; i++) co_resume(c);
    double t1 = now_ns();
    printf("stack=%4zu KiB : %.2f ns/switch  (%d switches)\n",
           sz / 1024, (t1 - t0) / (2.0 * N), 2 * N);
    co_destroy(c);
    return 0;
}
