#include <stdio.h>
#include <time.h>
#include "sqlite3.h"
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1e3+t.tv_nsec/1e6;}
static int row(void*u,int n,char**v,char**c){for(int i=0;i<n;i++)printf("%s%s",i?"|":"  ",v[i]?v[i]:"NULL");puts("");return 0;}
int main(int c,char**v){sqlite3*d;char*e=0;exsqlite3_open(c>1?v[1]:":memory:",&d);const char*q[]={
"create table t(a integer primary key,b text,c real)",
"with recursive n(i) as (select 1 union all select i+1 from n where i<20000) insert into t select i,'row-'||(i*7919%20011),i*0.5 from n",
"create index tb on t(b)","select count(*),sum(a),round(avg(c),3),min(b),max(b) from t",
"select b,a from t where b like 'row-19%' order by b desc limit 3","update t set c=c*2 where a%3=0","delete from t where a%5=0",
"select count(*),total(c) from t","select x.a%10,count(*) from t x join t y on x.b=y.b group by 1 order by 1 limit 3","pragma integrity_check"};
double t0=now();for(int i=0;i<10;i++){double t=now();if(exsqlite3_exec(d,q[i],row,0,&e)){printf("ERR %s\n",e);return 1;}fprintf(stderr,"%8.1f ms  %.40s\n",now()-t,q[i]);}fprintf(stderr,"sqlite total %.1f ms\n",now()-t0);exsqlite3_close(d);return 0;}
