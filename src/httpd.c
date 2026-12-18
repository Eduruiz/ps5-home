#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "cJSON.h"
#include "httpd.h"
#include "launcher.h"
#include "scan.h"
#include "util.h"
#include "web_index.h"
#include "web_i18n.h"
#include "web_qrcode.h"

#define MAX_HEADER 8192
#define MAX_PREFS (64 * 1024)

static char g_prefs_path[600];
static int g_port;

typedef struct {
  int fd;
  char method[8];
  char path[512];
  char *body;
  size_t body_len;
} request_t;

static void send_response(int fd, int status, const char *type, const void *body, size_t len,
                          const char *cache) {
  const char *reason = status == 200 ? "OK" : status == 400 ? "Bad Request"
                     : status == 404 ? "Not Found" : status == 413 ? "Payload Too Large" : "Error";
  char head[512];
  int n = snprintf(head, sizeof(head),
                   "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                   "Cache-Control: %s\r\nConnection: close\r\n\r\n",
                   status, reason, type, len, cache ? cache : "no-store");
  send(fd, head, (size_t)n, 0);
  const char *p = body;
  while (len > 0) {
    ssize_t w = send(fd, p, len, 0);
    if (w <= 0) break;
    p += w;
    len -= (size_t)w;
  }
}

static void send_json(int fd, cJSON *json) {
  char *text = cJSON_PrintUnformatted(json);
  send_response(fd, 200, "application/json", text, strlen(text), NULL);
  free(text);
  cJSON_Delete(json);
}

static void send_text(int fd, int status, const char *msg) {
  send_response(fd, status, "text/plain; charset=utf-8", msg, strlen(msg), NULL);
}

static void send_prefs(int fd) {
  FILE *f = fopen(g_prefs_path, "rb");
  char *text = malloc(MAX_PREFS + 1);
  size_t n = f && text ? fread(text, 1, MAX_PREFS, f) : 0;
  if (f) fclose(f);
  if (!n) send_response(fd, 200, "application/json", "{}", 2, NULL);
  else send_response(fd, 200, "application/json", text, n, NULL);
  free(text);
}

// Favorites, names and order, the same for every phone and PC.
static void save_prefs(request_t *r) {
  cJSON *j = r->body ? cJSON_ParseWithLength(r->body, r->body_len) : NULL;
  if (!cJSON_IsObject(j)) {
    cJSON_Delete(j);
    send_text(r->fd, 400, "not a JSON object");
    return;
  }
  cJSON_Delete(j);
  char tmp[640];
  snprintf(tmp, sizeof(tmp), "%s.tmp", g_prefs_path);
  FILE *f = fopen(tmp, "wb");
  int ok = f && fwrite(r->body, 1, r->body_len, f) == r->body_len;
  if (f && fclose(f)) ok = 0;
  if (!ok || rename(tmp, g_prefs_path)) {
    send_text(r->fd, 500, "could not save");
    return;
  }
  send_response(r->fd, 200, "application/json", "{\"ok\":true}", 11, NULL);
}

static void send_tile(int fd) {
  cJSON *j = cJSON_CreateObject();
  cJSON_AddBoolToObject(j, "deleted", launcher_deleted());
  send_json(fd, j);
}

static void send_image(int fd, unsigned char *data, size_t len, const char *type) {
  if (!len) send_text(fd, 404, "no icon");
  else send_response(fd, 200, type, data, len, "max-age=300");
  free(data);
}

static void route(request_t *r) {
  int get = !strcmp(r->method, "GET");
  if (get && (!strcmp(r->path, "/") || !strcmp(r->path, "/index.html"))) {
    send_response(r->fd, 200, "text/html; charset=utf-8", web_index_html, web_index_html_len, NULL);
  } else if (get && !strcmp(r->path, "/i18n.js")) {
    send_response(r->fd, 200, "text/javascript; charset=utf-8", web_i18n_js, web_i18n_js_len, NULL);
  } else if (get && !strcmp(r->path, "/qrcode.js")) {
    send_response(r->fd, 200, "text/javascript; charset=utf-8", web_qrcode_js, web_qrcode_js_len,
                  "max-age=86400");
  } else if (get && !strcmp(r->path, "/api/services")) {
    send_json(r->fd, scan_services(8000));
  } else if (get && !strcmp(r->path, "/api/prefs")) {
    send_prefs(r->fd);
  } else if (!strcmp(r->method, "POST") && !strcmp(r->path, "/api/prefs")) {
    save_prefs(r);
  } else if (get && !strcmp(r->path, "/api/tile")) {
    send_tile(r->fd);
  } else if (!strcmp(r->method, "POST") && !strcmp(r->path, "/api/tile/restore")) {
    launcher_restore();
    send_response(r->fd, 200, "application/json", "{\"deleted\":false}", 17, NULL);
  } else if (get && !strncmp(r->path, "/icon/app/", 10)) {
    unsigned char *data;
    const char *type = NULL;
    size_t len = scan_app_icon(r->path + 10, &data, &type);
    send_image(r->fd, data, len, type);
  } else if (get && !strncmp(r->path, "/icon/", 6)) {
    unsigned char *data;
    const char *type = NULL;
    size_t len = scan_icon(atoi(r->path + 6), &data, &type);
    send_image(r->fd, data, len, type);
  } else {
    send_text(r->fd, 404, "not found");
  }
}

