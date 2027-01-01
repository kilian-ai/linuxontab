// what real tools do: streams, zlib, fs.promises, url, intl, https-capable crypto, async hooks, big GC load
const assert=require('assert'),zlib=require('zlib'),fs=require('fs'),os=require('os'),cp=require('child_process'),c=require('crypto');const t0=Date.now(),L=(...a)=>console.log((Date.now()-t0)+'ms',...a);
(async()=>{const b=Buffer.alloc(3e5,'kx86 ');assert(zlib.gunzipSync(zlib.gzipSync(b)).equals(b));assert(zlib.brotliDecompressSync(zlib.brotliCompressSync(b,{params:{[zlib.constants.BROTLI_PARAM_QUALITY]:4}})).equals(b));L('zlib');
await fs.promises.writeFile('/tmp/n.txt','x'.repeat(1e5));assert((await fs.promises.readFile('/tmp/n.txt')).length===1e5);L('fs');
const {privateKey,publicKey}=c.generateKeyPairSync('ec',{namedCurve:'P-256'});const s=c.sign('sha256',b,privateKey);assert(c.verify('sha256',b,publicKey,s));const k=c.randomBytes(32),iv=c.randomBytes(12);const e=c.createCipheriv('aes-256-gcm',k,iv);const x=Buffer.concat([e.update('secret'),e.final()]);const d=c.createDecipheriv('aes-256-gcm',k,iv);d.setAuthTag(e.getAuthTag());assert(d.update(x)+d.final()==='secret');L('crypto');
let m=[];for(let i=0;i<4e5;i++){m.push({i,s:'n'+i});if(m.length>5e4)m=[]}L('gc',m.length);
assert((1234567.891).toLocaleString('en-US')==='1,234,567.891');L('intl');
const p=cp.spawn(process.execPath,['-e','process.stdin.on("data",d=>process.stdout.write(d.toString().toUpperCase()))'],{stdio:['pipe','pipe','inherit']});p.stdout.on('data',d=>L('node child:',d.toString()));p.on('exit',q=>L('exit',q));p.stdin.end('pipe me');})();
process.on('uncaughtException',e=>{console.log('FAIL',e);process.exit(1)});
