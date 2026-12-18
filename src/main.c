// ps5-home: one page that lists the web pages of what runs on the console
// (payloads, homebrew), found by the ports they listen on.

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __PROSPERO__
#include <sys/sysctl.h>
#include <sys/syscall.h>

#include <ps5/kernel.h>
#endif

#include "httpd.h"
#include "launcher.h"
#include "scan.h"
#include "util.h"
#include "version.h"

#ifdef __PROSPERO__
#define PROCESS_NAME "ps5-home.elf"

// Another copy of this payload (by name, as ps5-payload-dev's klogsrv
// does) not in skip, -1 if none.
static pid_t find_other_copy(const pid_t *skip, int skipped) {
  int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
  size_t size = 0;
  if (sysctl(mib, 4, NULL, &size, NULL, 0)) return -1;
  uint8_t *buf = malloc(size);
  if (!buf || sysctl(mib, 4, buf, &size, NULL, 0)) {
    free(buf);
    return -1;
  }
  pid_t found = -1;
  for (uint8_t *p = buf; p < buf + size;) {
    int len = *(int *)p;
    pid_t pid = *(pid_t *)&p[72];
    if (len <= 0) break;
    int seen = 0;
    for (int i = 0; i < skipped; i++) seen |= skip[i] == pid;
    if (pid != getpid() && !seen && !strcmp((char *)&p[447], PROCESS_NAME)) found = pid;
    p += len;
  }
  free(buf);
  return found;
}

// A new copy takes over from the one running, stuck or not. Each copy is
// stopped once: one that already ended can stay listed (a zombie its parent
// did not collect), and stopping it again changes nothing.
static void replace_other_copy(void) {
  syscall(SYS_thr_set_name, -1, PROCESS_NAME);
  pid_t done[16];
  int count = 0;
  for (pid_t pid; count < 16 && (pid = find_other_copy(done, count)) > 0;) {
    done[count++] = pid;
    log_step("main: stopping the copy already running (pid %d)", (int)pid);
    kill(pid, SIGKILL);
  }
  if (count) sleep(1);
}

// The rights PS5-Download-Manager runs with: sceAppInstUtil registers the
// tile only for a process the system trusts.
static void raise_rights(void) {
  uint8_t caps[16];
  memset(caps, 0xff, sizeof(caps));
  int a = kernel_set_ucred_authid(-1, 0x4800000000010003ULL);
  int c = kernel_set_ucred_caps(-1, caps);
  log_step("main: rights raised (authid %s, caps %s)", a ? "refused" : "ok", c ? "refused" : "ok");
}
#endif

static void *start_tile(void *arg) {
  (void)arg;
  launcher_start();
  return NULL;
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);

#ifdef __PROSPERO__
  const char *data_dir = "/data/ps5-home";
  // Port 80 first: the console's address alone opens the page.
  const int ports[] = { 80, 8000 };
#else
  const char *data_dir = getenv("PS5HOME_DATA") ? getenv("PS5HOME_DATA") : "./data";
  const int ports[] = { getenv("PS5HOME_PORT") ? atoi(getenv("PS5HOME_PORT")) : 8000 };
#endif
  mkdir_p(data_dir);
#ifdef __PROSPERO__
  char log_path[600];
  snprintf(log_path, sizeof(log_path), "%s/log.txt", data_dir);
  if (freopen(log_path, "a", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
#endif
  fprintf(stderr, "--- ps5-home " PS5HOME_VERSION " starting\n");
#ifdef __PROSPERO__
  replace_other_copy();
  raise_rights();
#endif

  int port = 0, srv = -1;
  for (size_t i = 0; i < sizeof(ports) / sizeof(ports[0]) && srv < 0; i++) {
    srv = httpd_listen(ports[i]);
    port = ports[i];
  }
  if (srv < 0) {
    notify("PS5 Home: no free port, exiting");
    return 1;
  }
  scan_init(data_dir, port);
  httpd_init(data_dir, port);
  char ip[64];
  scan_host_ip(ip, sizeof(ip));
  if (!*ip) notify("PS5 Home is running: open it from the Media tab");
  else if (port == 80) notify("PS5 Home: http://%s", ip);
  else notify("PS5 Home: http://%s:%d", ip, port);
  // Once the page listens, as PS5-Download-Manager does; in a thread of its
  // own so a system that does not answer leaves the page working
  launcher_init(data_dir, port);
  spawn_thread(start_tile, NULL);

  // Like ftpsrv: after rest mode or a network change, listen again.
  while (httpd_serve(srv) == HTTPD_LOST) {
    do {
      sleep(3);
      srv = httpd_listen(port);
    } while (srv < 0);
    log_step("httpd: listening again");
  }
  return 0;
}
