#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <ucontext.h>
#include <sys/mman.h>

#define N 1000000

static ucontext_t main_ctx, co_ctx;

static void co_body(void) {
    for (int i = 0; i < N; i++) swapcontext(&co_ctx, &main_ctx);
}

static double now_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e9 + t.tv_nsec;
}

int main(void) {
    size_t sz = 64 * 1024;
    void *stack = mmap(NULL, sz, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (stack == MAP_FAILED) { perror("mmap"); return 1; }
    getcontext(&co_ctx);
    co_ctx.uc_stack.ss_sp = stack;
    co_ctx.uc_stack.ss_size = sz;
    co_ctx.uc_link = &main_ctx;
    makecontext(&co_ctx, co_body, 0);

    double t0 = now_ns();
    for (int i = 0; i < N; i++) swapcontext(&main_ctx, &co_ctx);
    double t1 = now_ns();
    printf("ucontext : %.1f ns/switch  (%.1f ns/pair, %d switches)\n",
           (t1 - t0) / (2.0 * N), (t1 - t0) / N, 2 * N);
    return 0;
}
