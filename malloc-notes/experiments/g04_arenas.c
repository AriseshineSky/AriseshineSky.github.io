#define _GNU_SOURCE
#include <stdio.h>
#include <malloc.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
#define NT 16
static void*work(void*arg){
  void*v[64];
  for(int i=0;i<64;i++) v[i]=malloc(30000);
  for(int i=0;i<64;i++) free(v[i]);
  return 0;
}
int main(void){
  printf("ncpus=%ld\n",sysconf(_SC_NPROCESSORS_ONLN));
  pthread_t t[NT];
  for(int i=0;i<NT;i++) pthread_create(&t[i],0,work,0);
  for(int i=0;i<NT;i++) pthread_join(t[i],0);
  fflush(stdout);
  malloc_stats();
  return 0;
}
