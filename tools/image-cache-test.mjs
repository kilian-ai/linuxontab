// node tools/image-cache-test.mjs : cloudflare/lib/ocicache.js against stand-in registries and storage, and lot-oci.js through it.
import { createHash } from 'node:crypto'; import { gzipSync } from 'node:zlib'; import fs from 'node:fs'; import vm from 'node:vm';
const src = fs.readFileSync(new URL('../cloudflare/lib/ocicache.js', import.meta.url), 'utf8');
const { ociCache } = await import('data:text/javascript;base64,' + Buffer.from(src).toString('base64'));
vm.runInThisContext(fs.readFileSync(new URL('../shell/lot-oci.js', import.meta.url), 'utf8')); const O = globalThis.LotOci;
let n = 0, bad = 0; const ok = (x, what) => { n++; if (!x) { bad++; console.log('BAD', what); } };
const sha = (b) => 'sha256:' + createHash('sha256').update(b).digest('hex'), J = (x) => Buffer.from(JSON.stringify(x));
const big = gzipSync(Buffer.from(Array.from({ length: 9 << 20 }, (_, i) => (i * 2654435761 >>> 13) & 255)), { level: 0 }), tar0 = gzipSync(Buffer.alloc(1024));
const image = (tag) => { const conf = J({ config: { Cmd: [tag] } }), man = J({ layers: [{ digest: sha(tar0), size: tar0.length }], config: { digest: sha(conf), size: conf.length } }), idx = J({ manifests: [{ digest: sha(man), platform: { os: 'linux', architecture: 'amd64' } }] }); return { conf, man, idx }; };
const one = image('one'), two = image('two'), secret = image('secret'), have = new Map([big, tar0, ...[one, two, secret].flatMap(Object.values)].map((b) => [sha(b), b]));

function world({ mirror = true, hub = 'ok', account = 'ok', tamper = false, env = {} } = {}) {
  const w = { log: [], tag: one, hub, mirror, account, clock: Date.now(), waits: [] }, store = new Map();
  const web = async (url, { method = 'GET', headers = {} } = {}) => {
    const u = new URL(url), a = headers.Authorization || '', [kind, ref] = u.pathname.split('/').slice(-2), priv = /me\/private/.test(url);
    const at = { 'mirror.gcr.io': 'mirror', 'auth.docker.io': 'auth', 'registry-1.docker.io': 'hub', 'store.example': 'store' }[u.host]; w.log.push({ at, kind, ref, method, auth: a, range: headers.Range || '' });
    const R = (s, b, h = {}) => new Response(method === 'HEAD' ? null : b, { status: s, headers: { ...(b ? { 'content-length': String(b.length) } : {}), ...h } });
    if (at === 'auth') return a ? (w.account === 'ok' ? R(200, J({ token: 'MINE' })) : R(401)) : R(200, J({ token: 'ANON' }));
    if (at === 'store') { let b = have.get(ref); if (tamper) { b = Buffer.from(b); b[b.length - 1] ^= 1; } const m = /bytes=(\d+)-(\d*)/.exec(headers.Range || ''); return m ? R(206, b.subarray(+m[1], m[2] ? +m[2] + 1 : undefined), { 'content-range': `bytes ${m[1]}-${m[2] || b.length - 1}/${b.length}` }) : R(200, b); }
    if (at === 'mirror' && (!w.mirror || priv)) return R(404);
    if (at === 'hub') { if (!a) return R(401, undefined, { 'www-authenticate': 'Bearer realm="https://auth.docker.io/token",service="registry.docker.io",scope="repository:x:pull"' }); if (priv && a !== 'Bearer MINE') return R(401); if (w.hub === '429' && a !== 'Bearer MINE') return R(429); if (w.hub === 'get429' && method === 'GET' && kind === 'manifests' && a !== 'Bearer MINE') return R(429); }
    if (kind === 'blobs') return have.has(ref) ? R(307, undefined, { location: 'https://store.example/blobs/' + ref }) : R(404);
    const b = ref === 'latest' ? (priv ? secret.idx : w.tag.idx) : have.get(ref); return b ? R(200, b, { 'docker-content-digest': sha(b) }) : R(404);
  };
  const IMAGES = { store, async head(k) { const o = store.get(k); return o ? { size: o.b.length } : null; },
    async get(k, { range } = {}) { const o = store.get(k); if (!o) return null; const b = range ? o.b.subarray(range.offset, range.offset + range.length) : o.b, r = new Response(b); return { size: o.b.length, uploaded: o.at, body: r.body, text: () => r.text(), arrayBuffer: () => r.arrayBuffer() }; },
    async put(k, v, { sha256 } = {}) { const b = Buffer.from(await new Response(v).arrayBuffer()); if (sha256 && sha(b) !== 'sha256:' + sha256) throw new Error('checksum'); store.set(k, { b, at: new Date(w.clock) }); } };
  const c = ociCache({ fetch: web, now: () => w.clock }); w.store = store;
  w.get = async (path, headers = {}, e = {}) => { const r = await c.onRequestGet({ request: new Request('https://site.example/oci/v2/' + path, { headers: { 'sec-fetch-site': 'same-origin', ...headers } }), env: { IMAGES, ...env, ...e }, waitUntil: (p) => w.waits.push(p) }); r.b = Buffer.from(await r.arrayBuffer()); return r; };
  w.settle = async () => { await Promise.all(w.waits.splice(0)); }; w.from = (at, f = () => true) => w.log.filter((x) => x.at === at && f(x)).length;
  return w;
}
const A = { DOCKERHUB_USER: 'us', DOCKERHUB_TOKEN: 'tok' }, L = 'library/nginx/', counted = (w) => w.from('hub', (x) => x.method === 'GET' && x.kind === 'manifests' && x.auth);
let w = world(), r = await w.get(L + 'manifests/latest'); await w.settle();
ok(r.status === 200 && r.b.equals(one.idx) && r.headers.get('x-lot-from') === 'mirror' && counted(w) === 0, 'manifest by tag, nothing counted'); ok(r.headers.get('content-type') === 'application/json' && /sandbox/.test(r.headers.get('content-security-policy')) && r.headers.get('x-content-type-options') === 'nosniff', 'never shown as a page');
w.log.length = 0; r = await w.get(L + 'manifests/latest'); ok(r.headers.get('x-lot-from') === 'cache' && !w.log.length, 'second time asks nobody');
w.clock += 6 * 60e3; w.tag = two; r = await w.get(L + 'manifests/latest'); await w.settle(); ok(r.b.equals(two.idx), 'a moved tag is noticed after five minutes');
w.clock += 6 * 60e3; w.hub = '429'; r = await w.get(L + 'manifests/latest'); ok(r.status === 200 && r.b.equals(two.idx), 'Docker Hub busy: last version seen');
ok((await w.get('library/other/manifests/latest')).status === 503, 'busy and never seen: page goes its own way'); w.log.length = 0; await w.get('library/other/manifests/latest'); ok(!w.log.length, 'a refusal is remembered'); w.clock += 11 * 60e3; w.hub = 'ok'; ok((await w.get('library/other/manifests/latest')).status === 200, 'for ten minutes');

