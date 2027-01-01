#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
#include <time.h>
static void on(int s){ _exit(42); }
int main(void){ int sigs[]={SIGUSR1,SIGKILL}; setvbuf(stdout,0,_IONBF,0);
 for(int i=1;i>=0;i--){ int p=fork(); if(!p){ signal(SIGUSR1,on); for(volatile long k=0;;k++); }
  sleep(1); kill(p,sigs[i]); int ws=-1,r=0; for(int t=0;t<40&&!(r=waitpid(p,&ws,WNOHANG));t++) usleep(100000);
  printf("%s spin child sig=%d r=%d status=%x\n",r==p?"PASS":"FAIL",sigs[i],r,ws); }
 return 0; }
