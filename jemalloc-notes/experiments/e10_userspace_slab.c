/* e10：一个 60 行的用户态 slab allocator（第 10 章 §10.3 / 第 3 章对照）
 * 与内核 SLUB、jemalloc 同构的最小实现：固定尺寸对象 + 位图 + partial 链表。
 * 目的不是替代 malloc，而是把"slab / 对象 / freelist / partial / 装不满"落到代码上。
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#define OBJ_SIZE     64
#define OBJS_SHIFT   6                                   /* 64 个对象一个 slab */
#define OBJS_PER_SLAB (1u << OBJS_SHIFT)
#define SLAB_SIZE    (OBJ_SIZE << OBJS_SHIFT)            /* 4 KiB */
#define BITMAP_WORDS ((OBJS_PER_SLAB + 31) / 32)

typedef struct slab {                                    /* 元数据在 slab 之外 */
    struct slab *next;
    uint16_t inuse;                                      /* 已分配对象数 */
    uint32_t bitmap[BITMAP_WORDS];
    unsigned char data[] __attribute__((aligned(64)));   /* 对象区：按 64 B 对齐 */
} slab_t;

typedef struct {
    slab_t *partial;                                     /* 尚有空闲对象的 slab 链表 */
    size_t slabs, allocs;
} cache_t;

static void *slab_alloc(cache_t *c) {
    for (slab_t *s = c->partial; s; s = s->next) {
        for (int w = 0; w < BITMAP_WORDS; w++) {
            uint32_t inv = ~s->bitmap[w];
            if (inv) {                                   /* first-fit 位图扫描 */
                int b = __builtin_ctz(inv);
                s->bitmap[w] |= 1u << b;
                s->inuse++;
                c->allocs++;
                return s->data + ((w * 32) + b) * OBJ_SIZE;
            }
        }
    }
    slab_t *s = mmap(NULL, sizeof(slab_t) + SLAB_SIZE, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (s == MAP_FAILED) return NULL;
    memset(s, 0, sizeof(*s));
    s->bitmap[0] = 1;                                    /* 立刻切出第 0 个对象 */
    s->inuse = 1;
    s->next = c->partial;
    c->partial = s;
    c->slabs++;
    c->allocs++;
    return s->data;
}

int main(void) {
    cache_t c = {0};
    void *objs[100];
    for (int i = 0; i < 100; i++) objs[i] = slab_alloc(&c);

    printf("allocs=%zu slabs=%zu slab_bytes=%zu user_bytes=%zu overhead=%.1f%%\n",
           c.allocs, c.slabs, c.slabs * SLAB_SIZE, c.allocs * OBJ_SIZE,
           100.0 * (double)(c.slabs * SLAB_SIZE - c.allocs * OBJ_SIZE)
                 / (double)(c.allocs * OBJ_SIZE));
    printf("obj[0]=%p obj[1]=%p stride=%ld\n",
           objs[0], objs[1], (long)((char *)objs[1] - (char *)objs[0]));
    printf("obj[63]=%p obj[64]=%p (跨 slab)\n", objs[63], objs[64]);
    return 0;
}