static int read_request(request_t *r) {
  char buf[MAX_HEADER + 1];
  size_t len = 0;
  char *end = NULL;
  while (!end) {
    if (len >= MAX_HEADER) return 413;
    ssize_t n = recv(r->fd, buf + len, MAX_HEADER - len, 0);
    if (n <= 0) return -1;
    len += (size_t)n;
    buf[len] = 0;
    end = strstr(buf, "\r\n\r\n");
  }
  *end = 0;
  char *body_start = end + 4;
  size_t have = len - (size_t)(body_start - buf);

  char *save = NULL;
  char *line = strtok_r(buf, "\r\n", &save);
  if (!line || sscanf(line, "%7s %511s", r->method, r->path) != 2) return 400;
  size_t content_length = 0;
  while ((line = strtok_r(NULL, "\r\n", &save))) {
    char *colon = strchr(line, ':');
    if (!colon) continue;
    *colon = 0;
    if (!strcasecmp(line, "Content-Length")) content_length = strtoul(colon + 1, NULL, 10);
  }
  char *q = strchr(r->path, '?');
  if (q) *q = 0;

  if (content_length > MAX_PREFS) return 413;
  if (content_length) {
    r->body = malloc(content_length + 1);
    if (!r->body) return -1;
    size_t copy = have < content_length ? have : content_length;
    memcpy(r->body, body_start, copy);
    while (copy < content_length) {
      ssize_t n = recv(r->fd, r->body + copy, content_length - copy, 0);
      if (n <= 0) return -1;
      copy += (size_t)n;
    }
    r->body[content_length] = 0;
    r->body_len = content_length;
  }
  return 0;
}

static void *client_thread(void *arg) {
  request_t r = { .fd = (int)(intptr_t)arg };
  struct timeval tv = { .tv_sec = 15 };
  setsockopt(r.fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  int rc = read_request(&r);
  if (rc == 0) route(&r);
  else if (rc > 0) send_text(r.fd, rc, "bad request");
  free(r.body);
  close(r.fd);
  return NULL;
}

int httpd_listen(int port) {
  int one = 1;
  int srv = socket(AF_INET, SOCK_STREAM, 0);
  if (srv < 0) return -1;
  setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                              .sin_addr.s_addr = htonl(INADDR_ANY) };
  // A copy just stopped may still hold the port for a moment
  int bound = 0;
  for (int i = 0; i < 6 && !bound; i++) {
    bound = bind(srv, (struct sockaddr *)&addr, sizeof(addr)) == 0;
    if (!bound && errno != EADDRINUSE) break;
    if (!bound) usleep(500 * 1000);
  }
  if (!bound || listen(srv, 16)) {
    close(srv);
    return -1;
  }
  return srv;
}

void httpd_init(const char *data_dir, int port) {
  snprintf(g_prefs_path, sizeof(g_prefs_path), "%s/prefs.json", data_dir);
  g_port = port;
}

int httpd_serve(int srv) {
  fprintf(stderr, "httpd: listening on port %d\n", g_port);
  for (;;) {
    int fd = accept(srv, NULL, NULL);
    if (fd < 0) {
      if (errno == EINTR) continue;
      // Rest mode takes the network down under the listening socket.
      log_step("httpd: accept failed: %s", strerror(errno));
      break;
    }
    if (spawn_thread(client_thread, (void *)(intptr_t)fd)) close(fd);
  }
  close(srv);
  return HTTPD_LOST;
}
