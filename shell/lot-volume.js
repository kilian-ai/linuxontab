// Volumes: disks that stay in this browser (IndexedDB).
//
// A volume is a sparse 16 GiB ext4 disk kept as 16 KiB chunks. Each commit is
// one database transaction holding everything written since the last one, so
// what is stored is always the disk as it was at one instant: after a crash or
// a closed tab, ext4 recovers from its journal as it does after a power cut.
// The guest's flush (fsync) returns only when its data is committed.
//
// One container at a time: a Web Lock, which the browser drops with the page.
(() => {
  'use strict';
  // mke2fs -t ext4 -b 4096 -m 0 -N 1048576 -J size=32 -O ^resize_inode,sparse_super2 -E num_backup_sb=0 -L lot-volume, 16 GiB:
  // "LOTVOL1\n", size (u64), then the blocks that are not zero as number (u32) + 4096 bytes; gzipped.
  const TEMPLATE = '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';
  const DB = 'lot-volumes', CHUNK = 16384, GROUP = 16, KEEP = 4096, MAXDIRTY = 2048;
  const req = (r) => new Promise((ok, no) => { r.onsuccess = () => ok(r.result); r.onerror = () => no(r.error); });
  const ended = (tx) => new Promise((ok, no) => { tx.oncomplete = () => ok(); tx.onabort = tx.onerror = () => no(tx.error || new Error('the browser refused to store data')); });
  let dbp; const db = () => (dbp ||= new Promise((ok, no) => {
    const r = indexedDB.open(DB, 1); r.onupgradeneeded = () => { r.result.createObjectStore('chunks'); r.result.createObjectStore('meta'); };
    r.onsuccess = () => { r.result.onversionchange = () => r.result.close(); ok(r.result); }; r.onerror = () => { dbp = null; no(r.error); };
  }));
  const range = (name, a = 0, b = Infinity) => IDBKeyRange.bound([name, a], [name, b]);
  const good = (name) => /^[A-Za-z0-9][A-Za-z0-9_.-]{0,80}$/.test(name);
  const zero = (b) => { const w = new Uint32Array(b.buffer, b.byteOffset, b.length >> 2); for (let i = 0; i < w.length; i++) if (w[i]) return false; return true; };

  async function template() {
    const raw = new Uint8Array(await new Response(new Blob([Uint8Array.from(atob(TEMPLATE), (c) => c.charCodeAt(0))]).stream().pipeThrough(new DecompressionStream('gzip'))).arrayBuffer());
    const v = new DataView(raw.buffer), size = Number(v.getBigUint64(8, true)), chunks = new Map();
    for (let p = 16; p < raw.length; p += 4100) { const n = v.getUint32(p, true), i = Math.floor(n * 4096 / CHUNK); if (!chunks.has(i)) chunks.set(i, new Uint8Array(CHUNK)); chunks.get(i).set(raw.subarray(p + 4, p + 4100), n * 4096 % CHUNK); }
    return { size, chunks };
  }
  async function create(name) {
    if (!good(name)) throw new Error('bad volume name: ' + name); const d = await db(), t = await template(), tx = d.transaction(['meta', 'chunks'], 'readwrite'), meta = tx.objectStore('meta');
    const have = await req(meta.get(name)); if (have && have.incoming) throw new Error('the copy of the volume ' + name + ' from the cloud is not finished; get it again on the Volumes page'); if (have) return have;
    const m = { name, size: t.size, chunk: CHUNK, created: Date.now() }; meta.put(m, name); for (const [i, b] of t.chunks) tx.objectStore('chunks').put(b, [name, i]); await ended(tx);
    try { navigator.storage.persist && navigator.storage.persist(); } catch (_) {} return m;
  }
  // Takes the lock, waiting a little for a page that is just closing.
  function lock(name, wait) {
    return new Promise((ok, no) => {
      const gone = new AbortController(), t = setTimeout(() => gone.abort(), wait);
      navigator.locks.request('lot-volume:' + name, { signal: gone.signal }, () => { clearTimeout(t); return new Promise((release) => ok(release)); })
        .catch((e) => no(gone.signal.aborted ? new Error('the volume ' + name + ' is in use by another container') : e));
    });
  }

  async function open(name, { wait = 5000, onError = () => {} } = {}) {
    let release = await lock(name, wait), m, d; try { m = await create(name); d = await db(); } catch (e) { release(); throw e; }
    let cache = new Map(), loading = new Map(), dirty = new Map(), chain = Promise.resolve(), timer = 0, closed = false;
    const keep = (i, b) => { cache.delete(i); cache.set(i, b); if (cache.size > KEEP) for (const k of cache.keys()) { if (cache.size <= KEEP) break; if (!dirty.has(k)) cache.delete(k); } };
    async function load(g) {
      const tx = d.transaction('chunks'), s = tx.objectStore('chunks'), r = range(name, g * GROUP, g * GROUP + GROUP - 1), [keys, vals] = await Promise.all([req(s.getAllKeys(r)), req(s.getAll(r))]);
      for (let k = 0; k < GROUP; k++) { const i = g * GROUP + k; if (cache.has(i)) continue; const at = keys.findIndex((x) => x[1] === i); keep(i, at < 0 ? new Uint8Array(CHUNK) : vals[at]); }   // what was written meanwhile wins
    }
    const fetch = (i) => { const g = Math.floor(i / GROUP); if (!loading.has(g)) loading.set(g, load(g).finally(() => loading.delete(g))); return loading.get(g); };
    async function store() {
      clearTimeout(timer); timer = 0; if (!dirty.size) return; const batch = dirty; dirty = new Map();
      for (let n = 0; ; n++) try {
        const tx = d.transaction('chunks', 'readwrite'), s = tx.objectStore('chunks');
        // put copies at once. A retry stores what the disk holds by then, all of it, so it is still one instant.
        for (const [i, b] of dirty) batch.set(i, b); dirty = new Map(); for (const [i, b] of batch) { if (zero(b)) s.delete([name, i]); else s.put(b, [name, i]); }
        await ended(tx); if (n) onError(null); return;
      } catch (e) { for (const [i, b] of batch) if (!dirty.has(i)) dirty.set(i, b); onError(e.name === 'QuotaExceededError' ? 'this browser has no room left for the volume ' + name : String(e.message || e)); await new Promise((r) => setTimeout(r, 2000)); }
    }
    const commit = () => { const p = chain.then(store); chain = p.catch(() => {}); return p; };
    async function each(off, len, f) { for (let p = 0; p < len;) { const i = Math.floor((off + p) / CHUNK), a = (off + p) % CHUNK, n = Math.min(CHUNK - a, len - p); await f(i, a, n, p); p += n; } }
    return {
      name, capacity: m.size,
      async read(off, to) { if (closed) return -1; await each(off, to.length, async (i, a, n, p) => { let b; while (!(b = cache.get(i))) await fetch(i); to.set(b.subarray(a, a + n), p); }); return to.length; },
      async write(off, from) {
        if (closed) return -1;
        await each(off, from.length, async (i, a, n, p) => { let b; if (n === CHUNK) b = new Uint8Array(CHUNK); else while (!(b = cache.get(i))) await fetch(i);
          b.set(from.subarray(p, p + n), a); dirty.set(i, b); keep(i, b); });
        if (dirty.size >= MAXDIRTY) await commit(); else if (!timer) timer = setTimeout(commit, 1000); return from.length;
      },
      flush: commit, pending: () => dirty.size,
      // Lets another container have it, and takes it back. The guest must have unmounted it.
      async release() { if (closed) return; await commit(); closed = true; cache = new Map(); release(); },
      async acquire(w = 5000) { if (!closed) return; release = await lock(name, w); m = await create(name); closed = false; },
    };
  }
  // The disk of a volume that no container has, in big blocks: for copying it elsewhere (lot-cloud.js).
  // While `incoming` is set the disk is part old, part new, and open() refuses it; copying again finishes it.
  async function exclusive(name, big, fn) {
    if (!good(name)) throw new Error('bad volume name: ' + name); const release = await lock(name, 5000), per = big / CHUNK;
    try {
      const d = await db(), meta = async (f) => { const tx = d.transaction('meta', 'readwrite'), s = tx.objectStore('meta'), m = await req(s.get(name)); if (f) { const n = f(m); s.put(n, name); await ended(tx); return n; } return m; };
      return await fn({
        meta: () => meta(), set: (o) => meta((m) => ({ ...m, ...o })),
        make: (size) => meta((m) => m || { name, size, chunk: CHUNK, created: Date.now() }),
        async blocks() { const keys = await req(d.transaction('chunks').objectStore('chunks').getAllKeys(range(name))); return [...new Set(keys.map((k) => Math.floor(k[1] / per)))]; },
        async read(b) { const s = d.transaction('chunks').objectStore('chunks'), q = range(name, b * per, b * per + per - 1), [keys, vals] = await Promise.all([req(s.getAllKeys(q)), req(s.getAll(q))]), out = new Uint8Array(big); keys.forEach((k, i) => out.set(vals[i], (k[1] - b * per) * CHUNK)); return out; },
        // data null: the block is empty
        async write(list) { const tx = d.transaction('chunks', 'readwrite'), s = tx.objectStore('chunks'); for (const [b, data] of list) for (let k = 0; k < per; k++) { const c = data && data.slice(k * CHUNK, (k + 1) * CHUNK); if (!c || zero(c)) s.delete([name, b * per + k]); else s.put(c, [name, b * per + k]); } await ended(tx); },
      });
    } finally { release(); }
  }
  async function list() {
    const d = await db(), s = d.transaction(['meta', 'chunks']), all = await req(s.objectStore('meta').getAll()), held = new Set((await navigator.locks.query()).held.map((l) => l.name));
    return Promise.all(all.map(async (m) => ({ ...m, used: (await req(d.transaction('chunks').objectStore('chunks').count(range(m.name)))) * CHUNK, busy: held.has('lot-volume:' + m.name) })));
  }
  async function remove(name) {
    const release = await lock(name, 300); try { const tx = (await db()).transaction(['meta', 'chunks'], 'readwrite'); tx.objectStore('meta').delete(name); tx.objectStore('chunks').delete(range(name)); await ended(tx); } finally { release(); }
  }
  globalThis.LotVolume = { open, create, list, remove, good, exclusive };
})();
