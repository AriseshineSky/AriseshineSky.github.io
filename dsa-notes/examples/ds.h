/*
 * ds.h —— 专栏示例代码的公共头。
 *
 * 每个 chXX_*.c 都是自包含的：只包含 ds.h 与标准库，
 * `make chXX_xxx && ./chXX_xxx` 即可跑通本章所有断言。
 */
#ifndef DSA_EXAMPLES_DS_H
#define DSA_EXAMPLES_DS_H

#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

/* 断言：失败时打印文件/行号/表达式后 exit(1)。 */
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

#define CHECK_EQ_INT(actual, expected)                                       \
    do {                                                                     \
        long long a_ = (long long)(actual);                                  \
        long long e_ = (long long)(expected);                                \
        if (a_ != e_) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s == %lld, want %lld\n", __FILE__,  \
                    __LINE__, #actual, a_, e_);                              \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

#define CHECK_EQ_STR(actual, expected)                                       \
    do {                                                                     \
        const char *a_ = (actual);                                           \
        const char *e_ = (expected);                                         \
        if (a_ == NULL || e_ == NULL || strcmp(a_, e_) != 0) {                \
            fprintf(stderr, "FAIL %s:%d: %s == \"%s\", want \"%s\"\n",        \
                    __FILE__, __LINE__, #actual, a_ ? a_ : "(null)",          \
                    e_ ? e_ : "(null)");                                     \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

/* 打印 int 数组，调试用。 */
static inline void ds_print_ints(const int *a, int n)
{
    putchar('[');
    for (int i = 0; i < n; i++) {
        printf(i ? ", %d" : "%d", a[i]);
    }
    puts("]");
}

#endif /* DSA_EXAMPLES_DS_H */