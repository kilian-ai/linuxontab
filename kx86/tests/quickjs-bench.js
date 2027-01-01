function t(n,f){let a=Date.now(),r=f();console.log(n,r);std.err.puts(n+" "+(Date.now()-a)+" ms\n")}
t("fib",()=>{let f=n=>n<2?n:f(n-1)+f(n-2);return f(24)});
t("sort",()=>{let s=1,a=[];for(let i=0;i<30000;i++){s=(s*16807)%2147483647;a.push(s)}a.sort((x,y)=>x-y);return a[100]+","+a[29999]});
t("regex",()=>{let c=0,s="the quick brown fox 123 ".repeat(400);for(const m of s.matchAll(/(\w+) (\d+)/g))c+=m[0].length;return c});
t("json",()=>{let o=[];for(let i=0;i<4000;i++)o.push({i,s:"x"+i,f:i/3});return JSON.stringify(JSON.parse(JSON.stringify(o))).length});
t("float",()=>{let x=0;for(let i=1;i<200000;i++)x+=Math.sin(i)/i;return x.toFixed(12)});
t("bigint",()=>{let b=1n;for(let i=1n;i<400n;i++)b*=i;return b.toString().slice(0,30)});
