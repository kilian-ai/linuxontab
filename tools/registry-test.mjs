// node tools/registry-test.mjs [--live] : where lot-oci.js gets images from. --live also asks the real registries.
import { createHash } from 'node:crypto'; import { gzipSync } from 'node:zlib'; import fs from 'node:fs'; import vm from 'node:vm';
vm.runInThisContext(fs.readFileSync(new URL('../shell/lot-oci.js', import.meta.url), 'utf8')); const O = globalThis.LotOci;
let n = 0, bad = 0; const ok = (x, what) => { n++; if (!x) { bad++; console.log('BAD', what); } }, sha = (b) => 'sha256:' + createHash('sha256').update(b).digest('hex'), J = (x) => Buffer.from(JSON.stringify(x));
const layer = gzipSync(Buffer.alloc(1024)), conf = J({ config: { Cmd: ['x'] } }), man = J({ layers: [{ digest: sha(layer), size: layer.length }], config: { digest: sha(conf), size: conf.length } });
const idx = J({ manifests: [{ digest: sha(man), platform: { os: 'linux', architecture: 'amd64' } }] }), have = new Map([[sha(layer), layer], [sha(conf), conf], [sha(man), man], [sha(idx), idx]]);
function world({ hub429 = false, hubHead429 = false, mirror = 'full', wrong = false } = {}) {
  const log = [], http = async (url, { headers, onData, method = 'GET' }) => {
    const u = new URL(url), at = u.host === 'mirror.gcr.io' ? 'mirror' : u.host === 'auth.docker.io' ? 'auth' : u.host === 'registry-1.docker.io' ? 'hub' : u.host, ref = u.pathname.split('/').pop(), kind = u.pathname.split('/').at(-2);
    log.push({ at, kind, method, auth: headers.Authorization || '' }); const say = (status, b = Buffer.alloc(0), h = {}) => { if (onData && status === 200) onData(new Uint8Array(b), 200); return { status, headers: new Headers(h), body: new Uint8Array(b) }; };
    if (at === 'auth') return wrong && headers.Authorization ? say(401) : say(200, J({ token: 'T' }));
    if (at !== 'mirror' && !headers.Authorization) return say(401, undefined, { 'www-authenticate': 'Bearer realm="https://auth.docker.io/token",service="s"' });
    if (at === 'hub' && kind === 'manifests' && (method === 'HEAD' ? hubHead429 : hub429)) return say(429);
    if (at === 'mirror' && (mirror === 'none' || (mirror === 'nolayers' && kind === 'blobs'))) return say(404);
    const b = ref === 'latest' ? idx : have.get(ref); if (!b) return say(404); if (at === 'mirror' && mirror === 'bad') return say(200, Buffer.concat([b, Buffer.from(' ')]));
    return method === 'HEAD' ? say(200, undefined, { 'docker-content-digest': sha(b) }) : say(200, b);
  };
  return { log, http, pulls: () => log.filter((x) => x.at === 'hub' && x.kind === 'manifests' && x.method === 'GET' && x.auth).length };
}
const pull = async (w, ref = 'nginx', auth) => { const resolved = await O.resolve(ref, { http: w.http, auth }); return O.pull(ref, { http: w.http, resolved }); };
let w = world(); ok((await pull(w)).digest === sha(man) && w.pulls() === 0 && !w.log.some((x) => x.at === 'hub' && x.kind === 'blobs'), 'nothing counted on Docker Hub'); ok(w.log.every((x) => x.at !== 'mirror' || !x.auth), 'no token for the mirror');
w = world({ hubHead429: true, hub429: true }); ok((await pull(w)).digest === sha(man), 'works when Docker Hub refuses');
w = world({ mirror: 'none' }); ok((await pull(w)).digest === sha(man) && w.pulls() === 2, 'not on the mirror: Docker Hub');
w = world({ mirror: 'bad' }); ok((await pull(w)).digest === sha(man) && w.pulls() > 0, 'changed by the mirror: not used');
w = world({ mirror: 'nolayers' }); ok((await pull(w)).digest === sha(man) && w.pulls() === 0, 'layers missing on the mirror come from Docker Hub');
w = world({ mirror: 'none', hub429: true }); await pull(w).then(() => ok(false, 'no error'), (e) => ok(/sign in to Docker Hub/.test(e.message), 'says what to do: ' + e.message));
w = world(); await pull(w, 'me/private', { user: 'me', token: 'secret' }); ok(!w.log.some((x) => x.at === 'mirror'), 'signed in: the mirror is not told'); ok(w.log.filter((x) => x.auth === 'Basic ' + btoa('me:secret')).every((x) => x.at === 'auth') && w.log.some((x) => x.auth.startsWith('Basic')), 'the password goes to the sign-in only');
w = world({ wrong: true }); await pull(w, 'nginx', { user: 'me', token: 'bad' }).then(() => ok(false, 'no error'), (e) => ok(/did not accept/.test(e.message), 'wrong sign-in'));
w = world(); await O.resolve('ghcr.io/a/b', { http: w.http, auth: { user: 'me', token: 'secret' } }); ok(!w.log.some((x) => x.at === 'mirror' || x.auth.startsWith('Basic')), 'other registries get neither');
if (process.argv.includes('--live')) for (const ref of ['nginx:alpine', 'postgres:17-alpine', 'traefik/whoami']) {
  const log = [], r = await O.resolve(ref, { http: async (url, { headers, method = 'GET' }) => { const a = await fetch(url, { headers, method, redirect: 'manual' }); log.push(method + ' ' + new URL(url).host + ' ' + a.status); return { status: a.status, headers: a.headers, body: new Uint8Array(await a.arrayBuffer()) }; } });
  ok(!log.some((x) => /^GET registry-1.* 200/.test(x)) && r.m.json.layers.length, ref + ' live'); console.log(ref, log.join(', '));
}
console.log('registry:', n, 'checks,', bad, 'bad'); process.exit(bad ? 1 : 0);
