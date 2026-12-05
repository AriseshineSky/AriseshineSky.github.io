#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>
#include <setjmp.h>
#include "co.h"

static char *g_guard_lo, *g_guard_hi;
static sigjmp_buf g_back;

static void on_segv(int sig, siginfo_t *si, void *ctx) {
    (void)sig; (void)ctx;
    char *a = (char *)si->si_addr;
    printf("SIGSEGV at %p  guard=[%p, %p)  -> %s\n",
           (void *)a, (void *)g_guard_lo, (void *)g_guard_hi,
           (a >= g_guard_lo && a < g_guard_hi) ? "落在守卫页，栈溢被拦住" : "不在守卫页");
    siglongjmp(g_back, 1);
}

static volatile long limit = 1L << 40;   /* volatile：编译器无法证明这是无限递归 */

static long deep(long n) {
    volatile char pad[256];              /* 逼编译器真的用栈 */
    pad[0] = (char)n;
    if (n < limit) return deep(n + 1) + pad[0];
    return pad[0];
}

static void body(void *arg) { (void)arg; deep(0); }

int main(void) {
    static char altstack[64 * 1024];
    stack_t ss = { .ss_sp = altstack, .ss_size = sizeof altstack };
    sigaltstack(&ss, NULL);

    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_segv; sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);

    size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    co *c = co_create("boom", body, NULL, 16 * 1024, 0);   /* 16 KiB 栈 */
    g_guard_lo = (char *)c->stack;
    g_guard_hi = g_guard_lo + pg;

    if (sigsetjmp(g_back, 0) == 0) {
        co_resume(c);                 /* 无限递归，撞守卫页 */
        printf("不应该到这里\n");
    } else {
        printf("协程 state=%d（进程还活着，其他协程不受影响）\n", c->state);
    }
    return 0;
}
