#define _GNU_SOURCE
#include <stdio.h>
#include <malloc.h>
#include <stdlib.h>
#include <gnu/libc-version.h>
int main(void){
  printf("glibc %s\n", (const char*)gnu_get_libc_version());
  size_t reqs[] = {0,1,8,9,16,17,24,25,32,33,40,41,48,49,64,100,128,1000,1024,1032,2000,4096,5000,20000};
  for (unsigned i=0;i<sizeof(reqs)/sizeof(*reqs);i++){
    void *p = malloc(reqs[i]);
    size_t u = malloc_usable_size(p);
    printf("malloc(%5zu) usable %5zu  -> chunk %5zu\n", reqs[i], u, u+8);
    free(p);
  }
  return 0;
}
