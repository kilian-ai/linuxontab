// Checks the address rewriting of the web view (shell/wasm.html): node tools/guest-address-test.mjs shell/wasm.html
import fs from 'fs'; const s=fs.readFileSync(process.argv[2],'utf8'); const a=s.indexOf("  const ESC = [(u)"), b=s.indexOf("  async function handle(msg)");
globalThis.location={origin:'http://localhost:3000'}; const {swapAddress:w,swapBytes:y}=new Function(s.slice(a,b)+'return {swapAddress,swapBytes}')();
const P='/shell/guest/abcdefgh-1/80', F='http://localhost:3000'+P; let bad=0,n=0; const eq=(x,y)=>{n++; if(x!==y){bad++;console.log('BAD',x,'|',y)}};
eq(w('<a href="http://127.0.0.1/wp-admin/">',80,P,true),`<a href="${F}/wp-admin/">`); eq(w('http://127.0.0.1:80/x http://127.0.0.1',80,P,true),F+'/x '+F);
eq(w('http://127.0.0.1:8080/x http://127.0.0.10/ http://127.0.0.1.5',80,P,true),'http://127.0.0.1:8080/x http://127.0.0.10/ http://127.0.0.1.5');
eq(w('"http:\\/\\/127.0.0.1\\/a"',80,P,true),'"'+F.replace(/\//g,'\\/')+'\\/a"'); eq(w('r=http%3A%2F%2F127.0.0.1%2Fa http%3a%2f%2f127.0.0.1%3A99',80,P,true),'r='+encodeURIComponent(F+'/a')+' http%3a%2f%2f127.0.0.1%3A99');
const P2='/guest/abcdefgh-1/8080'; eq(w('http://127.0.0.1:8080/x http://127.0.0.1:80801 http://127.0.0.1/',8080,P2,true),'http://localhost:3000'+P2+'/x http://127.0.0.1:80801 http://127.0.0.1/');
for (const t of ['a http://127.0.0.1/b?x=1','u=http%3A%2F%2F127.0.0.1%2Fwp','{"u":"http:\\/\\/127.0.0.1\\/"}']) eq(w(w(t,80,P,true),80,P,false),t);
const r=Uint8Array.from({length:200000},(_,i)=>i*7&255); eq(Buffer.compare(y(r,80,P,true),r),0); const m=new Uint8Array([...r,...Buffer.from('http://127.0.0.1/é')]); eq(Buffer.compare(y(y(m,80,P,true),80,P,false),m),0);
console.log(n,'checks',bad,'bad');
