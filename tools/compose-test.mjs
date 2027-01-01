// node tools/compose-test.mjs [compose files...]: checks shell/lot-compose.js. YAML is compared with Ruby's parser.
import fs from 'node:fs'; import { execFileSync } from 'node:child_process'; import assert from 'node:assert/strict';
await import('../shell/lot-oci.js'); await import('../shell/lot-compose.js'); const { parseYaml, load, expand, parseEnv } = globalThis.LotCompose;
let n = 0, bad = 0; const t = (what, f) => { n++; try { f(); } catch (e) { bad++; console.log('FAILED:', what, '\n   ', String(e.message).split('\n').slice(0, 12).join('\n    ')); } };
const RB = 'require "yaml";require "json"; def c(n,a) case n when Psych::Nodes::Alias then a[n.anchor] when Psych::Nodes::Scalar then v=n.quoted ? n.value : (n.value=~/\\A(~|null|)\\z/i ? nil : n.value=~/\\Atrue\\z/i ? true : n.value=~/\\Afalse\\z/i ? false : n.value); a[n.anchor]=v if n.anchor; v when Psych::Nodes::Sequence then o=[]; a[n.anchor]=o if n.anchor; n.children.each{|x| o<<c(x,a)}; o when Psych::Nodes::Mapping then o={}; m=[]; a[n.anchor]=o if n.anchor; n.children.each_slice(2){|k,v| kk=c(k,a).to_s; vv=c(v,a); if kk=="<<" then m.concat(vv.is_a?(Array) ? vv : [vv]) else o[kk]=vv end}; m.each{|x| x.each{|k,v| o[k]=v unless o.key?(k)}}; o end end; d=YAML.parse(STDIN.read); puts JSON.generate([d ? c(d.root,{}) : nil])';
const ruby = (s) => JSON.parse(execFileSync('ruby', ['-e', RB], { input: s, encoding: 'utf8', env: { ...process.env, LANG: 'en_US.UTF-8' } }))[0];
const sort = (v) => (Array.isArray(v) ? v.map(sort) : v && typeof v === 'object' ? Object.fromEntries(Object.keys(v).sort().map((k) => [k, sort(v[k])])) : v);
const YAML = ['a: 1\nb:\n  c: x # no\n  d: "y # yes"\n', '- a\n- b: 1\n  c: 2\n-\n  d: 3\n- - x\n  - y\n', 'a:\n- 1\n- 2\nb: x\n', 'a: |\n  one\n   two\n\n  three\n\nb: >\n  one\n  two\n\n  three\n    four\n  five\nc: |-\n  x\nd: |+\n  y\n\n',
  'a: [1, "b, c", {d: e, f: }, [x]]\nb: {a: [1,\n  2], c: "d"}\nc: [CMD, curl, -f, "http://x:80/"]\n', "a: 'it''s'\nb: \"tab\\tq\\\"\\u00e9\"\nc: http://x:80/a#b\nd: a:b\n", 'x: &a\n  k: v\n  l: [1]\ny:\n  <<: *a\n  k: w\nz:\n  <<: [*a, {m: n}]\nq: *a\n',
  '---\n# c\na:   \n\nb: ~\nc: null\nd: true\n', 'a: one\n  two\n  three\nb: x\n', '"a b": 1\n\'c\': 2\n? d\n'.replace('? d\n', ''), 'a: "one\n  two\n\n  three"\n', '- |\n  x\n  y\n- z\n', 'a:\n  - b: |\n      q\n    c: 1\n  -   d: 2\n      e: 3\n', 'p:\n  - "80:80"\n  - 443:443\n  - ${X:-1}:2\n', '- &x a\n- *x\n', 'a: {b: c}\n\n\n', 'a: - b\n'.replace('- b', '-b'), 'k: >-\n  a\n  b\n\n\nl: 1\n', 'a b c: d\n', "cmd: sh -c 'x: y'\n".replace('x: y', 'x y'), 'a:\n    b:\n        - 1\n    c: 2\n'];
