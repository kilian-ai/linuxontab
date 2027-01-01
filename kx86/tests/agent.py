# Checks the agent (agent.c) from inside a python container:
#   python agent.py <token>, with the container's output going to its log
import os, socket, struct, sys, time, hashlib
TOK, n, bad = sys.argv[1], 0, 0
def ok(c, what):
    global n, bad
    n += 1
    if not c: bad += 1; print('FAILED:', what, flush=True)
def conn(line, tok=TOK):
    s = socket.create_connection(('127.0.0.1', 61099), 10); s.settimeout(20); s.sendall((tok + ' ' + line + '\n').encode()); return s
def head(s):
    h = b''
    while not h.endswith(b'\n'):
        c = s.recv(1)
        if not c: break
        h += c
    return h.decode().strip()
def rest(s):
    o = b''
    while True:
        c = s.recv(65536)
        if not c: return o
        o += c
def call(line, data=b'', tok=TOK):
    s = conn(line, tok)
    if data: s.sendall(data)
    h = head(s); r = rest(s); s.close(); return h, r
def until(s, want, secs=15):
    o = b''; t = time.time()
    while want not in o and time.time() - t < secs:
        try: c = s.recv(4096)
        except OSError: break
        if not c: break
        o += c
    return o
ok(call('ls /', tok='x' * 32)[0] == 'err not allowed', 'wrong token')
ok(call('ls /', tok=TOK[:-1])[0] == 'err not allowed', 'short token')
ok(call('nope /')[0].startswith('err'), 'unknown request')
ok(call('ls etc')[0].startswith('err'), 'relative path')
h, r = call('ls /'); names = [l.split(' ')[4] for l in r.decode().splitlines()]
ok(h == 'ok 0' and 'etc' in names and 'usr' in names, 'ls /')
ok(sorted(names) == sorted(os.listdir('/')), 'ls / is complete')
ok(call('ls /no/such')[0] == 'err No such file or directory', 'ls missing')
os.makedirs('/tmp/a b%c/deep/er'); open('/tmp/a b%c/é\nx', 'w').write('odd'); os.symlink('/etc', '/tmp/a b%c/link'); os.symlink('/nowhere', '/tmp/a b%c/dead')
h, r = call('ls /tmp/a%20b%25c'); e = {l.split(' ')[4]: l.split(' ') for l in r.decode().splitlines()}
ok(set(e) == {'deep', 'é%0ax', 'link', 'dead'}, 'odd names: %r' % (e,))
ok(e['link'][1] == '1' and e['link'][5] == '/etc' and e['dead'][1] == '0' and e['deep'][1] == '1', 'links and directories')
ok(call('get /tmp/a%20b%25c/é%0ax') == ('ok 3', b'odd'), 'get odd name')
ok(call('get /tmp/a%20b%25c/link/passwd')[1] == open('/etc/passwd', 'rb').read(), 'absolute links stay in the container')
ok(call('get /etc')[0] == 'err not a regular file' and call('get /dev/zero')[0].startswith('err'), 'get not a file')
for size in (0, 1, 65536, 3000001):
    d = os.urandom(size); ok(call('put /tmp/up %d' % size, d)[0] == 'ok 0' and open('/tmp/up', 'rb').read() == d, 'put %d' % size)
    ok(call('get /tmp/up') == ('ok %d' % size, d), 'get %d' % size)
os.chmod('/tmp/up', 0o751); os.chown('/tmp/up', 7, 8); call('put /tmp/up 3', b'new'); s = os.stat('/tmp/up')
ok((s.st_mode & 0o7777, s.st_uid, s.st_gid, s.st_size) == (0o751, 7, 8, 3), 'put keeps mode and owner')
s = conn('put /tmp/up 100'); s.sendall(b'part'); s.close(); time.sleep(1)
ok(open('/tmp/up').read() == 'new' and not os.path.exists('/tmp/up.lot-upload'), 'a broken upload changes nothing')
ok(call('put /no/such/dir/x 1', b'x')[0].startswith('err'), 'put into missing directory')
ok(call('mkdir /tmp/made')[0] == 'ok 0' and os.path.isdir('/tmp/made') and call('mkdir /tmp/made')[0].startswith('err'), 'mkdir')
ok(call('rm /tmp/a%20b%25c')[0] == 'ok 0' and not os.path.exists('/tmp/a b%c') and os.path.exists('/etc/passwd'), 'rm does not follow links')
ok(call('rm /')[0].startswith('err') and call('rm /..//.')[0].startswith('err') and os.path.exists('/etc/passwd'), 'rm /')
print('marker-one', flush=True); s = conn('log 0'); h = head(s); ok(h == 'ok 0' and b'marker-one' in until(s, b'marker-one'), 'log')
print('marker-two', flush=True); ok(b'marker-two' in until(s, b'marker-two'), 'log follows'); s.close()
s = conn('sh 31 97'); ok(head(s) == 'ok 0', 'sh'); s.sendall(b'stty size; id -u; echo in-$((40+2))\n'); o = until(s, b'in-42')
ok(b'31 97' in o and b'in-42' in o, 'shell: %r' % o); s.sendall(b'\xff' + struct.pack('>HH', 40, 120)); time.sleep(.3); s.sendall(b'stty size\n'); ok(b'40 120' in until(s, b'40 120'), 'resize')
s.sendall(b'sleep 60\n'); time.sleep(1); s.sendall(b'\x03echo back-$((1+1))\n'); ok(b'back-2' in until(s, b'back-2'), 'Ctrl-C')
s.sendall(b'exit\n'); t = time.time(); rest(s); ok(time.time() - t < 10, 'exit ends the connection')
s = conn('dbg 24 80'); head(s); s.sendall(b'pwd; ls -d usr; busybox echo tools-$((3+4))\n'); o = until(s, b'tools-7'); ok(b'/root' in o and b'tools-7' in o, 'debug shell: %r' % o)
c = [conn('sh 24 80') for _ in range(4)]; [head(x) for x in c]; [x.sendall(b'echo n-$((%d+10))\n' % i) for i, x in enumerate(c)]
ok(all(b'n-%d' % (i + 10) in until(x, b'n-%d' % (i + 10)) for i, x in enumerate(c)), 'four shells'); [x.close() for x in c]
print('agent: %d checks, %d bad' % (n, bad), flush=True)
