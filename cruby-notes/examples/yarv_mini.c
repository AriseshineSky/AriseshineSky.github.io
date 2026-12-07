/*
 * yarv_mini.c —— 用 ~200 行 C 复刻 YARV 指令流的"布局"与 dispatch 循环。
 *
 * 它不加载真正的 iseq，而是把真实的编码规则照抄了一遍：
 *
 *   - 指令 = 1 个 opcode 字 + N 个操作数字，宽度来自 insn_width[]
 *     （对应 insns_info.inc 的 rb_vm_insn_len_info[]，生成规则 width = 1 + 操作数个数）
 *   - 局部变量下标 = 真实局部下标 + VM_ENV_DATA_SIZE(3)
 *     （对应 vm_core.h:1527，ep[0]=flags、ep[-1]=specval、ep[-2]=me/cref、ep[-3]=local0）
 *   - 跳转是"相对下一条指令"的偏移，pc = pc + width + dst
 *     （对应 compile.c 的 generated_iseq[...] = label->position - (code_index + len)）
 *   - 指令体里的 PC/栈操作与 vm.inc 中 getlocal / opt_plus / branchif / leave 一一对应
 *
 * 编译并运行：
 *   cc -std=c11 -O1 -Wall -Wextra -Werror yarv_mini.c -o /tmp/yarv_mini && /tmp/yarv_mini
 *
 * 输出应与 Ruby 里 `def sum(n)` 的语义一致：sum(10) == 45，sum(0) == 0。
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- 1. 指令集：名字、宽度、以及"真实 YARV 里叫什么" ---- */

enum op {
    OP_PUTOBJECT, /* putobject        (2 字) */
    OP_GETLOCAL,  /* getlocal_WC_0    (2 字) */
    OP_SETLOCAL,  /* setlocal_WC_0    (2 字) */
    OP_PLUS,      /* opt_plus         (1 字) */
    OP_LT,        /* opt_lt           (1 字) */
    OP_BRANCHIF,  /* branchif         (2 字) */
    OP_JUMP,      /* jump             (2 字) */
    OP_LEAVE,     /* leave            (1 字) */
    OP__COUNT
};

static const unsigned char insn_width[OP__COUNT] = {2, 2, 2, 1, 1, 2, 2, 1};
static const char *const insn_name[OP__COUNT] = {
    "putobject", "getlocal_WC_0", "setlocal_WC_0", "opt_plus",
    "opt_lt",    "branchif",      "jump",          "leave",
};

/* ---- 2. 值：真实 VM 里都是 VALUE，这里用一个朴素 tagged union ---- */

typedef struct {
    enum { V_INT, V_NIL } type;
    long i;
} value;

static value v_int(long i) { return (value){V_INT, i}; }
static value v_nil(void) { return (value){V_NIL, 0}; }
static bool v_truthy(value v) { return v.type != V_NIL; }

/* ---- 3. VM 状态：对应 vm_exec_core 的 reg_pc / GET_SP() / GET_EP() ---- */

#define VM_ENV_DATA_SIZE 3 /* vm_core.h:1527 */
#define STACK_MAX 64
#define LOCAL_MAX 8

struct mini_vm {
    const long *pc;      /* reg_pc：指向 iseq_encoded，一个字一条目 */
    value stack[STACK_MAX];
    int sp;              /* 栈顶下一个空位 */
    value env[VM_ENV_DATA_SIZE + LOCAL_MAX]; /* ep[0]=flags, ep[-1]=specval, ep[-2]=me, ep[-3]=local0 */
};

/* ep 指向 env[3]；局部变量 k 在 ep[-(k + 3)]，与 vm.inc 的 *(vm_get_ep(...) - idx) 相同 */
static value getlocal(struct mini_vm *vm, long idx)
{
    return vm->env[VM_ENV_DATA_SIZE - idx];
}

static void setlocal(struct mini_vm *vm, long idx, value v)
{
    vm->env[VM_ENV_DATA_SIZE - idx] = v;
}

static void push(struct mini_vm *vm, value v) { vm->stack[vm->sp++] = v; }
static value pop(struct mini_vm *vm) { return vm->stack[--vm->sp]; }

/* ---- 4. 反汇编器：只靠 insn_width[] 就能把指令流走一遍 ---- */

static void disasm(const long *code, size_t words, const char *title)
{
    printf("== disasm: %s ==\n", title);
    for (size_t pos = 0; pos < words;) {
        enum op op = (enum op)code[pos];
        printf("%04zu %-16s", pos, insn_name[op]);
        for (int j = 1; j < insn_width[op]; j++) {
            printf(" %ld", code[pos + j]);
        }
        /* 跳转目标折算成绝对位置，便于和 Ruby 的 --dump=insns 对照 */
        if (op == OP_JUMP || op == OP_BRANCHIF) {
            long dst = code[pos + 1];
            printf("   -> %04ld", (long)pos + insn_width[op] + dst);
        }
        putchar('\n');
        pos += insn_width[op];
    }
}

