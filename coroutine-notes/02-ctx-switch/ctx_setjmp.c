/* ctx_setjmp.c —— 用 setjmp/longjmp 做协程切换：能跑，且不慢，但不可移植
 *   gcc -O2 -o ctx_setjmp ctx_setjmp.c ctx_setjmp_entry.S
 *   gcc -O2 -D_FORTIFY_SOURCE=2 ... → *** longjmp causes uninitialized stack frame ***
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>
#include <string.h>
#include <time.h>
#include <sys/mman.h>
#include <unistd.h>

#define SWITCHES 2000000

static jmp_buf main_env, co_env;
static void *sp_a, *sp_b;
static volatile int done;

extern void co_switch(void **save_sp, void *new_sp);

__asm__(
".text\n.globl co_switch\n.type co_switch,@function\n"
"co_switch:\n"
"  pushq %rbp\n  pushq %rbx\n  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n"
"  movq %rsp, (%rdi)\n"
"  movq %rsi, %rsp\n"
"  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n  popq %rbx\n  popq %rbp\n"
"  ret\n"
".size co_switch, .-co_switch\n");

void co_body(void);

void co_main(void) {
    /* volatile：longjmp 之后，跨 setjmp 修改过的非 volatile 局部变量值未定义 */
    for (volatile int i = 0; i < SWITCHES; i++) {
        if (setjmp(co_env) == 0) longjmp(main_env, 1);    /* yield: 跳到 main 的栈 */
    }
    done = 1;
    longjmp(main_env, 1);                                /* 结束 */
}

static double now_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e9 + t.tv_nsec;
}

int main(void) {
    size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    size_t sz = 64 * 1024;
    char *reg = mmap(NULL, sz + pg, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    char *top = reg + pg + sz;
    *(void **)(top - 16) = (void *)co_body;     /* 第一次跳进协程栈的入口 */
    sp_b = top - 64;

    double t0 = now_ns();
    if (setjmp(main_env) == 0) co_switch(&sp_a, sp_b);   /* 启动协程 */
    for (volatile int i = 0; i < SWITCHES; i++) {
        if (done) break;
        if (setjmp(main_env) == 0) longjmp(co_env, 1);    /* resume: 跳进协程的栈（FORTIFY 下会 abort） */
    }
    double t1 = now_ns();
    printf("setjmp/longjmp 协程: %.2f ns/switch (done=%d)\n",
           (t1 - t0) / (2.0 * SWITCHES), done);
    return 0;
}
