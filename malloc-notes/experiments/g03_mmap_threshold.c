#define _GNU_SOURCE
#include <stdio.h>
#include <malloc.h>
#include <stdlib.h>
static void show(const char*tag,void*p){
  struct mallinfo2 m=mallinfo2();
  printf("%-28s ptr=%p hblkhd=%8zu arena=%8zu\n",tag,p,m.hblkhd,m.arena);
}
int main(void){
  show("start",0);
  void*a=malloc(100*1024); show("malloc(100K)",a); free(a); show("free(100K)",0);
  void*b=malloc(200*1024); show("malloc(200K) #1",b); free(b); show("free(200K)",0);
  void*c=malloc(200*1024); show("malloc(200K) #2",c); free(c);
  void*d=malloc(200*1024); show("malloc(200K) #3",d); free(d);
  void*e=malloc(40*1024*1024); show("malloc(40M)",e); free(e); show("free(40M)",0);
  void*f=malloc(40*1024*1024); show("malloc(40M) #2",f); free(f);
  return 0;
}
