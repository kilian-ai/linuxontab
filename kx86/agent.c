// kx86 --agent <port> <token file> <root>: lets the page look into a container.
// One request per connection, one process per connection:
//
//   <token> <op> [args]\n       paths are percent-encoded, inside the container
//   ls <dir> | get <file> | put <file> <size>, then the bytes | rm <path> |
//   mkdir <dir> | stop <signal> <seconds>, which ends the program and unmounts
//   its volumes | log <offset> (follows) | sh <rows> <cols> | dbg <rows> <cols>
//
// The answer starts with "ok <size>\n" or "err <reason>\n". sh is a shell in
// the container, dbg one outside it with LinuxOnTab's own tools, for images
// that have none. In both, a 0xff byte from the page is followed by a new size
// (rows and columns, two bytes each); UTF-8 never contains 0xff.
//
// Containers share a network, hence the token.
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mntent.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <termios.h>
#include <unistd.h>
#define LOGFILE "/var/log/container.log"
int proc_start(void (*fn)(void));
static int S, lsock, pts, debug; static char token[80], *root;
static int all(int fd, const void *p, long n) { while (n > 0) { long r = write(fd, p, n); if (r < 0 && errno == EINTR) continue; if (r <= 0) return -1; p = (const char *)p + r; n -= r; } return 0; }
static void no(const char *why) { dprintf(S, "err %s\n", why); shutdown(S, SHUT_WR); _exit(0); }
static void check(int r) { if (r < 0) no(strerror(errno)); }
static char *dec(char *s) { char *o = s; if (!s) no("bad request"); for (char *p = s; *p; p++) { unsigned v; if (*p == '%' && sscanf(p + 1, "%2x", &v) == 1) { *o++ = v; p += 2; } else *o++ = *p; } *o = 0; if (*s != '/') no("bad path"); return s; }
static int room(char *b, int n, const char *s) { int k = 0; for (; *s && k < n - 4; s++) { unsigned char c = *s; if (c <= ' ' || c == '%' || c == 127) k += sprintf(b + k, "%%%02x", c); else b[k++] = c; } b[k] = 0; return k; }
static void ls(const char *p) {
  DIR *d = opendir(p); if (!d) no(strerror(errno)); check(chdir(p)); dprintf(S, "ok 0\n"); static char o[32768], t[4096]; int k = 0;
  for (struct dirent *e; (e = readdir(d)); ) {
    struct stat s, u; if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || lstat(e->d_name, &s) < 0) continue;
    int dir = S_ISDIR(s.st_mode); *t = 0; if (S_ISLNK(s.st_mode)) { int n = readlink(e->d_name, t, sizeof t - 1); t[n < 0 ? 0 : n] = 0; dir = !stat(e->d_name, &u) && S_ISDIR(u.st_mode); }
    if (k > (int)sizeof o - 16000) { if (all(S, o, k)) return; k = 0; }
    k += sprintf(o + k, "%o %d %lld %lld ", (unsigned)s.st_mode, dir, (long long)s.st_size, (long long)s.st_mtime); k += room(o + k, 800, e->d_name); o[k++] = ' '; k += room(o + k, 12000, t); o[k++] = '\n';
  }
  all(S, o, k);
}
static void get(const char *p) {
  int f = open(p, O_RDONLY | O_NONBLOCK); struct stat s; check(f); check(fstat(f, &s)); if (!S_ISREG(s.st_mode)) no("not a regular file");
  dprintf(S, "ok %lld\n", (long long)s.st_size); static char b[65536]; for (long r; (r = read(f, b, sizeof b)) > 0; ) if (all(S, b, r)) return;
}
static void put(const char *p, long long n) {
  static char t[4200], b[65536]; snprintf(t, sizeof t, "%s.lot-upload", p); struct stat s; int have = !stat(p, &s); if (have && !S_ISREG(s.st_mode)) no("not a regular file");
  int f = open(t, O_WRONLY | O_CREAT | O_TRUNC, 0644); check(f);
  while (n > 0) { long r = read(S, b, n < (long long)sizeof b ? n : sizeof b); if (r < 0 && errno == EINTR) continue; if (r <= 0 || all(f, b, r)) { int e = r > 0 ? errno : ECONNRESET; unlink(t); no(strerror(e)); } n -= r; }
  if (have) { fchown(f, s.st_uid, s.st_gid); fchmod(f, s.st_mode & 07777); } close(f); if (rename(t, p) < 0) { int e = errno; unlink(t); no(strerror(e)); } dprintf(S, "ok 0\n");
}
static int rmtree(char *p) {
  struct stat s; if (lstat(p, &s) < 0) return -1; if (!S_ISDIR(s.st_mode)) return unlink(p);
  DIR *d = opendir(p); if (!d) return -1; int l = strlen(p), bad = 0; struct dirent *e;
  while (!bad && (e = readdir(d))) { if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue; if (l + strlen(e->d_name) + 2 > 4096) { errno = ENAMETOOLONG; bad = 1; } else { sprintf(p + l, "/%s", e->d_name); bad = rmtree(p) < 0; p[l] = 0; } }
  int k = errno; closedir(d); errno = k; return bad ? -1 : rmdir(p);
}
static void logs(long long off) {
  int f = open(LOGFILE, O_RDONLY); check(f); struct stat s; fstat(f, &s); if (off < 0) off = s.st_size > 262144 ? s.st_size - 262144 : 0;
  dprintf(S, "ok %lld\n", off); static char b[65536];
  for (;;) {
    long r = pread(f, b, sizeof b, off); if (r > 0) { if (all(S, b, r)) return; off += r; continue; }
    if (!fstat(f, &s) && s.st_size < off) { off = 0; continue; }   // started again
    struct pollfd q = {S, POLLIN}; if (poll(&q, 1, 250) > 0 && read(S, b, sizeof b) <= 0) return;
  }
}
static void shell_child(void) {
  signal(SIGCHLD, SIG_DFL); signal(SIGPIPE, SIG_DFL); setsid(); ioctl(pts, TIOCSCTTY, 0); for (int i = 0; i < 3; i++) dup2(pts, i); for (int i = 3; i < 64; i++) close(i);
  setenv("TERM", "xterm-256color", 1);
  if (debug) { chdir(root); char *a[] = {"sh", 0}; execv("/bin/sh", a); }
  else { char *a[] = {"kx86", "--container", "/run/lot/spec", "--", "sh", "-c", "command -v bash >/dev/null 2>&1 && exec bash; exec sh", 0}; execv("/run/lot/kx86", a); }
  dprintf(2, "cannot start a shell: %s\n", strerror(errno)); _exit(126);
}
static void shell(int rows, int cols) {
  int m = open("/dev/ptmx", O_RDWR | O_NOCTTY); if (m < 0) m = open("/dev/pts/ptmx", O_RDWR | O_NOCTTY); check(m); int z = 0, n; char name[32]; check(ioctl(m, TIOCSPTLCK, &z)); check(ioctl(m, TIOCGPTN, &n));
  sprintf(name, "/dev/pts/%d", n); pts = open(name, O_RDWR | O_NOCTTY); check(pts); struct winsize w = {rows, cols}; ioctl(m, TIOCSWINSZ, &w);
  int pid = proc_start(shell_child); check(pid); close(pts); dprintf(S, "ok 0\n");
  static unsigned char b[16384]; unsigned char sz[4]; int want = 0; struct pollfd q[2] = {{S, POLLIN}, {m, POLLIN}};
  for (;;) {
    if (poll(q, 2, -1) < 0) { if (errno == EINTR) continue; break; }
    if (q[1].revents) { long r = read(m, b, sizeof b); if (r <= 0 || all(S, b, r)) break; }
    if (q[0].revents) {
      long r = read(S, b, sizeof b), from = 0; if (r <= 0) break;
      for (long i = 0; i < r; i++) {
        if (want) { sz[4 - want] = b[i]; if (!--want) { struct winsize v = {sz[0] << 8 | sz[1], sz[2] << 8 | sz[3]}; ioctl(m, TIOCSWINSZ, &v); } from = i + 1; }
        else if (b[i] == 0xff) { all(m, b + from, i - from); want = 4; from = i + 1; }
      }
      if (r > from) all(m, b + from, r - from);
    }
  }
  close(m); kill(-pid, SIGHUP);
}
static void stop(int sig, int secs) {
  char b[16] = {0}; int f = open("/tmp/.ctr-pid", O_RDONLY), pid = 0; if (f >= 0) { read(f, b, 15); close(f); pid = atoi(b); }
  struct stat s; if (pid > 1 && stat("/tmp/.ctr-exit", &s) < 0) { kill(pid, sig > 0 && sig < 65 ? sig : SIGTERM); for (int k = 0; k < secs * 10 && (stat("/tmp/.ctr-exit", &s) < 0 || !s.st_size); k++) usleep(100000); }
  int running = pid > 1 && stat("/tmp/.ctr-exit", &s) < 0, busy = 0; sync();
  // The volumes are /dev/vde and up; bind mounts come after the disks they show.
  static char m[64][512]; int n = 0; FILE *t = setmntent("/proc/mounts", "r"); for (struct mntent *e; t && n < 64 && (e = getmntent(t)); ) if (!strncmp(e->mnt_fsname, "/dev/vd", 7) && e->mnt_fsname[7] >= 'e') snprintf(m[n++], 512, "%s", e->mnt_dir);
  if (t) endmntent(t); while (n--) if (umount(m[n]) < 0) busy = 1; sync(); dprintf(S, "ok %d\n", running ? 2 : busy);
}
static void serve(void) {
  close(lsock); static char l[16384]; int n = 0; struct timeval tv = {10}; setsockopt(S, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  for (;;) { if (n == sizeof l - 1 || read(S, l + n, 1) != 1) _exit(0); if (l[n] == '\n') break; n++; }
  l[n] = 0; tv.tv_sec = 0; setsockopt(S, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  char *k = strtok(l, " "), *op = strtok(0, " "), *a = strtok(0, " "), *b = strtok(0, " ");
  if (!k || strcmp(k, token)) no("not allowed"); if (!op) no("bad request");
  if (!strcmp(op, "log")) logs(a ? atoll(a) : -1);
  else if (!strcmp(op, "stop")) stop(a ? atoi(a) : 0, b ? atoi(b) : 10);
  else if (!strcmp(op, "sh") || !strcmp(op, "dbg")) { debug = *op == 'd'; shell(a ? atoi(a) : 24, b ? atoi(b) : 80); }
  else {
    check(chroot(root)); check(chdir("/")); umask(022); static char p[4200]; dec(a); if (strlen(a) > 4096) no("name too long"); strcpy(p, a);
    if (!strcmp(op, "ls")) ls(p); else if (!strcmp(op, "get")) get(p); else if (!strcmp(op, "put") && b) put(p, atoll(b));
    else if (!strcmp(op, "mkdir")) { check(mkdir(p, 0755)); dprintf(S, "ok 0\n"); } else if (!strcmp(op, "rm")) { if (!p[strspn(p, "/.")]) no("not the root directory"); check(rmtree(p)); dprintf(S, "ok 0\n"); }
    else no("unknown request");
  }
  shutdown(S, SHUT_WR); _exit(0);
}
void agent_main(char **v) {
  struct sockaddr_in a = {AF_INET, htons(atoi(v[0]))}; int one = 1, f = open(v[1], O_RDONLY | O_CLOEXEC), n = f < 0 ? -1 : read(f, token, sizeof token - 1); root = v[2];
  if (n < 16) { dprintf(2, "agent: no token\n"); _exit(1); } token[strcspn(token, "\n")] = 0; close(f);
  lsock = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0); setsockopt(lsock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  if (bind(lsock, (void *)&a, sizeof a) < 0 || listen(lsock, 16) < 0) { dprintf(2, "agent: %s\n", strerror(errno)); _exit(1); }
  signal(SIGCHLD, SIG_IGN); signal(SIGPIPE, SIG_IGN);
  for (;;) { S = accept(lsock, 0, 0); if (S < 0) { if (errno != EINTR && errno != ECONNABORTED) usleep(100000); continue; } setsockopt(S, IPPROTO_TCP, 1, &one, sizeof one); if (proc_start(serve) < 0) dprintf(S, "err %s\n", strerror(errno)); close(S); }
}