w = world(); r = await w.get(L + 'blobs/' + sha(big), { range: 'bytes=0-4194303' }); const r2 = await w.get(L + 'blobs/' + sha(big), { range: 'bytes=4194304-8388607' }); ok(r.status === 206 && r.b.equals(big.subarray(0, 4194304)) && r2.b.equals(big.subarray(4194304, 8388608)), 'ranges on first use');
await w.settle(); ok(w.from('store', (x) => !x.range) === 1 && w.store.get('blobs/' + sha(big)).b.equals(big), 'stored once'); ok(w.log.every((x) => x.at !== 'store' || !x.auth), 'no token for the storage host');
w.log.length = 0; r = await w.get(L + 'blobs/' + sha(big), { range: 'bytes=8388608-99999999' }); ok(r.status === 206 && r.b.equals(big.subarray(8388608)) && r.headers.get('content-range') === `bytes 8388608-${big.length - 1}/${big.length}` && !w.log.length, 'then from storage'); r = await w.get(L + 'blobs/' + sha(big)); ok(r.status === 200 && r.b.equals(big), 'whole');
ok((await w.get(L + 'blobs/' + sha(big), { range: 'bytes=99999999-' })).status === 416 && (await w.get(L + 'blobs/' + sha(big), { range: 'bytes=5-2' })).status === 416, 'bad ranges');
w = world({ tamper: true }); await w.get(L + 'blobs/' + sha(big), { range: 'bytes=0-99' }); await w.get(L + 'blobs/' + sha(tar0)); await w.settle(); ok(w.store.size === 0, 'a wrong layer is not kept');

