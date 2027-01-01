#define _GNU_SOURCE
#include <stdio.h>
#include <sys/mman.h>
#define C(x) do{n++;if(!(x)){bad++;printf("BAD %d %s\n",__LINE__,#x);}}while(0)
int main(void){int n=0,bad=0;char*p=mmap(0,8192,3,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);p[0]=1;p[8191]=2;
char*w=mmap(p+8192,4096,3,MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED,-1,0);w[0]=9;
C(mremap(p,8192,65536,0)==MAP_FAILED);char*q=mremap(p,8192,65536,MREMAP_MAYMOVE);C(q!=MAP_FAILED&&q!=p);C(q[0]==1&&q[8191]==2&&q[8192]==0&&q[65535]==0);C(w[0]==9);
C(mremap(p,8192,8192,0)==MAP_FAILED);char*r=mremap(q,65536,4096,0);C(r==q&&r[0]==1);C(mremap(q+4096,4096,4096,0)==MAP_FAILED);
char*d=mmap(0,16384,3,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);C(mremap(q,4096,16384,MREMAP_MAYMOVE|MREMAP_FIXED,d)==d&&d[0]==1&&d[5000]==0);
printf("mremap: %d checks, %d bad\n",n,bad);return bad;}
