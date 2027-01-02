// A cache of public Docker Hub images in R2, so that each layer is fetched once
// and then served without the relay. Same origin as the page.
//
//   GET /oci/v2/<repo>/manifests/<tag | sha256:...>
//   GET /oci/v2/<repo>/blobs/<sha256:...>          (one Range is honoured)
//
// Public images only. A manifest is stored if the mirror has it or Docker Hub
// shows it to somebody who is not signed in; layers are always fetched without
// an account. The shared account (DOCKERHUB_USER and DOCKERHUB_TOKEN, optional
// secrets) is used for one thing: fetching a manifest, which Docker Hub counts,
// after an anonymous look has shown that the image is public.
//
// Without an IMAGES bucket every answer is 503 and the page goes through the
// relay, as it does for any other failure here.

const MIRROR = "https://mirror.gcr.io/v2/", HUB = "https://registry-1.docker.io/v2/";
const TOKEN_HOSTS = new Set(["auth.docker.io", "mirror.gcr.io"]);
const ACCEPT = ["application/vnd.oci.image.index.v1+json", "application/vnd.docker.distribution.manifest.list.v2+json",
  "application/vnd.oci.image.manifest.v1+json", "application/vnd.docker.distribution.manifest.v2+json"].join(", ");
const REPO = /^[a-z0-9]+(?:[._-]+[a-z0-9]+)*(?:\/[a-z0-9]+(?:[._-]+[a-z0-9]+)*)+$/;
const TAG = /^[A-Za-z0-9_][A-Za-z0-9._-]{0,127}$/, DIGEST = /^sha256:[a-f0-9]{64}$/;
const TAG_FRESH = 5 * 60e3, MAX_MANIFEST = 4 << 20, SMALL = 4 << 20, MAX_BLOB = 2 * 1024 ** 3;

// Images are other people's files on our own address: never let a browser run one.
const SAFE = { "cache-control": "no-store", "cross-origin-resource-policy": "same-origin", "x-content-type-options": "nosniff",
  "content-disposition": "attachment", "content-security-policy": "default-src 'none'; sandbox" };
const no = (status, why, hub) => new Response(why + "\n", { status, headers: { ...SAFE, "content-type": "text/plain", ...(hub ? { "x-lot-hub": String(hub) } : {}) } });
const sha256 = async (b) => "sha256:" + [...new Uint8Array(await crypto.subtle.digest("SHA-256", b))].map((x) => x.toString(16).padStart(2, "0")).join("");
const drop = (r) => r.body && r.body.cancel().catch(() => {});

// -> null (everything), { start, end } inclusive (end may be null), or undefined (not one we serve)
function parseRange(h) {
  if (!h) return null;
  const m = /^bytes=(\d{1,15})-(\d{1,15})?$/.exec(h.trim());
  if (!m || (m[2] !== undefined && +m[2] < +m[1])) return undefined;
  return { start: +m[1], end: m[2] === undefined ? null : +m[2] };
}