w = world({ mirror: false, env: A }); r = await w.get(L + 'manifests/latest'); ok(r.headers.get('x-lot-from') === 'hub' && w.from('auth', (x) => x.auth === 'Basic ' + btoa('us:tok')) === 1 && w.from('hub', (x) => x.auth === 'Bearer MINE') === 1, 'shared account for the counted request only'); ok(w.log.every((x) => !x.auth.startsWith('Basic') || x.at === 'auth'), 'account goes to the sign-in address only');
w = world({ mirror: false, hub: 'get429' }); ok((await w.get(L + 'manifests/latest')).status === 503, 'limit reached without an account'); w = world({ mirror: false, hub: 'get429', env: A }); ok((await w.get(L + 'manifests/latest')).status === 200, 'limit reached: the account helps');
w = world({ mirror: false, account: 'bad', env: A }); ok((await w.get(L + 'manifests/latest')).status === 200, 'a broken account does not break public images');
w = world({ mirror: false, env: A }); const P = 'me/private/'; ok((await w.get(P + 'manifests/latest')).status === 404 && (await w.get(P + 'manifests/' + sha(secret.man))).status === 404 && (await w.get(P + 'blobs/' + sha(secret.conf))).status === 404 && !w.from('auth', (x) => x.auth), 'private images the account can see stay private'); await w.settle(); ok(w.store.size === 0, 'and are not stored');

w = world(); for (const [h, what] of [[{ 'sec-fetch-site': 'cross-site' }, 'another site'], [{ 'sec-fetch-site': 'none' }, 'opened directly']]) ok((await w.get(L + 'manifests/latest', h)).status === 403, what);
ok((await w.get(L + 'manifests/latest', {}, { IMAGES: undefined })).status === 503, 'no bucket'); for (const p of ['../x/manifests/latest', 'UPPER/x/manifests/latest', 'nginx/manifests/latest', L + 'blobs/latest', L + 'manifests/a%20b', L + 'tags/list']) ok((await w.get(p)).status === 404, 'refused: ' + p); ok(!w.log.length, 'none of these asked a registry');

const SITE = 'https://site.example/oci/v2/', page = (w, down) => { const log = []; return { log, http: async (url, { headers = {}, onData, method = 'GET' } = {}) => { log.push(url); let s, h, b; if (url.startsWith(SITE)) { if (down && down(url)) return { status: 503, headers: new Headers(), body: new Uint8Array() }; const r = await w.get(url.slice(SITE.length), headers); await w.settle(); [s, h, b] = [r.status, r.headers, r.b]; } else { const r = await w.relay(url, { headers, method }); [s, h, b] = [r.status, r.headers, Buffer.from(await r.arrayBuffer())]; } if (onData && (s === 200 || s === 206)) onData(new Uint8Array(b), s); return { status: s, headers: h, body: new Uint8Array(b) }; } }; };
const pull = async (p, ref = 'nginx', auth) => { const resolved = await O.resolve(ref, { http: p.http, auth, cache: SITE }); return O.pull(ref, { http: p.http, resolved }); };
{ // the page: everything from the cache, and its own way when the cache fails
  const w = world(), p = page(w); w.relay = async () => { throw new Error('the relay was used'); }; const im = await pull(p); ok(im.digest === sha(one.man) && p.log.every((u) => u.startsWith(SITE)), 'the page pulls without the relay');
  const o = world(); const asked = []; o.relay = async (url, { headers, method }) => { asked.push(url); const ref = url.split('/').pop(), b = ref === 'latest' ? one.idx : have.get(ref); return new Response(method === 'HEAD' ? null : b, { headers: { 'docker-content-digest': sha(b) } }); };
  ok((await pull(page(o, () => true))).digest === sha(one.man) && asked.some((u) => /mirror/.test(u)), 'cache down: mirror through the relay'); asked.length = 0; ok((await pull(page(o, (u) => /blobs/.test(u)))).digest === sha(one.man) && asked.some((u) => /blobs/.test(u)), 'layers missing in the cache');
  const q = world({ hub: '429' }); asked.length = 0; q.relay = o.relay; const pq = page(q); ok((await pull(pq)).digest === sha(one.man) && asked.length === 1 && /hub|registry-1/.test(asked[0]) && pq.log.filter((u) => u.startsWith(SITE)).length > 3, 'Docker Hub refuses the cache: the page looks the tag up, the rest comes from the cache');
  const mine = page(o); await pull(mine, 'me/app', { user: 'me', token: 't' }).catch(() => {}); ok(!mine.log.some((u) => u.startsWith(SITE)), 'signed in with an own account: our cache is not told'); const gh = page(o); await O.resolve('ghcr.io/a/b', { http: gh.http, cache: SITE }).catch(() => {}); ok(!gh.log.some((u) => u.startsWith(SITE)), 'other registries: not through the cache');
}
console.log('image cache:', n, 'checks,', bad, 'bad'); process.exit(bad ? 1 : 0);
