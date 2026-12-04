#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
static int find(void **p,int n,void*q){for(int i=0;i<n;i++) if(p[i]==q) return i; return -1;}
int main(int argc, char **argv){
  size_t sz = argc>1? strtoul(argv[1],0,10):1000;
  int n = argc>2? atoi(argv[2]):10;
  void **p = malloc(sizeof(void*)*n);
  for(int i=0;i<n;i++) p[i]=malloc(sz);
  for(int i=0;i<n;i++) free(p[i]);           /* free in index order 0..n-1 */
  void **q = malloc(sizeof(void*)*n);
  for(int i=0;i<n;i++) q[i]=malloc(sz);
  printf("size=%5zu n=%d  free: 0 1 2 .. %d   reuse:", sz,n,n-1);
  for(int i=0;i<n;i++) printf(" %d", find(p,n,q[i]));
  printf("\n");
  return 0;
}
