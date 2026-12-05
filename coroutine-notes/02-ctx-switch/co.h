/* co.h —— 最小可用的有栈协程原语（x86_64 / Linux）
 * 只做三件事：换栈、建栈（带守卫页）、记录栈水位。
 * 调度器不在这里 —— 那是下一篇的事。
 */
#ifndef CO_H
#define CO_H

#include <stddef.h>

typedef struct co_ctx { void *sp; } co_ctx;

/* 汇编实现：把 6 个 callee-saved 寄存器压栈，换 rsp，弹回，ret */
void co_ctx_switch(co_ctx *from, co_ctx *to);

enum co_state { CO_READY, CO_RUNNING, CO_DEAD };

typedef struct co {
    co_ctx      ctx;         /* 我自己的上下文：被切出时 rsp 存在这里 */
    co_ctx     *caller;      /* 上一次 resume 我的人（恢复时切回它） */
    void       *stack;       /* mmap 区起点（低地址，含守卫页） */
    size_t      stack_size;  /* 可用字节数（不含守卫页） */
    size_t      stack_peak;  /* 实测栈水位（仅开填充时有效） */
    void      (*fn)(void *);
    void       *arg;
    int         state;
    char        name[32];
} co;

/* 创建 / 销毁。stack_size=0 时用 64 KiB。
 * CO_FILL_STACK：用 0xCD 填满栈，配合 co_stack_used() 量水位（代价是创建变慢） */
#define CO_FILL_STACK 1u
co  *co_create(const char *name, void (*fn)(void *), void *arg,
               size_t stack_size, unsigned flags);
void co_destroy(co *c);

void  co_resume(co *c);      /* 切进去，直到它 yield 或结束 */
void  co_yield(void);        /* 让出，回到上次 resume 我的地方 */
co   *co_self(void);
size_t co_stack_used(co *c); /* 已用栈的峰值字节数 */

#endif
