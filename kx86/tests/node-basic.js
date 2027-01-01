const t0=Date.now(),L=(...a)=>console.log((Date.now()-t0)+'ms',...a);
let h=0;for(let i=0;i<3e6;i++)h=(h*31+i)|0;L('loop',h);
L('json',JSON.stringify(JSON.parse('{"a":[1,2.5,"x"],"b":{"c":null}}')),[3,1,2].sort().join(),/a(b+)/.exec('xabbb')[1],(2n**100n).toString());
L('sha',require('crypto').createHash('sha256').update('hello').digest('hex').slice(0,16));
setTimeout(()=>L('timer'),20);
require('fs').readFile(__filename,(e,d)=>L('fs',e,d&&d.length));
