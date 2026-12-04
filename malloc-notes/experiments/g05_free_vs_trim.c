#define _GNU_SOURCE
#include <stdio.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
static long rss_kb(void){FILE*f=fopen("/proc/self/status","r");char l[256];long v=0;
  while(fgets(l,sizeof l,f)) if(!strncmp(l,"VmRSS:",6)){sscanf(l+6,"%ld",&v);break;} fclose(f);return v;}
#define N 100000
#define SZ 4096
int main(int argc,char**argv){
  int guard = argc>1 && argv[1][0]=='g';
  char**p=malloc(N*sizeof(char*));
  for(int i=0;i<N;i++){p[i]=malloc(SZ); memset(p[i],1,SZ);}      /* 400 MiB */
  char*g=0; if(guard){g=malloc(SZ); memset(g,1,SZ);}             /* live block at the top */
  printf("%-6s allocated  RSS=%6ld kB arena=%zu\n", guard?"guard":"plain", rss_kb(), mallinfo2().arena);
  for(int i=0;i<N;i++) free(p[i]);
  printf("%-6s freed      RSS=%6ld kB arena=%zu\n", guard?"guard":"plain", rss_kb(), mallinfo2().arena);
  malloc_trim(0);
  printf("%-6s trim(0)    RSS=%6ld kB arena=%zu\n", guard?"guard":"plain", rss_kb(), mallinfo2().arena);
  return 0;
}