export function ociCache({ fetch: web = (...a) => fetch(...a), now = Date.now } = {}) {
  const filling = new Map();       // per isolate: the layers being stored now
  let busyUntil = 0;               // and until when not to ask Docker Hub for tags, after it refused

  // One request to a registry: gets a token if asked, follows redirects by hand
  // so that neither the token nor the account goes to the storage host.
  async function ask(url, { method = "GET", headers = {}, account = null } = {}) {
    const origin = new URL(url).origin; let token = "", tried = false;
    for (let hop = 0; hop < 8; hop++) {
      const h = { ...headers };
      if (token && new URL(url).origin === origin) h.Authorization = "Bearer " + token;
      const r = await web(url, { method, headers: h, redirect: "manual" });
      if (r.status === 401 && !tried && new URL(url).origin === origin) {
        tried = true; drop(r);
        const p = {}; for (const x of (r.headers.get("www-authenticate") || "").matchAll(/(\w+)="([^"]*)"/g)) p[x[1]] = x[2];
        let u; try { u = new URL(p.realm); } catch { return r; }
        if (u.protocol !== "https:" || !TOKEN_HOSTS.has(u.host)) return r;
        if (p.service) u.searchParams.set("service", p.service);
        if (p.scope) u.searchParams.set("scope", p.scope);
        const mine = account && u.host === "auth.docker.io";
        const t = await web(u.href, { headers: mine ? { Authorization: "Basic " + btoa(account.user + ":" + account.token) } : {}, redirect: "manual" });
        if (t.status !== 200) { drop(t); return t; }
        const j = await t.json(); token = j.token || j.access_token || ""; continue;
      }
      if (r.status >= 300 && r.status < 400 && r.headers.get("location")) {
        drop(r); url = new URL(r.headers.get("location"), url).href;
        if (!url.startsWith("https://")) return no(502, "unencrypted redirect");
        continue;
      }
      return r;
    }
    return no(502, "too many redirects");
  }

  // The manifest's bytes, or null if there is none or it is not what was asked for.
  async function readManifest(r, want) {
    if (r.status !== 200 || +r.headers.get("content-length") > MAX_MANIFEST) { drop(r); return null; }
    const b = await r.arrayBuffer(); if (b.byteLength > MAX_MANIFEST) return null;
    const digest = await sha256(b); return want && digest !== want ? null : { b, digest };
  }
  const quiet = (p) => p.catch(() => no(502, "no answer"));

  async function byDigest(env, ctx, repo, digest, isPublic) {
    const key = "manifests/" + digest, kept = await env.IMAGES.get(key);
    if (kept) return { b: await kept.arrayBuffer(), digest, from: "cache" };
    const headers = { Accept: ACCEPT }, at = repo + "/manifests/" + digest;
    let m = await readManifest(await quiet(ask(MIRROR + at, { headers })), digest), from = "mirror";
    if (!m) {
      if (!isPublic) { const h = await quiet(ask(HUB + at, { method: "HEAD", headers })); drop(h); if (h.status !== 200) return { status: h.status === 401 || h.status === 403 || h.status === 404 ? 404 : 503, hub: h.status }; }
      const account = env.DOCKERHUB_USER && env.DOCKERHUB_TOKEN ? { user: env.DOCKERHUB_USER, token: env.DOCKERHUB_TOKEN } : null;
      let r = await quiet(ask(HUB + at, { headers, account }));
      if (account && r.status !== 200) { drop(r); r = await quiet(ask(HUB + at, { headers })); }     // the account is out of order or used up
      m = await readManifest(r, digest); from = "hub";
      if (!m) return { status: r.status === 404 ? 404 : 503, hub: r.status };
    }
    ctx.waitUntil(env.IMAGES.put(key, m.b, { sha256: digest.slice(7) }).catch(() => {}));
    return { ...m, from };
  }

  async function byTag(env, ctx, repo, tag) {
    const key = "tags/" + repo + "/" + tag, rec = await env.IMAGES.get(key);
    const known = rec ? (await rec.text()).trim() : "";
    if (DIGEST.test(known) && now() - rec.uploaded.getTime() < TAG_FRESH) return byDigest(env, ctx, repo, known, false);
    const h = now() < busyUntil ? no(429, "busy") : await quiet(ask(HUB + repo + "/manifests/" + tag, { method: "HEAD", headers: { Accept: ACCEPT } })); drop(h);      // not counted
    if (h.status === 429 && now() >= busyUntil) busyUntil = now() + 10 * 60e3;
    const digest = h.headers.get("docker-content-digest") || "";
    if (h.status === 200 && DIGEST.test(digest)) {
      const m = await byDigest(env, ctx, repo, digest, true);
      if (m.b) ctx.waitUntil(env.IMAGES.put(key, digest).catch(() => {}));
      return m;
    }
    if (h.status === 401 || h.status === 403 || h.status === 404) return { status: 404 };
    if (DIGEST.test(known)) return byDigest(env, ctx, repo, known, false);       // Docker Hub is busy: the version we last saw
    return { status: 503, hub: h.status };       // often 429: Docker Hub limits Cloudflare's shared addresses. The page then looks the tag up itself.
  }

  // Layers are fetched without an account, which also shows that they are public.
  async function openBlob(repo, digest, headers) {
    let r;
    for (const base of [MIRROR, HUB]) {
      r = await quiet(ask(base + repo + "/blobs/" + digest, { headers }));
      if (r.status === 200 || r.status === 206) return { r, from: base === MIRROR ? "mirror" : "hub" };
      drop(r);
    }
    return { status: r.status === 401 || r.status === 403 || r.status === 404 ? 404 : 503 };
  }

  // R2 checks the sum itself and keeps nothing that does not match it.
  function fill(env, repo, digest) {
    if (filling.has(digest)) return filling.get(digest);
    const p = (async () => {
      const { r } = await openBlob(repo, digest, {});
      if (!r) return;
      const size = +r.headers.get("content-length");
      if (r.status !== 200 || !size || size > MAX_BLOB) { drop(r); return; }
      await env.IMAGES.put("blobs/" + digest, r.body, { sha256: digest.slice(7) });
    })().catch(() => {}).finally(() => filling.delete(digest));
    filling.set(digest, p); return p;
  }

  async function blob(env, ctx, repo, digest, rangeHeader) {
    const range = parseRange(rangeHeader); if (range === undefined) return no(416, "one plain range only");
    const key = "blobs/" + digest, h = { ...SAFE, "content-type": "application/octet-stream", "accept-ranges": "bytes" };
    let o = null, size = 0;
    if (range) {
      const head = await env.IMAGES.head(key);
      if (head) {
        size = head.size; if (range.start >= size) return no(416, "beyond the end");
        range.end = Math.min(range.end ?? size - 1, size - 1);
        o = await env.IMAGES.get(key, { range: { offset: range.start, length: range.end - range.start + 1 } });
      }
    } else if ((o = await env.IMAGES.get(key))) size = o.size;
    if (o) {
      h["x-lot-from"] = "cache"; h["content-length"] = String(range ? range.end - range.start + 1 : size);
      if (range) h["content-range"] = `bytes ${range.start}-${range.end}/${size}`;
      return new Response(o.body, { status: range ? 206 : 200, headers: h });
    }
    const { r, from, status } = await openBlob(repo, digest, range ? { Range: `bytes=${range.start}-${range.end ?? ""}` } : {});
    if (!r) return no(status, "not available");
    h["x-lot-from"] = from;
    const len = +r.headers.get("content-length");
    if (!range && r.status === 200 && len && len <= SMALL) {
      const b = await r.arrayBuffer();
      ctx.waitUntil(env.IMAGES.put(key, b, { sha256: digest.slice(7) }).catch(() => {}));
      return new Response(b, { headers: { ...h, "content-length": String(b.byteLength) } });
    }
    // The page asks for a large layer in several ranges; the first one starts the storing.
    if (!range || range.start === 0) ctx.waitUntil(fill(env, repo, digest));
    for (const k of ["content-length", "content-range"]) if (r.headers.get(k)) h[k] = r.headers.get(k);
    return new Response(r.body, { status: r.status, headers: h });
  }

  async function onRequestGet(ctx) {
    const { request, env } = ctx;
    // For our own page, not a public mirror. A program can fake this header; see docs.
    if (request.headers.get("sec-fetch-site") !== "same-origin") return no(403, "for LinuxOnTab pages only");
    if (!env.IMAGES) return no(503, "no image cache here");
    const m = /^\/oci\/v2\/(.+)\/(manifests|blobs)\/([^/]+)$/.exec(new URL(request.url).pathname);
    if (!m || m[1].length > 200 || !REPO.test(m[1])) return no(404, "not found");
    const [, repo, kind, what] = m;
    try {
      if (kind === "blobs") return DIGEST.test(what) ? await blob(env, ctx, repo, what, request.headers.get("range")) : no(404, "not found");
      const a = DIGEST.test(what) ? await byDigest(env, ctx, repo, what, false) : TAG.test(what) ? await byTag(env, ctx, repo, what) : { status: 404 };
      if (!a.b) return no(a.status, "not available", a.hub);
      return new Response(a.b, { headers: { ...SAFE, "content-type": "application/json", "docker-content-digest": a.digest, "x-lot-from": a.from } });
    } catch (_) { return no(503, "the image cache failed"); }
  }
  return { onRequestGet };
}
