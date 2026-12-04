#define _GNU_SOURCE
#include <stdio.h>
#include <malloc.h>
#include <stdlib.h>
#include <stdint.h>
int main(void){
  void *p = malloc(100);
  uint64_t *sz = (uint64_t*)((char*)p - 8);
  uint64_t *prev = (uint64_t*)((char*)p - 16);
  printf("p=%p usable=%zu prev_size=%#lx size=%#lx (chunk=%lu, P=%lu)\n",
         p, malloc_usable_size(p), *prev, *sz, *sz & ~7UL, *sz & 1UL);
  /* next chunk's prev_size doubles as this chunk's footer */
  uint64_t *next_hdr_size = (uint64_t*)((char*)p + malloc_usable_size(p) + 8);
  printf("next chunk header: prev_size=%#lx size=%#lx\n",
         *(uint64_t*)((char*)p + malloc_usable_size(p) + 8 - 16), *next_hdr_size);
  free(p);
  printf("after free, first 16 bytes of user data: %#lx %#lx  (tcache: mangled next, key)\n",
         ((uint64_t*)p)[0], ((uint64_t*)p)[1]);
  return 0;
}
