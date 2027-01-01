const t0=Date.now(),L=(...a)=>console.log((Date.now()-t0)+'ms',...a);
const http=require('http');const s=http.createServer((q,r)=>r.end('hi '+q.url)).listen(0,'127.0.0.1',()=>http.get({port:s.address().port,path:'/x'},r=>{let b='';r.on('data',d=>b+=d);r.on('end',()=>{L('http',r.statusCode,b);s.close();
const {Worker}=require('worker_threads');const sab=new SharedArrayBuffer(8);const w=new Worker('const {workerData:d,parentPort:p}=require("worker_threads");const a=new Int32Array(d);for(let i=0;i<1000;i++)Atomics.add(a,0,1);p.postMessage("w")',{eval:true,workerData:sab});w.on('message',m=>L('worker',m,new Int32Array(sab)[0]));w.on('exit',c=>{L('worker exit',c);
require('child_process').execFile('/bin/echo',['from child'],(e,o)=>{L('child',e&&e.message,o.trim());});});});}));