/* ---- 5. 执行循环：vm_exec_core 的 switch 版（对应 vm_exec.h 的 switch 分支） ---- */

static long run(const long *code, long n, int trace)
{
    struct mini_vm vm = {0};
    vm.pc = code;
    setlocal(&vm, 3, v_int(n)); /* local 0 = n（参数区） */

    for (;;) {
        enum op op = (enum op)*vm.pc;
        const long *before = vm.pc;

        switch (op) {
        case OP_PUTOBJECT:
            push(&vm, v_int(vm.pc[1]));
            vm.pc += insn_width[op];
            break;

        case OP_GETLOCAL:
            push(&vm, getlocal(&vm, vm.pc[1]));
            vm.pc += insn_width[op];
            break;

        case OP_SETLOCAL:
            setlocal(&vm, vm.pc[1], pop(&vm));
            vm.pc += insn_width[op];
            break;

        case OP_PLUS: {
            value b = pop(&vm), a = pop(&vm);
            if (a.type == V_INT && b.type == V_INT) {
                push(&vm, v_int(a.i + b.i)); /* vm_opt_plus 的 FIXNUM 快路径 */
            } else {
                /* 真实 VM 在这里 CALL_SIMPLE_METHOD() 回退到 opt_send_without_block */
                fprintf(stderr, "opt_plus slow path: send :+\n");
                exit(2);
            }
            vm.pc += insn_width[op];
            break;
        }

        case OP_LT: {
            value b = pop(&vm), a = pop(&vm);
            push(&vm, a.type == V_INT && b.type == V_INT && a.i < b.i ? v_int(1) : v_nil());
            vm.pc += insn_width[op];
            break;
        }

        case OP_BRANCHIF:
            if (v_truthy(pop(&vm))) {
                vm.pc += insn_width[op] + vm.pc[1]; /* JUMP(dst) */
            } else {
                vm.pc += insn_width[op];
            }
            break;

        case OP_JUMP:
            vm.pc += insn_width[op] + vm.pc[1];
            break;

        case OP_LEAVE:
            return pop(&vm).i;

        default:
            fprintf(stderr, "unknown insn %d\n", (int)op);
            exit(3);
        }

        if (trace) {
            printf("  pc %04ld -> %04ld  sp=%d  top=", (long)(before - code),
                   (long)(vm.pc - code), vm.sp);
            if (vm.sp > 0 && vm.stack[vm.sp - 1].type == V_INT) {
                printf("%ld\n", vm.stack[vm.sp - 1].i);
            } else {
                printf("nil\n");
            }
        }
    }
}

/* ---- 6. 手写汇编：等价于
 *
 *   def sum(n)
 *     s = 0; i = 0
 *     while i < n
 *       s = s + i
 *       i = i + 1
 *     end
 *     s
 *   end
 *
 * 注释里的 -> 是绝对位置；编码里存的是"相对下一条指令"的偏移。
 * ---- */

static const long sum_code[] = {
/* 0000 */ OP_PUTOBJECT, 0,   /* s = 0            */
/* 0002 */ OP_SETLOCAL, 4,    /* local1 = s       */
/* 0004 */ OP_PUTOBJECT, 0,   /* i = 0            */
/* 0006 */ OP_SETLOCAL, 5,    /* local2 = i       */
/* 0008 */ OP_GETLOCAL, 5,    /* loop: i          */
/* 0010 */ OP_GETLOCAL, 3,    /*       n          */
/* 0012 */ OP_LT,             /*       i < n      */
/* 0013 */ OP_BRANCHIF, 2,    /* -> 0017 (body)   */
/* 0015 */ OP_JUMP, 16,       /* -> 0033 (end)    */
/* 0017 */ OP_GETLOCAL, 4,    /* body: s          */
/* 0019 */ OP_GETLOCAL, 5,    /*       i          */
/* 0021 */ OP_PLUS,           /*       s + i      */
/* 0022 */ OP_SETLOCAL, 4,    /*       s = ...    */
/* 0024 */ OP_GETLOCAL, 5,    /*       i          */
/* 0026 */ OP_PUTOBJECT, 1,   /*       1          */
/* 0028 */ OP_PLUS,           /*       i + 1      */
/* 0029 */ OP_SETLOCAL, 5,    /*       i = ...    */
/* 0031 */ OP_JUMP, -25,      /* -> 0008 (loop)   */
/* 0033 */ OP_GETLOCAL, 4,    /* return s         */
/* 0035 */ OP_LEAVE,
};

int main(void)
{
    size_t words = sizeof sum_code / sizeof sum_code[0];

    disasm(sum_code, words, "mini sum(n)");
    printf("\nsum(10) = %ld\n", run(sum_code, 10, 0));
    printf("sum(0)  = %ld\n", run(sum_code, 0, 0));
    printf("\n-- trace: sum(3) --\n");
    printf("sum(3)  = %ld\n", run(sum_code, 3, 1));
    return 0;
}