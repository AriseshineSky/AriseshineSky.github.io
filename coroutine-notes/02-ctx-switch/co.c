#define _GNU_SOURCE
#include "co.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* 单线程版：当前协程放在 TLS 里，多线程只需把它变成 per-thread 的 run queue */
static __thread co   g_main;              /* 主流程的上下文影子 */
static __thread co  *g_cur;               /* NULL = 还没进过协程 */

void co_trampoline(void);                 /* 汇编跳板，见下方 asm 块 */

/* TLS 里不能直接用 &g_main 初始化，所以惰性初始化 */
static inline co *co_current(void)
{
    if (__builtin_expect(!g_cur, 0)) { g_main.state = CO_RUNNING; g_cur = &g_main; }
    return g_cur;
}

/* 第一个进入协程的跳板：r12 里被 co_create 放好了 co* 指针 */
__attribute__((used)) static void co_trampoline_c(co *c);

__asm__(
".text\n"
".globl co_ctx_switch\n"
".type co_ctx_switch,@function\n"
"co_ctx_switch:\n"
"  pushq %rbp\n  pushq %rbx\n  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n"
"  movq %rsp, (%rdi)\n"                 /* from->sp = 当前栈顶 */
"  movq (%rsi), %rsp\n"                 /* rsp = to->sp     */
"  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n  popq %rbx\n  popq %rbp\n"
"  ret\n"
".size co_ctx_switch, .-co_ctx_switch\n"
".globl co_trampoline\n"
".type co_trampoline,@function\n"
"co_trampoline:\n"
"  movq %r12, %rdi\n"                   /* 被 pop 出来的 r12 = co* */
"  call co_trampoline_c\n"
"  ud2\n"                               /* 永远回不来 */
".size co_trampoline, .-co_trampoline\n");

__attribute__((used)) static void co_trampoline_c(co *c)
{
    c->fn(c->arg);
    c->state = CO_DEAD;
    co_ctx_switch(&c->ctx, c->caller);   /* 结束后回到 resume 我的人 */
    abort();                             /* 不该被唤醒 */
}

co *co_create(const char *name, void (*fn)(void *), void *arg,
              size_t stack_size, unsigned flags)
{
    size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    if (stack_size == 0) stack_size = 64 * 1024;
    stack_size = (stack_size + pg - 1) & ~(pg - 1);

    co *c = calloc(1, sizeof *c);
    if (!c) return NULL;

    size_t total = stack_size + pg;      /* 低地址端多留一页做守卫 */
    void *reg = mmap(NULL, total, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (reg == MAP_FAILED) { perror("mmap"); return NULL; }
    mprotect(reg, pg, PROT_NONE);        /* 踩到这里就是 SIGSEGV，不会污染别的协程 */

    if (flags & CO_FILL_STACK)
        memset((char *)reg + pg, 0xCD, stack_size);

    c->stack      = reg;
    c->stack_size = stack_size;
    c->fn         = fn;
    c->arg        = arg;
    c->state      = CO_READY;
    snprintf(c->name, sizeof c->name, "%s", name ? name : "");

    /* 新栈布局（从高到低）：8B 对齐留白 | 返回地址 | rbp rbx r12 r13 r14 r15 */
    char *top = (char *)reg + total;
    memset(top - 64, 0, 64);
    *(void **)(top - 16) = (void *)co_trampoline;
    *(void **)(top - 40) = c;            /* 这一槽在 pop 之后进 r12 */
    c->ctx.sp = top - 64;
    return c;
}

void co_destroy(co *c)
{
    if (!c || c->state == CO_RUNNING) return;
    munmap(c->stack, c->stack_size + (size_t)sysconf(_SC_PAGESIZE));
    free(c);
}

co *co_self(void) { return co_current(); }

void co_resume(co *c)
{
    if (!c || c->state == CO_DEAD) return;
    co *prev = co_current();
    c->caller = &prev->ctx;
    g_cur = c;
    c->state = CO_RUNNING;
    co_ctx_switch(&prev->ctx, &c->ctx);
    g_cur = prev;                        /* 回到 prev 之后才恢复"当前" */
}

void co_yield(void)
{
    co *cur = co_current();
    if (cur == &g_main) return;          /* main 里 yield 是 bug，这里静默忽略 */
    co_ctx_switch(&cur->ctx, cur->caller);
}

size_t co_stack_used(co *c)
{
    unsigned char *base = (unsigned char *)c->stack + sysconf(_SC_PAGESIZE);
    size_t i = 0;
    while (i < c->stack_size && base[i] == 0xCD) i++;
    return c->stack_size - i;            /* 栈从高地址往下长 */
}
