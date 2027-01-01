// Compose files for DockerOnTab: a YAML reader for what Compose files use, and
// the translation of services into containers. Nothing is dropped silently: what
// cannot work is an error, what is left out is a warning shown before starting.
//
//   LotCompose.load(text, { env, files, name }) -> { name, services, warnings }
//   files: Map of path (relative to the project) -> text, or null for "exists"
(() => {
  'use strict';

  // ── YAML ──────────────────────────────────────────────────────────────────
  // Blocks, flow lists and maps, all scalar styles, anchors and merges. Plain
  // scalars stay text (1.10 is a version more often than a number), apart from
  // null, true and false.
  function parseYaml(src) {
    const lines = src.replace(/^\uFEFF/, '').split(/\r?\n/); let i = 0; const anchors = new Map();
    const fail = (why, at = i) => { throw new Error('line ' + (Math.min(at, lines.length - 1) + 1) + ': ' + why); };
    const indent = (s) => { const m = /^ */.exec(s)[0].length; return m; };
    const blank = (s) => /^\s*(#.*)?$/.test(s);
    const next = () => { while (i < lines.length && blank(lines[i])) i++; if (i >= lines.length) return -1; if (/^(---|\.\.\.)(\s|$)/.test(lines[i])) fail('only one document is supported'); if (/^ *\t/.test(lines[i])) fail('a tab is used for indentation'); return indent(lines[i]); };
    const scalar = (s) => (s === '' || s === '~' || /^null$/i.test(s) ? null : /^true$/i.test(s) ? true : /^false$/i.test(s) ? false : s);
    const keyAt = (s) => { // where the value starts if s begins with "key:"
      let m = /^("(?:[^"\\]|\\.)*"|'(?:[^']|'')*')\s*:(?=\s|$)/.exec(s); if (m) return { key: flow(m[1], 0).v, end: m[0].length };
      if (/^["'\[{|>@`%&*!]/.test(s) && !/^<<\s*:/.test(s)) return null;
      m = /^(?:[^#:]|:(?=\S)|#)*?(?=\s*:(?:\s|$))/.exec(s); if (!m || / #/.test(m[0])) return null; const c = s.indexOf(':', m[0].length); return { key: m[0].trim(), end: c + 1 };
    };
    // One flow value (quoted, [..] or {..}) at p; line breaks count as spaces.
    function flow(t, p, line = i) {
      const at = () => line + (t.slice(0, p).match(/\n/g) || []).length, bad = (w) => fail(w, at());
      const ws = () => { for (;;) { const m = /^(?:\s+|#[^\n]*)/.exec(t.slice(p, p + 4096)); if (!m || (m[0][0] === '#' && p && !/\s/.test(t[p - 1]))) return; p += m[0].length; } };
      const quoted = () => {
        const q = t[p++]; let o = '';
        for (;;) {
          if (p >= t.length) bad('a quote is not closed'); const c = t[p++];
          if (c === q) { if (q === "'" && t[p] === "'") { o += "'"; p++; continue; } return o; }
          if (c === '\n') { o = o.replace(/[ \t]+$/, ''); let n = 1; for (;;) { const m = /^[ \t]*/.exec(t.slice(p))[0].length; if (t[p + m] === '\n') { n++; p += m + 1; } else { p += m; break; } } o += n > 1 ? '\n'.repeat(n - 1) : ' '; continue; }
          if (c !== '\\' || q === "'") { o += c; continue; }
          const e = t[p++], hex = { x: 2, u: 4, U: 8 }[e];
          if (hex) { const h = t.slice(p, p + hex); if (!/^[0-9a-f]+$/i.test(h) || h.length < hex) bad('bad escape'); o += String.fromCodePoint(parseInt(h, 16)); p += hex; }
          else if (e === '\n') p += /^[ \t]*/.exec(t.slice(p))[0].length;
          else { const v = { n: '\n', t: '\t', r: '\r', 0: '\0', a: '\x07', b: '\b', e: '\x1b', f: '\f', v: '\v', '"': '"', '/': '/', '\\': '\\', ' ': ' ', _: '\xa0' }[e]; if (v === undefined) bad('unknown escape \\' + e); o += v; }
        }
      };
      const value = () => {
        ws(); const c = t[p]; if (c === undefined) bad('a bracket is not closed');
        if (c === '"' || c === "'") return quoted();
        if (c === '[') { p++; const o = []; for (;;) { ws(); if (t[p] === ']') { p++; return o; } const v = value(); ws(); if (t[p] === ':' && /\s/.test(t[p + 1] || ' ')) { p++; o.push({ [String(v)]: value() }); ws(); } else o.push(v); if (t[p] === ',') p++; else if (t[p] !== ']') bad('expected , or ]'); } }
        if (c === '{') { p++; const o = {}; for (;;) { ws(); if (t[p] === '}') { p++; return o; } const k = String(value()); ws(); let v = null; if (t[p] === ':') { p++; ws(); v = t[p] === ',' || t[p] === '}' ? null : value(); ws(); } put(o, k, v); if (t[p] === ',') p++; else if (t[p] !== '}') bad('expected , or }'); } }
        if (c === '*') { const m = /^\*([^\s,\]}]+)/.exec(t.slice(p)); p += m[0].length; return alias(m[1]); }
        if (/[&!|>%@`]/.test(c)) bad('cannot read ' + c + ' here');
        const m = /^(?:\$\{[^}\n]*\}|[^,\[\]{}\n:#]|:(?![\s,\[\]{}]|$)|(?<!\s)#)+/.exec(t.slice(p)); if (!m) bad('cannot read this list'); p += m[0].length; return scalar(m[0].trim());
      };
      return { v: value(), end: p };
    }
    const alias = (n) => { if (!anchors.has(n)) fail('unknown anchor *' + n); return anchors.get(n); };
    function put(o, k, v) {
      if (k === '<<') { for (const m of Array.isArray(v) ? v : [v]) { if (!m || typeof m !== 'object') fail('<< needs a map'); for (const [a, b] of Object.entries(m)) if (!Object.hasOwn(o, a)) Object.defineProperty(o, a, { value: b, enumerable: true, writable: true, configurable: true }); } return; }
      Object.defineProperty(o, k, { value: v, enumerable: true, writable: true, configurable: true });
    }
    // The value after "key:" or "- "; s is the rest of line i, n the parent's indentation.
    function value(s, n, inSeq) {
      let name, m; s = s.trim();
      while ((m = /^(&|!)(\S*)(?:\s+|$)/.exec(s))) { if (m[1] === '!') fail('tags like !' + m[2] + ' are not supported'); name = m[2]; s = s.slice(m[0].length); }
      const v = plainOrNested(s, n, inSeq); if (name) anchors.set(name, v); return v;
    }
    function plainOrNested(s, n, inSeq) {
      if (!s || s[0] === '#') { i++; const k = next(); if (k > n || (!inSeq && k === n && /^-(\s|$)/.test(lines[i].slice(k)))) return block(k); return null; }
      if (s[0] === '|' || s[0] === '>') return blockScalar(s, n);
      if (s[0] === '*') { const m = /^\*(\S+)\s*(#.*)?$/.exec(s); if (!m) fail('cannot read this alias'); i++; return alias(m[1]); }
      if ('"\'[{'.includes(s[0])) {
        const t = s + '\n' + lines.slice(i + 1).join('\n'), r = flow(t, 0), used = (t.slice(0, r.end).match(/\n/g) || []).length, rest = t.slice(r.end).split('\n')[0];
        if (!/^\s*(#.*)?$/.test(rest) || (rest.trim() && !/^\s/.test(rest))) { i += used; fail('unexpected text: ' + rest.trim()); } i += used + 1; return r.v;
      }
      if (/^[@`%]/.test(s)) fail('a value cannot start with ' + s[0]);
      const cut = (x) => { const c = x.search(/\s#/); return [(c < 0 ? x : x.slice(0, c)).trim(), c >= 0]; };
      let [o, ended] = cut(s); if (/:(\s|$)/.test(o)) fail('a value with ": " in it needs quotes'); i++;
      for (let gap = 0; !ended && i < lines.length; i++) { const l = lines[i]; if (!l.trim()) { gap++; continue; } if (indent(l) <= n || blank(l)) { break; } const [x, e] = cut(l); if (keyAt(x)) fail('unexpected indentation'); o += gap ? '\n'.repeat(gap) + x : ' ' + x; gap = 0; ended = e; }
      return scalar(o);
    }
    function blockScalar(s, n) {
      const m = /^([|>])([+-]?)([1-9]?)([+-]?)\s*(#.*)?$/.exec(s); if (!m) fail('cannot read this text block'); const keep = m[2] || m[4]; i++;
      const body = []; let ind = m[3] ? Math.max(n, 0) + +m[3] : 0;
      for (; i < lines.length; i++) { const l = lines[i]; if (!l.trim()) { body.push(ind ? l.slice(ind) : ''); continue; } const k = indent(l); if (!ind) { if (k <= n) break; ind = k; } if (k < ind) break; body.push(l.slice(ind)); }
      let end = body.length; while (end && !body[end - 1].trim()) end--; const tail = body.length - end, b = body.slice(0, end); let o = '';
      if (m[1] === '|') o = b.join('\n');
      else for (let k = 0; k < b.length; k++) { if (!k) { o = b[0]; continue; } const more = (x) => /^[ \t]/.test(x); if (b[k] === '') { let e = k; while (b[e] === '') e++; o += '\n'.repeat(e - k + (more(b[e]) || more(b[k - 1]) ? 1 : 0)) + b[e]; k = e; } else o += (more(b[k]) || more(b[k - 1]) ? '\n' : ' ') + b[k]; }
      return !end ? (keep === '+' ? '\n'.repeat(tail) : '') : o + (keep === '-' ? '' : keep === '+' ? '\n'.repeat(tail + (i < lines.length ? 1 : 0)) : '\n');
    }
    function block(n) {
      const s = lines[i].slice(n);
      if (/^-(\s|$)/.test(s)) {
        const o = [];
        for (let k = n; k === n && /^-(\s|$)/.test(lines[i].slice(n)); k = next()) {
          const r = lines[i].slice(n + 1), pad = /^\s*/.exec(r)[0].length, rest = r.trim();
          if (rest && (/^-(\s|$)/.test(rest) || keyAt(rest))) { lines[i] = ' '.repeat(n + 1 + pad) + rest; o.push(block(n + 1 + pad)); } else o.push(value(rest, n, true));
        }
        if (next() > n) fail('unexpected indentation'); return o;
      }
      if (!keyAt(s)) return value(s, n - 1);
      const o = {}, seen = new Set();
      for (let k = n; k === n; k = next()) {
        const l = lines[i].slice(n), h = keyAt(l); if (!h) fail(/^-(\s|$)/.test(l) ? 'unexpected list entry' : 'expected "name: value"');
        if (seen.has(h.key) && h.key !== '<<') fail(h.key + ' appears twice'); seen.add(h.key);
        const v = value(l.slice(h.end), n); if (h.key !== '<<') delete o[h.key]; put(o, h.key, v);
      }
      if (next() > n) fail('unexpected indentation'); return o;
    }
    if (/^%/.test(lines[0])) fail('directives are not supported'); while (i < lines.length && blank(lines[i])) i++; if (/^---\s*(#.*)?$/.test(lines[i] || '')) i++;
    const n = next(); if (n < 0) return null; const v = block(n); if (next() >= 0) fail('unexpected text'); return v;
  }

  // ── ${VARIABLES} ──────────────────────────────────────────────────────────
  function expand(s, env, missing) {
    let o = '', p = 0;
    while (p < s.length) {
      const d = s.indexOf('$', p); if (d < 0) return o + s.slice(p); o += s.slice(p, d); p = d + 1;
      if (s[p] === '$') { o += '$'; p++; continue; }
      let m = /^[A-Za-z_]\w*/.exec(s.slice(p)); if (m) { p += m[0].length; if (!env.has(m[0])) missing.add(m[0]); o += env.get(m[0]) || ''; continue; }
      if (s[p] !== '{') throw new Error('a lone $ must be written $$ in: ' + s);
      let q = p + 1, deep = 1; while (q < s.length && deep) { if (s[q] === '{' && s[q - 1] === '$') deep++; else if (s[q] === '}') deep--; q++; }
      m = /^([A-Za-z_]\w*)(?:(:?[-?+])([^]*))?$/.exec(s.slice(p + 1, q - 1)); if (deep || !m) throw new Error('cannot read ${...} in: ' + s); p = q;
      const [, k, op, arg = ''] = m, set = env.has(k) && (!op || op[0] !== ':' || env.get(k) !== ''), v = env.get(k) || '';
      if (!op) { if (!env.has(k)) missing.add(k); o += v; }
      else if (op.endsWith('-')) o += set ? v : expand(arg, env, missing);
      else if (op.endsWith('+')) o += set ? expand(arg, env, missing) : '';
      else if (set) o += v; else throw new Error(k + ' must be set' + (arg ? ': ' + expand(arg, env, missing) : ''));
    }
    return o;
  }
  // A .env file.
  function parseEnv(text) {
    const o = new Map();
    for (const l of (text || '').split(/\r?\n/)) {
      const m = /^\s*(?:export\s+)?([A-Za-z_][\w.-]*)\s*=\s*(.*?)\s*$/.exec(l); if (!m) { if (l.trim() && !/^\s*#/.test(l)) throw new Error('not a NAME=value line: ' + l.trim().split('=')[0].slice(0, 40)); continue; }
      let v = m[2]; const q = /^(["'])(.*?)\1\s*(?:#.*)?$/.exec(v); v = q ? (q[1] === '"' ? q[2].replace(/\\([nrt"\\$])/g, (_, c) => ({ n: '\n', r: '\r', t: '\t' })[c] || c) : q[2]) : v.replace(/\s#.*$/, ''); o.set(m[1], v);
    }
    return o;
  }

  // ── Services ──────────────────────────────────────────────────────────────
  const IGNORED = new Set(('container_name hostname image build command entrypoint environment env_file ports expose depends_on volumes configs secrets networks links extra_hosts working_dir user tty stdin_open restart profiles platform deploy scale ' +
    'labels annotations logging init stop_grace_period stop_signal pull_policy healthcheck attach develop').split(' '));
  const str = (x) => (x === null || x === undefined ? '' : String(x));
  const clean = (p) => { const o = []; for (const x of p.split('/')) { if (x === '..') o.pop(); else if (x && x !== '.') o.push(x); } return o.join('/'); };
  function load(text, { env = new Map(), files = new Map(), name = '', splitArgs = globalThis.LotOci && globalThis.LotOci.splitArgs } = {}) {
    const missing = new Set(), warnings = [], warn = (w) => { if (!warnings.includes(w)) warnings.push(w); };
    const walk = (v) => (typeof v === 'string' ? expand(v, env, missing) : Array.isArray(v) ? v.map(walk) : v && typeof v === 'object' ? Object.fromEntries(Object.entries(v).map(([k, x]) => [k, walk(x)])) : v);
    const map = (v, what) => { if (v === null || v === undefined) return {}; if (typeof v !== 'object' || Array.isArray(v)) throw new Error(what + ' must be a map'); return v; };
    const list = (v, what) => { if (v === null || v === undefined) return []; if (Array.isArray(v)) return v; if (typeof v === 'object') throw new Error(what + ' must be a list'); return [v]; };
    const pairs = (v, what) => (Array.isArray(v) ? v.map((e) => { const t = str(e), k = t.indexOf('='); return k < 0 ? [t, null] : [t.slice(0, k), t.slice(k + 1)]; }) : Object.entries(map(v, what)).map(([k, x]) => [k, x === null ? null : str(x)]));
    const words = (v, what) => (typeof v === 'string' ? splitArgs(v) : list(v, what).map(str));
    const doc = map(parseYaml(text), 'a Compose file'); if (!doc.services) throw new Error('there is no "services:" in this file');
    for (const k of Object.keys(doc)) { if (k === 'include') throw new Error('"include" is not supported'); if (!/^(version|name|services|volumes|networks|configs|secrets|x-.*)$/.test(k)) throw new Error('unknown top-level entry: ' + k); }
    const root = {}; for (const k of ['services', 'configs', 'secrets', 'volumes', 'name']) if (doc[k]) root[k] = walk(doc[k]);
    const project = (name || str(root.name) || 'app').toLowerCase().replace(/[^a-z0-9_-]/g, '').slice(0, 24) || 'app';
    // A named volume of this project, or one with a name of its own.
    const volume = (key) => {
      const all = map(root.volumes, 'volumes'); if (!Object.hasOwn(all, key)) throw new Error('the volume ' + key + ' is not listed under "volumes:"'); const v = map(all[key], 'volume ' + key);
      if ((v.driver && v.driver !== 'local') || v.driver_opts) warn('The volume ' + key + ' is kept in this browser; its driver settings have no effect.');
      return (v.name ? str(v.name) : v.external === true ? key : project + '_' + key).replace(/[^A-Za-z0-9_.-]/g, '-');
    };
    const inside = (from) => { const p = clean(from); return files.has(p) ? [[p, '']] : [...files.keys()].filter((f) => !p || f.startsWith(p + '/')).map((f) => [f, f.slice(p ? p.length : 0).replace(/^\/?/, '/')]); };
    const wanted = new Set(env.has('COMPOSE_PROFILES') ? env.get('COMPOSE_PROFILES').split(',') : []), services = [], skipped = new Set();

    for (const [svc, raw] of Object.entries(map(root.services, 'services'))) {
      const at = svc + ': ', s = map(raw, 'service ' + svc); if (!/^[A-Za-z0-9][A-Za-z0-9._-]*$/.test(svc)) throw new Error('bad service name: ' + svc);
      if (s.extends) throw new Error(at + '"extends" is not supported');
      const prof = list(s.profiles, at + 'profiles'); if (prof.length && !prof.some((p) => wanted.has(p)) && !wanted.has('*')) { skipped.add(svc); continue; }
      if (!s.image) throw new Error(at + (s.build ? 'building images is not supported yet; give it an "image"' : 'no image given')); if (s.build) warn(at + '"build" is not supported yet; the image is downloaded instead');
      for (const k of Object.keys(s)) if (!IGNORED.has(k) && !k.startsWith('x-')) warn(at + '"' + k + '" has no effect here');
      if (s.platform && !/^linux\/(amd64|x86_64)/.test(s.platform)) warn(at + 'only linux/amd64 images run here, not ' + s.platform);
      const n = s.scale || (s.deploy && s.deploy.replicas); if (n && Number(n) !== 1) warn(at + 'one copy is started, not ' + n);

      const vars = new Map();
      for (const f of list(s.env_file, at + 'env_file')) { const p = clean(str(f && typeof f === 'object' ? f.path : f)), t = files.get(p); if (typeof t !== 'string') { if (f && (f.required === false || f.required === 'false')) continue; throw new Error(at + 'the file ' + p + ' is needed; choose the project folder'); } for (const [k, v] of parseEnv(t)) vars.set(k, v); }
      for (const [k, v] of pairs(s.environment, at + 'environment')) { if (v !== null) vars.set(k, v); else if (env.has(k)) vars.set(k, env.get(k)); }

      const ports = [], port = (x) => { const m = /^(\d+)(?:-(\d+))?$/.exec(x); if (!m) throw new Error(at + 'cannot read the port ' + x); for (let p = +m[1]; p <= (+m[2] || +m[1]) && ports.length < 64; p++) if (p > 0 && p < 65536 && !ports.includes(p)) ports.push(p); };
      for (const p of [...list(s.ports, at + 'ports'), ...list(s.expose, at + 'expose')]) { const t = p && typeof p === 'object' ? str(p.target) + '/' + (p.protocol || 'tcp') : str(p), [a, proto] = t.split('/'); if (proto && proto !== 'tcp') { warn(at + 'port ' + t + ' is not shown; only TCP is'); continue; } port(a.split(':').pop()); }

      const put = [], vols = [];
      for (const v of list(s.volumes, at + 'volumes')) {
        let from, to, type, nocopy = false; if (v && typeof v === 'object') { ({ source: from, target: to, type } = v); nocopy = !!(v.volume && v.volume.nocopy === true); if (v.volume && v.volume.subpath) throw new Error(at + 'a volume "subpath" is not supported'); } else { const p = str(v).split(':'); [from, to] = p.length > 1 ? p : [null, p[0]]; }
        if (type === 'tmpfs' || !from) continue; if (!to || to[0] !== '/') throw new Error(at + 'cannot read the volume ' + str(to));
        if (type ? type === 'volume' : !/^[./~]/.test(from)) { vols.push({ name: volume(from), to: '/' + clean(to), nocopy }); continue; }
        if (/docker\.sock$/.test(from)) { warn(at + 'there is no Docker to control here, so ' + from + ' is left out'); continue; }
        const got = /^[/~]/.test(from) ? [] : inside(from);
        // ./data that is not there yet: Docker makes an empty directory to keep things in; here that is a volume.
        if (!got.length && /^\./.test(from) && clean(from) && !/\.[^/]*$/.test(clean(from).split('/').pop())) { vols.push({ name: (project + '_dir_' + clean(from)).replace(/[^A-Za-z0-9_.-]/g, '-'), to: '/' + clean(to), nocopy: true }); warn(at + from + ' is kept in a volume in this browser, not in your folder'); continue; }
        if (!got.length) { warn(at + from + (/^[\/~]/.test(from) ? ' is a path on your computer, which a web page cannot read' : files.size ? ' is not in the project folder' : ' is not available; choose the project folder') + ', so ' + to + ' stays as it is in the image'); continue; }
        for (const [f, rest] of got) put.push({ to: '/' + clean(to + rest), file: f });
      }
      for (const kind of ['configs', 'secrets']) for (const e of list(s[kind], at + kind)) {
        const o = typeof e === 'string' ? { source: e } : map(e, at + kind), def = map(root[kind], kind)[o.source]; if (!def) throw new Error(at + 'unknown ' + kind.slice(0, -1) + ' ' + o.source);
        const t = o.target || (kind === 'secrets' ? o.source : '/' + o.source), to = '/' + clean(t[0] === '/' ? t : '/run/secrets/' + t), mode = o.mode ? parseInt(o.mode, 8) : undefined;
        if (def.content !== undefined) put.push({ to, text: str(def.content), mode }); else if (def.environment) { if (!env.has(def.environment)) throw new Error(at + def.environment + ' must be set for the secret ' + o.source); put.push({ to, text: env.get(def.environment), mode }); }
        else if (def.file) { const f = clean(def.file); if (!files.has(f)) throw new Error(at + 'the file ' + f + ' is needed; choose the project folder'); put.push({ to, file: f, mode }); } else throw new Error(at + 'the ' + kind.slice(0, -1) + ' ' + o.source + ' has no content or file');
      }

      const names = new Set([svc]); if (s.container_name) names.add(s.container_name); if (s.hostname) names.add(s.hostname);
      for (const w of Object.values(Array.isArray(s.networks) ? {} : map(s.networks, at + 'networks'))) for (const a of list(w && w.aliases, at + 'aliases')) names.add(a);
      const links = list(s.links, at + 'links').map((l) => l.split(':')).filter((l) => l[1]);
      const extra = pairs(Array.isArray(s.extra_hosts) ? s.extra_hosts.map((h) => h.replace(/[=:]/, '=')) : s.extra_hosts, at + 'extra_hosts').filter(([h, ip]) => { const good = /^[\d.]+$|^[\da-f:]+$/i.test(ip || ''); if (!good) warn(at + 'the extra host ' + h + ' is left out; only addresses work'); return good; });
      const deps = Array.isArray(s.depends_on) ? s.depends_on.map((d) => [d, {}]) : Object.entries(map(s.depends_on, at + 'depends_on'));
      for (const [d] of links) if (!deps.some((x) => x[0] === d)) deps.push([d, {}]);
      const restart = str(s.restart || (s.deploy && s.deploy.restart_policy && { any: 'always', 'on-failure': 'on-failure' }[s.deploy.restart_policy.condition || 'any']) || 'no');
      services.push({ service: svc, image: s.image, cmd: words(s.command, at + 'command'), ...(s.entrypoint !== undefined && s.entrypoint !== null ? { entrypoint: words(s.entrypoint, at + 'entrypoint') } : {}),
        env: [...vars].map(([k, v]) => k + '=' + v), user: str(s.user), workdir: str(s.working_dir), interactive: s.tty === true || s.stdin_open === true, ports, files: put, volumes: vols, names: [...names], links, extra, hostname: str(s.hostname),
        restart: /^(always|unless-stopped|on-failure)/.exec(restart)?.[1] || 'no', deps: deps.map(([d, o]) => ({ service: d, when: (o && o.condition) || 'service_started', required: !(o && o.required === false) })) });
    }
    if (!services.length) throw new Error('no service to start');
    for (const s of services) {
      s.deps = s.deps.filter((d) => { if (services.some((x) => x.service === d.service)) return true; if (!d.required) return false; throw new Error(s.service + ': depends on ' + d.service + ', which ' + (skipped.has(d.service) ? 'is in a profile that is off' : 'is not in this file')); });
      for (const [l] of s.links) if (!services.some((x) => x.service === l)) throw new Error(s.service + ': links to ' + l + ', which is not in this file');
    }
    const by = new Map(services.map((s) => [s.service, s])), done = new Map();
    const visit = (s, path) => { if (done.get(s) === 2) return; if (done.get(s) === 1) throw new Error('these services wait for each other: ' + [...path, s.service].join(' → ')); done.set(s, 1); for (const d of s.deps) visit(by.get(d.service), [...path, s.service]); done.set(s, 2); };
    for (const s of services) visit(s, []);
    const users = new Map(); for (const s of services) for (const v of s.volumes) users.set(v.name, (users.get(v.name) || new Set()).add(s.service));
    for (const [v, who] of users) if (who.size > 1) warn([...who].join(' and ') + ' share the volume ' + v + ', but only one running container can use a volume at a time.');
    for (const m of missing) warn('The variable ' + m + ' is not set; it is left empty.');
    return { name: project, services, warnings, needs: [...new Set(services.flatMap((s) => s.files.filter((f) => f.file).map((f) => f.file)))] };
  }
  globalThis.LotCompose = { parseYaml, parseEnv, expand, load };
})();
