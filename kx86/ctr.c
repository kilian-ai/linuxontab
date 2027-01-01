// kx86 --container <spec> [-- command...]: start a program inside an unpacked
// container image, the way a container runtime does, minus the isolation:
// every LinuxOnTab container has a kernel of its own.
//
// The spec is NUL-separated: root, user[:group], working directory, the number
// of variables, the variables, then the command. The program is started by
// execve, so scripts work and the kernel finds kx86 again through binfmt_misc
// (registered with F, which keeps it open across the chroot).
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
extern char **environ;
static void fail(int code, const char *what, const char *why) { dprintf(2, "container: %s: %s\n", what, why); _exit(code); }
static int number(const char *s, unsigned *v) { char *e; if (*s < '0' || *s > '9') return 0; *v = strtoul(s, &e, 10); return !*e; }
void container_main(const char *path, int extra, char **more) {
  static char buf[1 << 17]; int fd = open(path, O_RDONLY | O_CLOEXEC), n = 0, r;
  if (fd < 0) fail(125, path, strerror(errno));
  while (n < (int)sizeof buf && (r = read(fd, buf + n, sizeof buf - n)) > 0) n += r;
  close(fd); if (!n || n == sizeof buf || buf[n - 1]) fail(125, path, "damaged or too long");
  static char *f[4096]; int k = 0; for (char *p = buf; p < buf + n && k < 4095; p += strlen(p) + 1) f[k++] = p;
  if (k < 4 || atoi(f[3]) < 0 || atoi(f[3]) > k - 4) fail(125, path, "damaged");
  int ne = atoi(f[3]); char **env = f + 4, **cmd = f + 4 + ne; if (extra) cmd = more; if (!cmd[0]) fail(125, path, "no command given");
  if (chroot(f[0]) < 0 || chdir("/") < 0) fail(125, f[0], strerror(errno));
  char *us = f[1], *gs = strchr(us, ':'); if (gs) *gs++ = 0;
  unsigned uid = 0, gid = 0; const char *home = "/"; struct passwd *pw = 0;
  if (*us) { if (number(us, &uid)) pw = getpwuid(uid); else if (!(pw = getpwnam(us))) fail(125, us, "no such user in this image"); }
  else pw = getpwuid(0);
  if (pw) { uid = pw->pw_uid; gid = pw->pw_gid; home = strdup(pw->pw_dir); }
  const char *uname = pw ? strdup(pw->pw_name) : 0;
  if (gs && *gs && !number(gs, &gid)) { struct group *g = getgrnam(gs); if (!g) fail(125, gs, "no such group in this image"); gid = g->gr_gid; }
  gid_t gr[64]; int ng = 64; if (gs || !uname || getgrouplist(uname, gid, gr, &ng) < 0) gr[0] = gid, ng = 1;
  if (uid) for (int t = 0; t < 3; t++) { struct stat s; if (!fstat(t, &s) && S_ISCHR(s.st_mode)) fchown(t, uid, -1); }
  if (*f[2] && chdir(f[2]) < 0) { for (char *p = f[2] + 1; ; p++) if (!*p || *p == '/') { char c = *p; *p = 0; mkdir(f[2], 0755); if (!c) break; *p = c; } if (chdir(f[2]) < 0) fail(125, f[2], strerror(errno)); }
  setgroups(ng, gr); if (setgid(gid) < 0 || setuid(uid) < 0) fail(125, "changing user", strerror(errno));
  clearenv(); setenv("HOME", home, 1); setenv("TERM", "xterm-256color", 1); for (int i = 0; i < ne; i++) putenv(env[i]);
  if (!getenv("PATH")) setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
  if (strchr(cmd[0], '/')) execve(cmd[0], cmd, environ);
  else {
    int e = ENOENT; char b[4096];
    for (const char *p = getenv("PATH"); p; p = strchr(p, ':') ? strchr(p, ':') + 1 : 0) { snprintf(b, sizeof b, "%.*s/%s", (int)strcspn(p, ":"), p, cmd[0]); execve(b, cmd, environ); if (errno != ENOENT && errno != ENOTDIR) e = errno; }
    errno = e;
  }
  fail(errno == ENOENT ? 127 : 126, cmd[0], strerror(errno));
}
