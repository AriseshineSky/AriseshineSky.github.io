#include <stdio.h>
#include <fenv.h>
#include <time.h>

#define N 1000000
typedef struct { void *sp; unsigned int mxcsr; } ctx_t;
static ctx_t main_c, co_c;
static char stack[64 * 1024] __attribute__((aligned(16)));

extern void sw_plain(ctx_t *from, ctx_t *to);
extern void sw_fpu(ctx_t *from, ctx_t *to);
extern void co_entry(void);

__asm__(
".text\n"
".globl sw_plain\n.type sw_plain,@function\n"
"sw_plain:\n"
"  pushq %rbp\n  pushq %rbx\n  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n"
"  movq %rsp, (%rdi)\n"
"  movq (%rsi), %rsp\n"
"  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n  popq %rbx\n  popq %rbp\n"
"  ret\n"
".size sw_plain, .-sw_plain\n"
".globl sw_fpu\n.type sw_fpu,@function\n"
"sw_fpu:\n"
"  pushq %rbp\n  pushq %rbx\n  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n"
"  movq %rsp, (%rdi)\n"
"  stmxcsr 8(%rdi)\n"
"  movq (%rsi), %rsp\n"
"  ldmxcsr 8(%rsi)\n"
"  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n  popq %rbx\n  popq %rbp\n"
"  ret\n"
".size sw_fpu, .-sw_fpu\n"
".globl co_entry\n.type co_entry,@function\n"
"co_entry:\n"
"  call co_body\n"
"  ud2\n"
".size co_entry, .-co_entry\n");

static volatile int mode;                 /* 0 = plain, 1 = 带 MXCSR */

static double now_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e9 + t.tv_nsec;
}

void co_body(void) {
    fesetround(FE_UPWARD);                /* 协程内部改自己的舍入模式 */
    for (;;) {
        if (mode) sw_fpu(&co_c, &main_c); else sw_plain(&co_c, &main_c);
    }
}

int main(void) {
    char *top = stack + sizeof(stack);
    *(void **)(top - 16) = (void *)co_entry;
    co_c.sp = top - 64;
    co_c.mxcsr = 0x1f80;                  /* 默认 MXCSR */

    fesetround(FE_TONEAREST);
    sw_plain(&main_c, &co_c);
    printf("不存 MXCSR: main 侧 fegetround=%d %s\n", fegetround(),
           fegetround() == FE_UPWARD ? "← 被协程污染" : "");

    fesetround(FE_TONEAREST);
    mode = 1;
    sw_fpu(&main_c, &co_c);
    printf("存 MXCSR  : main 侧 fegetround=%d %s\n", fegetround(),
           fegetround() == FE_TONEAREST ? "← 干净" : "");

    for (mode = 0; mode <= 1; mode++) {
        double t0 = now_ns();
        for (int i = 0; i < N; i++) {
            if (mode) sw_fpu(&main_c, &co_c); else sw_plain(&main_c, &co_c);
        }
        double t1 = now_ns();
        printf("%s: %.2f ns/switch\n", mode ? "sw_fpu  " : "sw_plain", (t1 - t0) / (2.0 * N));
    }
    return 0;
}