for (const y of YAML) t('yaml ' + JSON.stringify(y), () => assert.deepEqual(sort(parseYaml(y)), sort(ruby(y))));
for (const f of process.argv.slice(2)) t('yaml ' + f, () => { const s = fs.readFileSync(f, 'utf8'); assert.deepEqual(sort(parseYaml(s)), sort(ruby(s))); });
for (const y of ['a: 1\n b: 2', 'a:\n\tb: 1', 'a: "x', 'a: [1', 'a: b: c', 'a: 1\na: 2', 'a: *x', 'a\nb: 1', 'a: !reset x', 'a: 1\n---\nb: 2', 'a: {b: c', 'a: [1] x']) t('must fail: ' + JSON.stringify(y), () => assert.throws(() => parseYaml(y), /^Error: line \d/));
t('no prototype tricks', () => { const o = parseYaml('__proto__:\n  x: 1\n'); assert.equal(({}).x, undefined); assert.ok(Object.hasOwn(o, '__proto__')); });
const E = (s, o = {}) => expand(s, new Map(Object.entries(o)), new Set());
t('variables', () => { assert.equal(E('$A-${A}-$$A-${B:-d}-${B-d}-${E:-d}-${E-d}-${A:+y}${B:+n}-${B:-${A}x}', { A: '1', E: '' }), '1-1-$A-d-d-d--y-1x'); assert.throws(() => E('${B:?please}'), /B must be set: please/); assert.throws(() => E('a$')); });
t('.env', () => assert.deepEqual([...parseEnv('# x\nA=1\nexport B="a b\\n" # c\nC=\'$x\'\nD=a#b #c\n\nE=\n')], [['A', '1'], ['B', 'a b\n'], ['C', '$x'], ['D', 'a#b'], ['E', '']]));
const WP = `services:
  db:
    image: mariadb:\${V:-11}
    restart: always
    environment: {MYSQL_ROOT_PASSWORD: \${PW}, N: 1.10, FROM_ENV: }
    volumes: [dbdata:/var/lib/mysql, ./init:/docker-entrypoint-initdb.d:ro]
    healthcheck: {test: [CMD, x]}
  web:
    image: wordpress
    command: ["a b", c]
    depends_on: {db: {condition: service_healthy}}
    ports: ["127.0.0.1:8080:80", "9000-9001:9000-9001", {target: 443}]
    env_file: web.env
    networks: {n: {aliases: [site]}}
    configs: [{source: c, target: /etc/c.conf}]
    secrets: [s]
    cap_add: [X]
  job: {image: alpine, entrypoint: sh -c, command: "'echo $$HOME'", depends_on: [db], profiles: [extra]}
configs: {c: {content: "hi \${PW}\\n"}}
secrets: {s: {file: ./s.txt}}
volumes: {dbdata: }
networks: {n: }
`;
const files = new Map([['init/a.sql', null], ['init/b/c.sql', null], ['web.env', 'Q=1\nR=2'], ['s.txt', null]]), env = new Map([['PW', 'p'], ['FROM_ENV', 'e']]);
t('a project', () => {
  const p = load(WP, { files, env, name: 'My App' }), [db, web] = p.services; assert.equal(p.name, 'myapp'); assert.equal(p.services.length, 2);
  assert.equal(db.image, 'mariadb:11'); assert.deepEqual(db.env, ['MYSQL_ROOT_PASSWORD=p', 'N=1.10', 'FROM_ENV=e']); assert.equal(db.restart, 'always');
  assert.deepEqual(db.files, [{ to: '/docker-entrypoint-initdb.d/a.sql', file: 'init/a.sql' }, { to: '/docker-entrypoint-initdb.d/b/c.sql', file: 'init/b/c.sql' }]);
  assert.deepEqual(web.ports, [80, 9000, 9001, 443]); assert.deepEqual(web.cmd, ['a b', 'c']); assert.deepEqual(web.env, ['Q=1', 'R=2']); assert.deepEqual(web.names, ['web', 'site']);
  assert.deepEqual(web.files, [{ to: '/etc/c.conf', text: 'hi p\n', mode: undefined }, { to: '/run/secrets/s', file: 's.txt', mode: undefined }]); assert.deepEqual(web.deps, [{ service: 'db', when: 'service_healthy', required: true }]);
  assert.equal(p.warnings.length, 1); assert.match(p.warnings.join(), /"cap_add" has no effect/); assert.deepEqual(db.volumes, [{ name: 'myapp_dbdata', to: '/var/lib/mysql', nocopy: false }]);
});
t('profiles and words', () => { const j = load(WP, { files, env: new Map([...env, ['COMPOSE_PROFILES', 'extra']]) }).services[2]; assert.deepEqual([j.entrypoint, j.cmd], [['sh', '-c'], ['echo $HOME']]); });
const fails = (what, y, re) => t(what, () => assert.throws(() => load(y), re));
fails('cycle', 'services:\n  a: {image: x, depends_on: [b]}\n  b: {image: x, depends_on: [a]}\n', /a → b → a/); fails('build', 'services: {a: {build: .}}', /not supported yet/); fails('missing dependency', 'services: {a: {image: x, depends_on: [q]}}', /q, which is not in this file/);
fails('no services', 'version: "3"', /no "services:"/); fails('env_file', 'services: {a: {image: x, env_file: a.env}}', /choose the project folder/); fails('include', 'include: [x]\nservices: {a: {image: x}}', /include/);
t('missing bind and variable warn', () => assert.equal(load('services: {a: {image: "x:$T", volumes: [./h.conf:/h, /var/run/docker.sock:/var/run/docker.sock]}}').warnings.length, 3));
t('volumes', () => {
  const p = load('name: p\nservices:\n  a: {image: x, volumes: ["./data:/d", "one:/o", {type: volume, source: two, target: /t, volume: {nocopy: true}}, "ext:/e", /anon]}\n  b: {image: x, volumes: ["one:/o"]}\nvolumes: {one: , two: {name: my.two}, ext: {external: true}}');
  assert.deepEqual(p.services[0].volumes, [{ name: 'p_dir_data', to: '/d', nocopy: true }, { name: 'p_one', to: '/o', nocopy: false }, { name: 'my.two', to: '/t', nocopy: true }, { name: 'ext', to: '/e', nocopy: false }]); assert.match(p.warnings.join(), /a and b share the volume p_one/);
});
fails('unlisted volume', 'services: {a: {image: x, volumes: ["v:/v"]}}', /v is not listed/);
console.log('compose: ' + n + ' checks, ' + bad + ' bad'); process.exit(bad ? 1 : 0);
