#define _GNU_SOURCE
#include <stdio.h>
#include <setjmp.h>
#include <stdint.h>
#include <dlfcn.h>

int main(void) {
    uint64_t *guard = dlsym(RTLD_DEFAULT, "__pointer_chk_guard");
    printf("__pointer_chk_guard = %p\n", (void *)guard);
    if (!guard) return 1;

    jmp_buf env;
    volatile char here;
    if (setjmp(env) == 0) {
        uint64_t g = *guard;
        printf("guard = 0x%016lx, 真实 rsp ≈ %p\n", (unsigned long)g, (void *)&here);
        const char *name[8] = {"rbx","rbp*","r12","r13","r14","r15","rsp*","rip*"};
        for (int i = 0; i < 8; i++) {
            uint64_t raw = env[0].__jmpbuf[i];
            uint64_t un = ((raw >> 17) | (raw << (64 - 17))) ^ g;   /* ror17, xor guard */
            printf("  %-4s raw=0x%016lx  还原=0x%016lx%s\n", name[i],
                   (unsigned long)raw, (unsigned long)un,
                   i == 6 || i == 7 ? "  <- 明文是地址了" : "");
        }
    }
    return 0;
}
