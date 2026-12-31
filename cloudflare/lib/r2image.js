// Serve a disk image stored in R2 as ordered parts + a manifest (written by
// upload-rootfs.sh with IMAGE=<name>), same-origin so COEP: require-corp holds.
//
// Manifest: {slot, parts, size, sha256[, partSize][, encoding: "gzip", csize]}
//   - plain: the parts concatenate to the image (size bytes)
//   - gzip:  the parts concatenate to a gzip stream (csize bytes) of the
//            image; served as-is with x-lot-encoding: gzip + x-lot-size, and
//            the page inflates it (DecompressionStream). No Content-Encoding:
//            the page needs the compressed length for progress and the raw
//            stream to verify, and the edge must not re-encode it.
// The sha256 (of the uncompressed image) is the ETag: wasm.html's
// bootImageVersion() keys its Cache Storage copy on it.
//
// GET sends Content-Length, answers If-None-Match with 304, and serves one
// byte range (Range, honouring If-Range) by reading just the parts it covers.
// A long download can end early at the edge without an error, so clients
// must be able to tell (the length) and pick up where they stopped (Range):
// see openResumable() in wasm.html.

async function readManifest(env, key) {
  const obj = await env.ROOTFS.get(key);
  if (!obj) return null;
  try {
    const m = JSON.parse(await obj.text());
    return Array.isArray(m.parts) && m.parts.length && typeof m.size === "number" ? m : null;
  } catch (_) {
    return null;
  }
}

const etagOf = (m) => '"' + (m.sha256 || "size-" + m.size) + '"';
// Bytes on the wire: the gzip stream for a gzip image.
const wireLength = (m) => (m.encoding === "gzip" ? m.csize : m.size);

function headersFor(m) {
  const h = new Headers();
  h.set("content-type", "application/octet-stream");
  h.set("cache-control", "public, max-age=31536000, immutable");
  h.set("cross-origin-resource-policy", "same-origin");
  h.set("accept-ranges", "bytes");
  h.set("etag", etagOf(m));
  if (m.encoding === "gzip") {
    h.set("x-lot-encoding", "gzip");
    h.set("x-lot-size", String(m.size));
  }
  h.set("content-length", String(wireLength(m)));
  return h;
}

// Where each part starts. split -b makes every part but the last the same
// size; manifests record it as partSize, older ones get it from one head().
// A layout that doesn't add up (hand-made manifest) heads every part.
const layouts = new Map();   // per isolate, keyed by manifest identity
async function partOffsets(env, m) {
  const id = m.slot + ":" + m.parts[0] + ":" + m.sha256 + ":" + wireLength(m);
  if (layouts.has(id)) return layouts.get(id);
  const total = wireLength(m), n = m.parts.length;
  let ps = m.partSize;
  if (!ps) {
    const h = await env.ROOTFS.head(m.parts[0]);
    if (!h) throw new Error("missing part " + m.parts[0]);
    ps = h.size;
  }
  let starts;
  if (ps > 0 && (n - 1) * ps < total && total <= n * ps) {
    starts = m.parts.map((_, i) => i * ps);
  } else {
    starts = [];
    let off = 0;
    for (const key of m.parts) {
      const h = await env.ROOTFS.head(key);
      if (!h) throw new Error("missing part " + key);
      starts.push(off);
      off += h.size;
    }
  }
  layouts.set(id, starts);
  return starts;
}

// One "bytes=" range → {start, end} (inclusive), null to serve the whole
// image (no/unsupported header), or "unsatisfiable".
function parseRange(header, total) {
  if (!header) return null;
  const m = /^bytes=(\d*)-(\d*)$/.exec(header.trim());
  if (!m || (m[1] === "" && m[2] === "")) return null;   // multi-range etc.: send it all
  let start, end;
  if (m[1] === "") {                                     // suffix: the last N bytes
    const n = parseInt(m[2], 10);
    if (n === 0) return "unsatisfiable";
    start = Math.max(0, total - n);
    end = total - 1;
  } else {
    start = parseInt(m[1], 10);
    end = m[2] === "" ? total - 1 : Math.min(parseInt(m[2], 10), total - 1);
    if (start >= total || end < start) return "unsatisfiable";
  }
  return { start, end };
}

// If-None-Match / If-Range compare against our one strong ETag.
function etagMatches(header, etag) {
  if (!header) return false;
  if (header.trim() === "*") return true;
  return header.split(",").some((t) => t.trim().replace(/^W\//, "") === etag);
}

// Stream bytes [start, end] of the assembled image. FixedLengthStream makes
// the response carry Content-Length, and pipeTo between runtime streams keeps
// the bytes out of JS.
function rangeStream(env, m, starts, start, end, ctx) {
  const count = end - start + 1;
  const { readable, writable } = new FixedLengthStream(count);
  const total = wireLength(m);
  const pump = (async () => {
    try {
      for (let i = 0; i < m.parts.length; i++) {
        const pStart = starts[i];
        const pEnd = (i + 1 < starts.length ? starts[i + 1] : total) - 1;
        if (pEnd < start || pStart > end) continue;
        const offset = Math.max(start, pStart) - pStart;
        const length = Math.min(end, pEnd) - pStart - offset + 1;
        const obj = await env.ROOTFS.get(m.parts[i], { range: { offset, length } });
        if (!obj || !obj.body) throw new Error("missing part " + m.parts[i]);
        await obj.body.pipeTo(writable, { preventClose: true });
      }
      await writable.close();
    } catch (e) {
      try { await writable.abort(e); } catch (_) {}
    }
  })();
  if (ctx && ctx.waitUntil) ctx.waitUntil(pump);
  return readable;
}

export function r2Image(name) {
  const manifestKey = name + ".manifest";
  return {
    onRequestGet: async (ctx) => {
      const { request, env } = ctx;
      if (!env.ROOTFS) return new Response("R2 binding ROOTFS is not configured.\n", { status: 500 });
      const m = await readManifest(env, manifestKey);
      if (!m) return new Response(name + " is not uploaded.\n", { status: 404 });
      const headers = headersFor(m);
      const etag = etagOf(m);
      const total = wireLength(m);

      if (etagMatches(request.headers.get("if-none-match"), etag)) {
        headers.delete("content-length");
        return new Response(null, { status: 304, headers });
      }

      // If-Range with a different ETag: the client holds part of another
      // image, so it gets the whole current one instead of a mixed file.
      const ifRange = request.headers.get("if-range");
      let range = ifRange && !etagMatches(ifRange, etag) ? null : parseRange(request.headers.get("range"), total);
      if (range === "unsatisfiable") {
        headers.set("content-range", `bytes */${total}`);
        headers.set("content-length", "0");
        return new Response(null, { status: 416, headers });
      }

      const starts = await partOffsets(env, m);
      const { start, end } = range || { start: 0, end: total - 1 };
      headers.set("content-length", String(end - start + 1));
      if (range) headers.set("content-range", `bytes ${start}-${end}/${total}`);
      return new Response(rangeStream(env, m, starts, start, end, ctx), {
        status: range ? 206 : 200, headers, encodeBody: "manual",
      });
    },
    onRequestHead: async ({ env }) => {
      if (!env.ROOTFS) return new Response(null, { status: 500 });
      const m = await readManifest(env, manifestKey);
      if (!m) return new Response(null, { status: 404 });
      return new Response(null, { status: 200, headers: headersFor(m) });
    },
  };
}
