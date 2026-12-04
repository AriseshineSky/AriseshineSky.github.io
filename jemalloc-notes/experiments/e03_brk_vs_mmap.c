/* e03：malloc 什么时候走 brk、什么时候走 mmap（第 8 章 §8.2）
 * 观察系统调用：
 *   strace -f -e trace=brk,mmap,munmap ./e03
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
    void *a = malloc(1024);            /* 小对象：主 arena，从 brk 顶部分 */
    void *b = malloc(1UL << 20);       /* 1 MiB > M_MMAP_THRESHOLD(128 KiB)：直接 mmap */
    void *c = malloc(32UL << 20);      /* 32 MiB：同上 */

    memset(a, 1, 1024);
    memset(b, 2, 1UL << 20);
    memset(c, 3, 32UL << 20);
    printf("a=%p b=%p c=%p\n", a, b, c);

    free(b);                           /* 大块 free 会 munmap，并抬高动态 mmap 阈值 */
    free(c);
    free(a);
    return 0;
}
