// shell/lot-oci.js
//
// Container images without a container engine: download an OCI / Docker image
// from its registry, merge the layers, and lay the result out as one EROFS
// disk that the guest mounts read-only under an overlay.
//
//   const img = await LotOci.pull('redis:alpine', { http, progress });
//   img.disk    Uint8Array, an EROFS file system
//   img.config  { Env, Cmd, Entrypoint, WorkingDir, User, ExposedPorts, ... }
//
// `http` does the transfers, because registries refuse browser fetches (no
// CORS): wasm.html passes one that runs TLS in the page over the relay, tests
// pass one built on fetch. http(url, { headers, onData }) resolves to
// { status, headers: Headers, body: Uint8Array } after following no
// redirects; with onData a 200 or 206 body is streamed there instead. `method`
// may be HEAD.
//
// Docker Hub counts downloads per network address, and everyone here shares the
// relay's. Asking it which version a tag is (HEAD) is not counted, so that is
// all it is asked: the image itself comes from Google's public mirror, by
// checksum, and from Docker Hub only if the mirror does not have it. With
// `auth` { user, token } Docker Hub is used alone, on that person's account.
//
// Every blob is checked against its sha256 before it is used.
(function () {
  'use strict';
  if (globalThis.LotOci) return;

  const enc = new TextEncoder(), dec = new TextDecoder();
  const BLK = 4096;

  // ── References ────────────────────────────────────────────────────────────
  // "redis", "redis:alpine", "user/app:1", "ghcr.io/owner/app@sha256:…"
  function parseRef(ref) {
    let s = String(ref || '').trim().replace(/^docker:\/\//, '');
    let digest = '', tag = '', host = 'docker.io';
    const at = s.indexOf('@');
    if (at >= 0) { digest = s.slice(at + 1); s = s.slice(0, at); }
    const slash = s.indexOf('/');
    const first = slash < 0 ? '' : s.slice(0, slash);
    if (first && (/[.:]/.test(first) || first === 'localhost')) { host = first; s = s.slice(slash + 1); }
    const colon = s.lastIndexOf(':');
    if (colon >= 0) { tag = s.slice(colon + 1); s = s.slice(0, colon); }
    if (host === 'index.docker.io' || host === 'registry-1.docker.io') host = 'docker.io';
    if (host === 'docker.io' && !s.includes('/')) s = 'library/' + s;
    if (!/^[a-z0-9]+([._-]+[a-z0-9]+)*(\/[a-z0-9]+([._-]+[a-z0-9]+)*)*$/.test(s) ||
        !/^[A-Za-z0-9.-]+(:\d+)?$/.test(host) ||
        (tag && !/^[A-Za-z0-9_][A-Za-z0-9_.-]{0,127}$/.test(tag)) ||
        (digest && !/^sha256:[a-f0-9]{64}$/.test(digest))) throw new Error('not an image name: ' + ref);
    if (!tag && !digest) tag = 'latest';
    const short = (host === 'docker.io' ? s.replace(/^library\//, '') : host + '/' + s) +
                  (digest ? '@' + digest : ':' + tag);
    return { host, repo: s, tag, digest, name: short,
             api: 'https://' + (host === 'docker.io' ? 'registry-1.docker.io' : host) + '/v2/' + s };
  }

  // ── Registry ──────────────────────────────────────────────────────────────
  const ACCEPT = ['application/vnd.oci.image.index.v1+json', 'application/vnd.docker.distribution.manifest.list.v2+json',
                  'application/vnd.oci.image.manifest.v1+json', 'application/vnd.docker.distribution.manifest.v2+json'].join(', ');

  const hex = (buf) => [...new Uint8Array(buf)].map((b) => b.toString(16).padStart(2, '0')).join('');
  async function check(bytes, digest, what) {
    const got = 'sha256:' + hex(await crypto.subtle.digest('SHA-256', bytes));
    if (got !== digest) throw new Error(what + ' does not match its checksum');
  }

  const MIRROR = 'https://mirror.gcr.io/v2/';
  const basic = (a) => 'Basic ' + btoa(String.fromCharCode(...enc.encode(a.user + ':' + a.token)));

  function client(http, r, auth) {
    let token = '';
    async function login(challenge) {
      const m = /^Bearer\s+(.*)$/i.exec(challenge || '');
      if (!m) throw new Error(r.host + ' needs a sign-in, which is not supported');
      const p = {};
      for (const x of m[1].matchAll(/(\w+)="([^"]*)"/g)) p[x[1]] = x[2];
      if (!/^https:\/\//.test(p.realm || '')) throw new Error(r.host + ' sent an unusable token address');
      const u = new URL(p.realm);
      if (p.service) u.searchParams.set('service', p.service);
      u.searchParams.set('scope', p.scope || 'repository:' + r.repo + ':pull');
      // The person's own token is for Docker Hub's sign-in address and nothing else.
      const mine = auth && r.host === 'docker.io' && u.host === 'auth.docker.io';
      const t = await http(u.href, { headers: mine ? { Authorization: basic(auth) } : {} });
      if (mine && t.status === 401) throw new Error('Docker Hub did not accept the sign-in; check the user name and access token');
      if (t.status !== 200) throw new Error(r.name + ': not found, or private (sign-in HTTP ' + t.status + ')');
      const j = JSON.parse(dec.decode(t.body));
      token = j.token || j.access_token || '';
    }
    // One GET with token handling and redirects. The token goes to the
    // registry only, never to the storage host it redirects to.
    async function get(url, headers, onData, method) {
      const origin = new URL(r.api).origin;
      for (let hop = 0, logins = 0; hop < 8; hop++) {
        const h = { ...headers };
        if (token && new URL(url).origin === origin) h.Authorization = 'Bearer ' + token;
        const a = await http(url, { headers: h, onData, ...(method ? { method } : {}) });
        if (a.status === 401 && !logins++ && new URL(url).origin === origin) { await login(a.headers.get('www-authenticate')); continue; }
        if (a.status >= 300 && a.status < 400 && a.headers.get('location')) {
          url = new URL(a.headers.get('location'), url).href;
          if (!url.startsWith('https://')) throw new Error(r.host + ' redirected to an unencrypted address');
          continue;
        }
        if (a.status === 429) throw Object.assign(new Error(r.host === 'docker.io' && !auth ? 'Docker Hub allows no more downloads from our shared address right now; sign in to Docker Hub with your own account, or try again in an hour' : r.host + ' says too many downloads; try again later'), { busy: true });
        if (a.status === 401 || a.status === 403 || a.status === 404) throw new Error(r.name + ': not found, or private (HTTP ' + a.status + ')');
        if (a.status !== 200 && a.status !== 206) throw new Error(r.host + ' answered HTTP ' + a.status);
        return a;
      }
      throw new Error('too many redirects from ' + r.host);
    }
    return { get };
  }

  async function manifest(c, r) {
    const ask = async (what, from = r.api) => {
      const a = await c.get(from + '/manifests/' + what, { Accept: ACCEPT });
      const digest = 'sha256:' + hex(await crypto.subtle.digest('SHA-256', a.body));
      if (what.startsWith('sha256:') && what !== digest) throw new Error('image description does not match its checksum');
      return { digest, json: JSON.parse(dec.decode(a.body)) };
    };
    // From our own cache or the mirror if they have exactly this; r.from is then where the layers come from too.
    const fetchIt = async (digest) => {
      for (const at of [r.cache, r.mirror]) if (at) try { const x = await ask(digest, at); r.from = at; return x; } catch (_) { r.from = ''; if (at === r.cache) r.cache = ''; }
      return ask(digest);
    };
    let want = r.digest, m;
    if (!want && r.cache) try { m = await ask(r.tag, r.cache); r.from = r.cache; } catch (_) {}      // no cache here, or it could not look the tag up: then ask it by checksum below
    if (!m && !want && r.mirror) {
      try { want = (await c.get(r.api + '/manifests/' + r.tag, { Accept: ACCEPT }, undefined, 'HEAD')).headers.get('docker-content-digest') || ''; }
      catch (e) { if (!e.busy) throw e; m = await ask(r.tag, r.mirror).catch(() => { throw e; }); r.from = r.mirror; }
    }
    if (!m) m = await (/^sha256:[a-f0-9]{64}$/.test(want) ? fetchIt(want) : ask(r.tag));
    if (Array.isArray(m.json.manifests)) {
      const fit = m.json.manifests.filter((x) => x.platform && x.platform.os === 'linux' && x.platform.architecture === 'amd64');
      const pick = fit.find((x) => !x.platform.variant || x.platform.variant === 'v1') || fit[0];
      if (!pick) throw new Error(r.name + ' has no linux/amd64 version');
      m = await fetchIt(pick.digest);
    }
    if (!Array.isArray(m.json.layers) || !m.json.config) throw new Error(r.name + ': unsupported image format');
    return m;
  }

  // A blob in parallel ranges: one relay stream is slow, several are not.
  // Falls back to a plain GET when the storage ignores ranges.
  const PART = 4 << 20, LANES = 6;
  async function blob(c, r, d, size, onBytes) {
    const out = new Uint8Array(size);
    const fetchPart = async (from, to, tries = 4) => {
      for (let t = 1; ; t++) {
        let at = from; const url = ((t === 1 || t === 2 && r.from !== r.cache ? r.from : t === 2 && r.mirror) || r.api) + '/blobs/' + d;     // the cache or the mirror may have let go of a layer
        try {
          const a = await c.get(url, from === 0 && to === size ? {} : { Range: 'bytes=' + from + '-' + (to - 1) }, (b, status) => {
            if (status === 200 && from > 0) throw Object.assign(new Error('ranges ignored'), { whole: true });
            if (at + b.length > to) { if (status === 200) throw Object.assign(new Error('ranges ignored'), { whole: true }); throw new Error('too much data'); }
            out.set(b, at); at += b.length; onBytes(b.length);
          });
          if (at !== to) throw new Error('the download ended early');
          return a;
        } catch (e) {
          onBytes(from - at);
          if (e.whole || t >= tries) throw e;
          await new Promise((ok) => setTimeout(ok, 400 * t));
        }
      }
    };
    if (size <= PART) await fetchPart(0, size);
    else {
      let next = 0, dead = null;
      const lane = async () => { while (next < size && !dead) { const a = next; next += PART; try { await fetchPart(a, Math.min(size, a + PART)); } catch (e) { dead = dead || e; } } };
      await Promise.all(Array.from({ length: LANES }, lane));
      if (dead && dead.whole) await fetchPart(0, size); else if (dead) throw dead;
    }
    await check(out, d, 'a layer of ' + r.name);
    return out;
  }

  // ── Layers ────────────────────────────────────────────────────────────────
  async function inflate(bytes) {
    if (bytes[0] === 0x28 && bytes[1] === 0xB5 && bytes[2] === 0x2F && bytes[3] === 0xFD) throw new Error('this image uses zstd layers, which are not supported yet');
    if (bytes[0] !== 0x1F || bytes[1] !== 0x8B) return bytes;
    const parts = []; let n = 0;
    const rd = new Blob([bytes]).stream().pipeThrough(new DecompressionStream('gzip')).getReader();
    for (;;) { const { done, value } = await rd.read(); if (done) break; parts.push(value); n += value.length; }
    const out = new Uint8Array(n); let o = 0;
    for (let i = 0; i < parts.length; i++) { out.set(parts[i], o); o += parts[i].length; parts[i] = null; }
    return out;
  }

  const S_DIR = 0o040000, S_REG = 0o100000, S_LNK = 0o120000, S_CHR = 0o020000, S_BLK = 0o060000, S_FIFO = 0o010000;
  const newDir = (mode = 0o755) => ({ mode: S_DIR | mode, uid: 0, gid: 0, mtime: 0, kids: new Map() });
  const isDir = (n) => !!n && !!n.kids;
  const split = (p) => { const o = []; for (const s of p.split('/')) { if (!s || s === '.') continue; if (s === '..') throw new Error('a layer contains an unsafe path: ' + p); o.push(s); } return o; };

  // Symlinked directories are followed, as unpacking onto a real disk would
  // (/var/run -> /run), but always inside the image.
  function dirAt(root, parts, make) {
    let stack = [root], todo = parts.slice(), hops = 0;
    while (todo.length) {
      const s = todo.shift(); if (!s || s === '.') continue;
      if (s === '..') { if (stack.length > 1) stack.pop(); continue; }
      const cur = stack[stack.length - 1]; let k = cur.kids.get(s);
      if (k && (k.mode & 0o170000) === S_LNK) {
        if (++hops > 40) return null;
        const t = dec.decode(k.data); if (t[0] === '/') stack = [root];
        todo = t.split('/').concat(todo); continue;
      }
      if (!isDir(k)) { if (!make) return null; k = newDir(); cur.kids.set(s, k); }
      stack.push(k);
    }
    return stack[stack.length - 1];
  }

  function untar(root, t) {
    const str = (o, n) => { let e = o; while (e < o + n && t[e]) e++; return dec.decode(t.subarray(o, e)); };
    const num = (o, n) => {
      if (t[o] & 0x80) { let v = t[o] & 0x7F; for (let i = 1; i < n; i++) v = v * 256 + t[o + i]; return v; }
      return parseInt(str(o, n).trim(), 8) || 0;
    };
    const fresh = new Set();      // added by this layer: an opaque marker must not remove them
    let pax = {}, longName = '', longLink = '';
    for (let o = 0; o + 512 <= t.length;) {
      if (!t[o]) { o += 512; continue; }
      let size = num(o + 124, 12); const type = String.fromCharCode(t[o + 156] || 48), at = o + 512;
      if (type !== 'x' && type !== 'g' && pax.size) size = +pax.size;
      if (at + size > t.length) throw new Error('a layer is cut off');
      o = at + Math.ceil(size / 512) * 512;
      if (type === 'x') {
        for (let p = at; p < at + size;) {
          let sp = p; while (t[sp] !== 32 && sp < at + size) sp++;
          const len = +dec.decode(t.subarray(p, sp)); if (!(len > 0)) break;
          const rec = dec.decode(t.subarray(sp + 1, p + len - 1)), eq = rec.indexOf('='); pax[rec.slice(0, eq)] = rec.slice(eq + 1); p += len;
        }
        continue;
      }
      if (type === 'g') continue;
      if (type === 'L') { longName = str(at, size); continue; }
      if (type === 'K') { longLink = str(at, size); continue; }
      const h = o - Math.ceil(size / 512) * 512 - 512;
      const ustar = str(h + 257, 5) === 'ustar', pre = ustar && t[h + 262] === 0 ? str(h + 345, 155) : '';
      const name = pax.path || longName || (pre ? pre + '/' : '') + str(h, 100), link = pax.linkpath || longLink || str(h + 157, 100);
      const meta = { mode: num(h + 100, 8) & 0o7777, uid: +(pax.uid || num(h + 108, 8)), gid: +(pax.gid || num(h + 116, 8)), mtime: Math.max(0, Math.floor(+(pax.mtime || num(h + 136, 12)))) };
      pax = {}; longName = longLink = '';
      const parts = split(name);
      if (!parts.length) { Object.assign(root, meta, { mode: S_DIR | meta.mode }); continue; }
      const base = parts.pop(), dir = dirAt(root, parts, true);
      if (!dir) throw new Error('a layer contains a looping path: ' + name);
      if (base === '.wh..wh..opq') { for (const [k, v] of dir.kids) if (!fresh.has(v)) dir.kids.delete(k); continue; }
      if (base.startsWith('.wh.')) { const v = dir.kids.get(base.slice(4)); if (v && !fresh.has(v)) dir.kids.delete(base.slice(4)); continue; }
      let n;
      if (type === '5') {
        const old = dir.kids.get(base);
        if (isDir(old)) { Object.assign(old, meta, { mode: S_DIR | meta.mode }); continue; }
        n = { ...meta, mode: S_DIR | meta.mode, kids: new Map() };
      } else if (type === '1') {
        const lp = split(link), lb = lp.pop(), ld = dirAt(root, lp, false); n = ld && ld.kids.get(lb);
        if (!n || isDir(n)) throw new Error('a layer links to a missing file: ' + link);
      } else if (type === '2') n = { ...meta, mode: S_LNK | 0o777, data: enc.encode(link) };
      else if (type === '3' || type === '4') n = { ...meta, mode: (type === '3' ? S_CHR : S_BLK) | meta.mode, rdev: dev(num(h + 329, 8), num(h + 337, 8)) };
      else if (type === '6') n = { ...meta, mode: S_FIFO | meta.mode };
      else if (type === '0' || type === '7') n = { ...meta, mode: S_REG | meta.mode, data: t.subarray(at, at + size) };
      else continue;
      fresh.add(n); dir.kids.set(base, n);
    }
  }
  const dev = (ma, mi) => ((mi & 0xFF) | (ma << 8) | ((mi & ~0xFF) << 12)) >>> 0;

  // ── EROFS writer ──────────────────────────────────────────────────────────
  // Uncompressed, 4 KiB blocks, 64-byte inodes. Small files, links and
  // directories sit right behind their inode; everything else gets whole
  // blocks after the metadata.
  const INLINE = 2048;
  // With asBlob, files go into a Blob one by one: a big image never needs its
  // whole size in one array, of which a page cannot always have one.
  function makeErofs(root, asBlob) {
    const inodes = [], seen = new Map();
    const names = (d) => d.names || (d.names = [...d.kids].map(([k, n]) => ({ b: enc.encode(k), n })).concat([{ b: enc.encode('.'), n: d }, { b: enc.encode('..'), n: null }]).sort((x, y) => cmp(x.b, y.b)));
    const cmp = (a, b) => { const l = Math.min(a.length, b.length); for (let i = 0; i < l; i++) if (a[i] !== b[i]) return a[i] - b[i]; return a.length - b.length; };
    const walk = (n, up) => {
      let e = seen.get(n);
      if (e) { e.links++; return e; }
      e = { n, up: up || n, links: isDir(n) ? 2 : 1, size: 0, blocks: null }; seen.set(n, e); inodes.push(e);
      if (isDir(n)) {
        e.blocks = []; let cur = [], used = 0;
        for (const x of names(n)) {
          if (x.b.length > 255) throw new Error('a file name in the image is too long');
          const need = 12 + x.b.length; if (used + need > BLK) { e.blocks.push(cur); cur = []; used = 0; } cur.push(x); used += need;
        }
        e.blocks.push(cur); e.size = (e.blocks.length - 1) * BLK + used;
        for (const k of n.kids.values()) { if (isDir(k)) e.links++; }
      } else e.size = n.data ? n.data.length : 0;
      return e;
    };
    // breadth first without recursion: images nest deeply
    walk(root, root);
    for (let i = 0; i < inodes.length; i++) if (isDir(inodes[i].n)) for (const k of inodes[i].n.kids.values()) walk(k, inodes[i].n);

    let at = 0;
    for (const e of inodes) {
      e.inline = e.size > 0 && e.size <= INLINE;
      const len = 64 + (e.inline ? e.size : 0);
      if (e.inline ? (at % BLK) + len > BLK : (at % BLK) + 64 > BLK) at = Math.ceil(at / BLK) * BLK;
      e.at = at; at = Math.ceil((at + len) / 32) * 32;
    }
    let blk = 1 + Math.ceil(at / BLK);
    const place = (dirs) => { for (const e of inodes) if (e.size && !e.inline && isDir(e.n) === dirs) { e.blk = blk; blk += Math.ceil(e.size / BLK); } };
    place(true); const files = blk; place(false);
    if (blk * BLK > 0x7FFF0000) throw new Error('this image is too large (' + Math.round(blk / 256) + ' MB unpacked)');

    const out = new Uint8Array((asBlob ? files : blk) * BLK), v = new DataView(out.buffer), parts = [out], pad = new Uint8Array(BLK);
    const sb = 1024;
    v.setUint32(sb, 0xE0F5E1E2, true); out[sb + 12] = 12;
    v.setUint16(sb + 14, 0, true); v.setUint32(sb + 16, inodes.length, true);
    v.setUint32(sb + 36, blk, true); v.setUint32(sb + 40, 1, true);
    const TYPE = { [S_REG]: 1, [S_DIR]: 2, [S_CHR]: 3, [S_BLK]: 4, [S_FIFO]: 5, [S_LNK]: 7 };
    inodes.forEach((e, ino) => {
      const n = e.n, p = BLK + e.at;
      v.setUint16(p, 1 | (e.inline ? 2 << 1 : 0), true);
      v.setUint16(p + 4, n.mode, true); v.setUint32(p + 8, e.size, true);
      v.setUint32(p + 16, n.rdev !== undefined ? n.rdev : e.blk || 0, true); v.setUint32(p + 20, ino + 1, true);
      v.setUint32(p + 24, n.uid, true); v.setUint32(p + 28, n.gid, true);
      v.setUint32(p + 32, n.mtime >>> 0, true); v.setUint32(p + 36, Math.floor(n.mtime / 4294967296), true); v.setUint32(p + 44, e.links, true);
      const d = e.inline ? p + 64 : (e.blk || 0) * BLK;
      if (!e.size) return;
      if (!isDir(n)) {
        if (asBlob && !e.inline) { parts.push(n.data); if (e.size % BLK) parts.push(pad.subarray(e.size % BLK)); } else out.set(n.data, d);
        return;
      }
      e.blocks.forEach((list, b) => {
        let q = d + b * BLK, no = list.length * 12; const s = q;
        for (const x of list) {
          const t = x.n || e.up;
          v.setUint32(q, seen.get(t).at / 32, true); v.setUint16(q + 8, no, true); out[q + 10] = TYPE[t.mode & 0o170000] || 0;
          out.set(x.b, s + no); no += x.b.length; q += 12;
        }
      });
    });
    return asBlob ? new Blob(parts) : out;
  }

  // A small disk from { path: string | Uint8Array | { data, mode } }.
  function diskOf(files) {
    const root = newDir();
    for (const [p, f] of Object.entries(files)) {
      const parts = split(p), base = parts.pop(), spec = typeof f === 'string' || f instanceof Uint8Array ? { data: f } : f;
      dirAt(root, parts, true).kids.set(base, { mode: S_REG | (spec.mode || 0o644), uid: 0, gid: 0, mtime: 0, data: typeof spec.data === 'string' ? enc.encode(spec.data) : spec.data });
    }
    return makeErofs(root);
  }

  // ── Pull ──────────────────────────────────────────────────────────────────
  async function resolve(ref, { http, auth = null, cache = '' }) {
    const r = parseRef(ref), c = client(http, r, auth); if (r.host === 'docker.io' && !auth) { r.mirror = MIRROR + r.repo; r.cache = cache && cache + r.repo; }
    const m = await manifest(c, r);
    return { r, c, m };
  }
  async function pull(ref, { http, progress = () => {}, resolved }) {
    const { r, c, m } = resolved || await resolve(ref, { http });
    const layers = m.json.layers, total = layers.reduce((a, l) => a + l.size, 0);
    for (const l of layers) if (/foreign|nondistributable/.test(l.mediaType || '')) throw new Error(r.name + ' has layers that only its vendor distributes');
    const conf = JSON.parse(dec.decode(await blob(c, r, m.json.config.digest, m.json.config.size, () => {})));
    let got = 0; const root = newDir();
    progress({ phase: 'download', done: 0, total });
    for (const [i, l] of layers.entries()) {
      const b = await blob(c, r, l.digest, l.size, (n) => { got += n; progress({ phase: 'download', done: got, total, layer: i + 1, layers: layers.length }); });
      untar(root, await inflate(b));
    }
    progress({ phase: 'build', done: total, total });
    for (const d of ['proc', 'sys', 'dev', 'tmp', 'etc']) if (!root.kids.has(d)) root.kids.set(d, newDir(d === 'tmp' ? 0o1777 : 0o755));
    const disk = makeErofs(root, true);
    return { name: r.name, digest: m.digest, created: conf.created || '', download: total, config: conf.config || {}, disk };
  }

  // ── What to run ───────────────────────────────────────────────────────────
  // opts: { cmd: [..], entrypoint: [..], env: ['K=V'], user, workdir }
  function runSpec(config, opts = {}) {
    const list = (x) => (Array.isArray(x) ? x : x ? ['/bin/sh', '-c', x] : []);
    const argv = [...(opts.entrypoint ? list(opts.entrypoint) : list(config.Entrypoint)),
                  ...(opts.cmd && opts.cmd.length ? opts.cmd : opts.entrypoint ? [] : list(config.Cmd))];
    const env = new Map();
    for (const e of [...(config.Env || []), ...(opts.env || [])]) { const i = e.indexOf('='); if (i > 0) env.set(e.slice(0, i), e.slice(i + 1)); }
    return { argv, env: [...env].map(([k, v]) => k + '=' + v), user: opts.user || config.User || '', cwd: opts.workdir || config.WorkingDir || '/' };
  }
  const specFile = (root, s) => {
    const f = [root, s.user, s.cwd, String(s.env.length), ...s.env, ...s.argv];
    if (f.some((x) => x.includes('\0'))) throw new Error('a setting contains a NUL byte');
    return enc.encode(f.join('\0') + '\0');
  };
  // Split a typed command the way a shell would: quotes and backslashes only.
  function splitArgs(s) {
    const out = []; let cur = '', on = false, q = '';
    for (let i = 0; i < s.length; i++) {
      const ch = s[i];
      if (q) { if (ch === q) q = ''; else if (ch === '\\' && q === '"' && /["\\$`]/.test(s[i + 1] || '')) cur += s[++i]; else cur += ch; }
      else if (ch === '"' || ch === "'") { q = ch; on = true; }
      else if (ch === '\\' && i + 1 < s.length) { cur += s[++i]; on = true; }
      else if (/\s/.test(ch)) { if (on) { out.push(cur); cur = ''; on = false; } }
      else { cur += ch; on = true; }
    }
    if (q) throw new Error('a quote is not closed in: ' + s);
    if (on) out.push(cur);
    return out;
  }

  // ── The guest's side ──────────────────────────────────────────────────────
  // The second disk: the emulator, what to run, and the script that runs it.
  // Written for the guest's shell (hush): no $(...) with parentheses inside.
  const START = String.raw`#!/bin/sh
# Mounts the image (/dev/vdc) under a writable layer and starts its program.
L=/run/lot; C=/var/lib/lot-container; R=$C/root; B=/usr/local/bin
read NAME < $L/name; read MODE < $L/mode; H="$NAME"; [ -e $L/hostname ] && read H < $L/hostname
if [ ! -d $R/proc/1 ]; then
  mkdir -p $C/image $C/rw/up $C/rw/work $R $B
  mount -t erofs -o ro /dev/vdc $C/image && mount -t overlay -o lowerdir=$C/image,upperdir=$C/rw/up,workdir=$C/rw/work overlay $R || { echo "container: cannot mount the image"; exit 1; }
  mount -t proc proc $R/proc; mount -t sysfs sys $R/sys; mount -t devtmpfs dev $R/dev; mkdir -p $R/dev/pts $R/dev/shm; chmod 1777 $R/dev/shm
  mount -t devpts -o ptmxmode=0666 devpts $R/dev/pts
  [ -e $R/dev/fd ] || ln -s /proc/self/fd $R/dev/fd; [ -e $R/dev/stdin ] || ln -s /proc/self/fd/0 $R/dev/stdin
  [ -e $R/dev/stdout ] || ln -s /proc/self/fd/1 $R/dev/stdout; [ -e $R/dev/stderr ] || ln -s /proc/self/fd/2 $R/dev/stderr
  hostname "$H"; cp /etc/resolv.conf $R/etc/resolv.conf; cp /etc/hosts $R/etc/hosts; echo "127.0.0.1 localhost $H" >> $R/etc/hosts; echo "$H" > $R/etc/hostname
  [ -e $L/hosts ] && cat $L/hosts >> $R/etc/hosts
  [ -e $L/files ] && while read F M P; do dirname "$R$P" > /tmp/.ctr-dir; read D < /tmp/.ctr-dir; mkdir -p "$D"; cat $L/$F > "$R$P"; chmod $M "$R$P"; done < $L/files
  ip link set lo up 2>/dev/null
  # MariaDB and MySQL give their first setup 30 tries of a second; too few here. Ten times that.
  E=$R/usr/local/bin/docker-entrypoint.sh; [ -e $L/patient ] && [ -f $E ] && sed -i 's/in {30[.][.]0}/in {300..0}/' $E
  M=/proc/sys/fs/binfmt_misc; [ -e $M/register ] || mount -t binfmt_misc none $M
  [ -e $M/x86_64 ] && echo -1 > $M/x86_64
  echo ':x86_64:M::\x7fELF\x02\x01\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\x3e\x00:\xff\xff\xff\xff\xff\xfe\xfe\x00\xff\xff\xff\xff\xff\xff\xff\xff\xfe\xff\xff\xff:'$L'/kx86:F' > $M/register
  [ -e $L/agent ] && setsid $L/kx86 --agent 61099 $L/agent $R < /dev/null > /dev/null 2>&1 &
  echo '#!/bin/sh
# run a command in the container: lot-exec sh
[ $# = 0 ] && set -- sh
exec /run/lot/kx86 --container /run/lot/spec -- "$@"' > $B/lot-exec
  echo '#!/bin/sh
# the output of the container: lot-logs [-f]
[ "$1" = -f ] && exec tail -n 200 -f /var/log/container.log
exec cat /var/log/container.log' > $B/lot-logs
  chmod 755 $B/lot-exec $B/lot-logs
fi
# Volumes: /dev/vde and up. A new one starts with what the image has in its place.
[ -e $L/volumes ] && while read D F P; do
  V=/var/lib/lot-volumes/$D; mkdir -p $V
  if ! mountpoint -q $V; then mount -t ext4 -o noatime,noinit_itable /dev/$D $V || { echo "[container] $NAME stopped with code 125"; echo "cannot mount the volume for $P"; exit 1; }; fi
  if [ ! -e $V/data ]; then
    rm -rf $V/new; if [ $F = copy ] && [ -d "$R$P" ]; then cp -a "$R$P" $V/new; else mkdir $V/new; fi
    sync; mv $V/new $V/data
  fi
  mkdir -p "$R$P"; mountpoint -q "$R$P" || mount -o bind $V/data "$R$P"
done < $L/volumes
rm -rf /tmp/.ctr-exit /tmp/.ctr-pid /tmp/.ctr-late /tmp/.ctr-said
if [ "$MODE" = interactive ]; then
  trap : INT
  $L/kx86 --container $L/spec; echo "[container] $NAME exited with code $?. Run it again: /run/lot/start"; exit
fi
mkdir -p /var/log; : > /var/log/container.log
# A session of its own: Apache, for one, ends by signalling its whole process group, which must not include the shell that notes the exit code.
setsid sh -c "sh -c 'echo \$\$ > /tmp/.ctr-pid; exec setsid $L/kx86 --container $L/spec 3>&-'; echo \$? > /tmp/.ctr-exit; [ -e /tmp/.ctr-late ] && mkdir /tmp/.ctr-said 2>/dev/null && read X < /tmp/.ctr-exit && printf '\n[container] $NAME stopped with code %s\n' \$X >&3" 3>&1 < /dev/null >> /var/log/container.log 2>&1 &
tail -n +1 -f /var/log/container.log & T=$!
N=0; UP=
[ -s $L/ports ] || { UP=none; sleep 1; }
while [ $N -lt 180 ] && [ ! -e /tmp/.ctr-exit ] && [ -z "$UP" ]; do
  sleep 1; N=$((N+1))
  while read P H; do grep -q ":$H [0-9A-F]*:0000 0A" /proc/net/tcp /proc/net/tcp6 2>/dev/null && UP="$UP :$P"; done < $L/ports
done
sleep 1; kill $T; wait $T 2>/dev/null; X=
if [ -s /tmp/.ctr-exit ]; then read X < /tmp/.ctr-exit; echo "[container] $NAME stopped with code $X"
elif [ "$UP" = none ]; then echo "[container] $NAME is running. Its output: lot-logs -f"
elif [ -n "$UP" ]; then echo "[container] $NAME is ready on$UP"; echo "[container] lot-exec sh: a shell inside it. lot-logs -f: its output."
else echo "[container] $NAME is running, but no port answers yet. Its output: lot-logs -f"; fi
# When it stops later, the shell around it says so (above). A loop here that looks every second would copy 128 MB each time.
if [ -z "$X" ]; then
  : > /tmp/.ctr-late
  if [ -s /tmp/.ctr-exit ] && mkdir /tmp/.ctr-said 2>/dev/null; then read X < /tmp/.ctr-exit; echo; echo "[container] $NAME stopped with code $X"; fi
fi
`;
  const SHELLS = /^(ba|a|da|z|fi)?sh$|^(python|node|irb|php|psql|redis-cli|mysql|lua|ghci|iex|julia|R|perl|bun|deno)[\d.]*$/;
  function ports(config, opts = {}) { return [...new Set([...(opts.ports || []), ...Object.keys(config.ExposedPorts || {}).filter((p) => /^\d+(\/tcp)?$/.test(p)).map((p) => parseInt(p, 10))])]; }
  // A program that waits for typing gets the terminal; a server runs behind it.
  function isInteractive(config, argv) {
    const last = (argv[argv.length - 1] || '').split('/').pop();
    return !ports(config).length || SHELLS.test(last);
  }
  function lotDisk({ kx86, config, name, opts = {} }) {
    const s = runSpec(config, opts);
    if (!s.argv.length) throw new Error('this image has no default command; give one');
    const inter = opts.interactive !== undefined ? opts.interactive : isInteractive(config, s.argv);
    const pl = ports(config, opts), files = (opts.files || []).map((f, i) => ({ ...f, id: 'f' + i }));
    for (const f of [...files, ...(opts.volumes || [])]) if (!/^\/[^\n]+$/.test(f.to)) throw new Error('bad file name: ' + f.to);
    return diskOf({
      ...(opts.hosts ? { hosts: opts.hosts } : {}), ...(opts.hostname ? { hostname: opts.hostname.replace(/[^A-Za-z0-9.-]/g, '').slice(0, 63) + '\n' } : {}),
      ...((opts.volumes || []).length ? { volumes: opts.volumes.map((v) => v.dev + ' ' + (v.nocopy ? 'empty' : 'copy') + ' ' + v.to + '\n').join('') } : {}),
      ...(files.length ? { files: files.map((f) => f.id + ' ' + (f.mode || 0o644).toString(8) + ' ' + f.to + '\n').join('') } : {}),
      ...Object.fromEntries(files.map((f) => [f.id, { data: f.data, mode: 0o600 }])),
      ...((config.Env || []).some((e) => /^(MARIADB|MYSQL)_VERSION=/.test(e)) ? { patient: 'yes\n' } : {}),
      ...(opts.token ? { agent: { data: opts.token + '\n', mode: 0o600 } } : {}),
      kx86: { data: kx86, mode: 0o755 }, start: { data: START, mode: 0o755 }, name: name + '\n',
      spec: { data: specFile('/var/lib/lot-container/root', s), mode: 0o600 }, mode: (inter ? 'interactive' : 'service') + '\n',
      ports: pl.map((p) => p + ' ' + p.toString(16).toUpperCase().padStart(4, '0') + '\n').join(''),
    });
  }
  const BOOT_CMD = 'mkdir -p /run/lot && mount -t erofs -o ro /dev/vdd /run/lot && /run/lot/start';

  globalThis.LotOci = { parseRef, resolve, pull, runSpec, specFile, splitArgs, ports, isInteractive, lotDisk, BOOT_CMD, diskOf, makeErofs, untar, newDir };
})();
