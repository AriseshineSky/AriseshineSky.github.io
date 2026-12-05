#include <stdio.h>
#include <string.h>
#include "co.h"

static long target, reached;

static void recurse(long d) {
    volatile char pad[128];
    pad[0] = (char)d;                       /* 强制真的占栈 */
    if (d < target) recurse(d + 1);
    else { reached = d; co_yield(); }
    (void)pad[0];                           /* 回来后继续用，帧不能复用 */
}

static void body(void *arg) {
    recurse(0);
    (void)arg;
}

int main(void) {
    for (long d = 10; d <= 100; d += 45) {
        target = d; reached = -1;
        co *c = co_create("deep", body, NULL, 64 * 1024, CO_FILL_STACK);
        co_resume(c);                       /* 挂起在最深层 */
        printf("depth=%-4ld 到达 %ld 层, 栈水位 %zu bytes, 剩余 %zu bytes\n",
               d, reached, co_stack_used(c), c->stack_size - co_stack_used(c));
        co_resume(c);                       /* 让它跑完返回 */
        co_destroy(c);
    }
    return 0;
}
