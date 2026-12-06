// Finds what listens on the console and what each thing is.
//
// Listening ports are found by trying to bind each one: "address in use"
// means something holds it. Nothing is sent to a port for that (an ELF
// loader would take a probe for a payload), and the kernel's own socket
// tables (sysctl pcblist) are not read: their layout on the console differs
// from the FreeBSD headers. A port that is in use is then confirmed by a
// connect (outgoing connections hold ports too) and asked what it is: a
// banner means FTP or something else, an HTTP answer gives its <title> and
// its icon.

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <zlib.h>

#include "scan.h"
#include "util.h"

#define MAX_SERVICES 256  // ports in use, outgoing connections included
#define MAX_APPS 512
#define PROBE_MAX (256 * 1024)
#define ICON_MAX (1024 * 1024)
#define CONNECT_MS 400
#define ANSWER_MS 1500
#define PROBE_THREADS 6

// Ports nothing is sent to: payload loaders run whatever arrives.
static const int k_quiet_ports[] = { 9020, 9021 };

// Names for ports that do not say what they are.
static const struct { int port; const char *name; } k_known[] = {
  { 9020, "ELF loader" },
  { 9021, "ELF loader" },
  { 3232, "klog" },
  { 2121, "FTP" },
};

typedef struct {
  int port;
  int kind;
  int lan;          // reachable from the network, not only from the console
  int status;       // HTTP status
  char title[128];  // <title>, or a banner's first line
  char page[512];       // where / led (redirects followed)
  char icon_href[512];  // the page's icon, as written in it
  char app_id[16];  // the installed app this looks like
  char app_name[128];
  unsigned char *icon;  // fetched from icon_href
  size_t icon_len;
  char icon_type[64];
} service_t;

typedef struct {
  char id[16];
  char name[128];
  char key[128];  // name lowercased, letters and digits only
} app_t;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;       // the last scan's results
static pthread_mutex_t g_scan_lock = PTHREAD_MUTEX_INITIALIZER;  // one scan at a time
static int g_scanning;
static char g_data_dir[512];
static int g_self_port;
static service_t g_services[MAX_SERVICES];
static int g_count;
static int64_t g_scanned_at = -1;
static app_t g_apps[MAX_APPS];
static int g_app_count;
static int64_t g_apps_at = -1;
static char g_host_ip[64];

static const char *app_meta_dir(void) {
#ifdef __PROSPERO__
  return "/user/appmeta";
#else
  const char *dir = getenv("PS5HOME_APPMETA");
  return dir ? dir : "./appmeta";
#endif
}

// --- sockets ---------------------------------------------------------------

static int in_use(int port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return 0;
  struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
  int used = bind(fd, (struct sockaddr *)&a, sizeof(a)) && errno == EADDRINUSE;
  close(fd);
  return used;
}

static int connect_to(uint32_t ip, int port, int timeout_ms) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  int flags = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                           .sin_addr.s_addr = ip };
  if (connect(fd, (struct sockaddr *)&a, sizeof(a)) && errno != EINPROGRESS) {
    close(fd);
    return -1;
  }
  struct pollfd p = { .fd = fd, .events = POLLOUT };
  int err = 0;
  socklen_t len = sizeof(err);
  if (poll(&p, 1, timeout_ms) != 1 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) || err) {
    close(fd);
    return -1;
  }
  fcntl(fd, F_SETFL, flags);
  return fd;
}

static int wait_readable(int fd, int timeout_ms) {
  struct pollfd p = { .fd = fd, .events = POLLIN };
  return poll(&p, 1, timeout_ms) == 1;
}

// Reads until the peer closes, cap bytes arrive or nothing comes for a while.
static size_t read_all(int fd, char *buf, size_t cap, int timeout_ms) {
  size_t len = 0;
  int64_t until = now_ms() + timeout_ms;
  while (len < cap) {
    int left = (int)(until - now_ms());
    if (left <= 0 || !wait_readable(fd, left)) break;
    ssize_t n = recv(fd, buf + len, cap - len, 0);
    if (n <= 0) break;
    len += (size_t)n;
  }
  return len;
}

// The console's address on the network: the source of a UDP "connection"
// (nothing is sent).
static void find_host_ip(void) {
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(53) };
  inet_pton(AF_INET, "1.1.1.1", &a.sin_addr);
  struct sockaddr_in me;
  socklen_t len = sizeof(me);
  char ip[64] = "";
  if (fd >= 0 && !connect(fd, (struct sockaddr *)&a, sizeof(a)) &&
      !getsockname(fd, (struct sockaddr *)&me, &len))
    inet_ntop(AF_INET, &me.sin_addr, ip, sizeof(ip));
  if (fd >= 0) close(fd);
  pthread_mutex_lock(&g_lock);
  copy_str(g_host_ip, ip, sizeof(g_host_ip));
  pthread_mutex_unlock(&g_lock);
}

// --- HTTP ------------------------------------------------------------------

typedef struct {
  int status;
  char type[64];
  char location[512];
  int gzip;
  char *body;
  size_t body_len;
} response_t;

static void decode_chunked(char *body, size_t *len) {
  char *in = body, *out = body, *end = body + *len;
  while (in < end) {
    char *line_end = memchr(in, '\n', (size_t)(end - in));
    if (!line_end) break;
    size_t size = strtoul(in, NULL, 16);
    in = line_end + 1;
    if (!size || size > (size_t)(end - in)) break;
    memmove(out, in, size);
    out += size;
    in += size;
    if (in < end && *in == '\r') in++;
    if (in < end && *in == '\n') in++;
  }
  *len = (size_t)(out - body);
}

// Parses a response read whole into buf (which it changes).
static int parse_response(char *buf, size_t len, response_t *r) {
  memset(r, 0, sizeof(*r));
  buf[len] = 0;
  if (strncmp(buf, "HTTP/", 5)) return -1;
  char *head_end = strstr(buf, "\r\n\r\n");
  if (!head_end) return -1;
  *head_end = 0;
  r->body = head_end + 4;
  r->body_len = len - (size_t)(r->body - buf);
  char *sp = strchr(buf, ' ');
  r->status = sp ? atoi(sp + 1) : 0;
  int chunked = 0;
  for (char *line = strstr(buf, "\r\n"); line; line = strstr(line, "\r\n")) {
    line += 2;
    char *colon = strchr(line, ':');
    char *eol = strstr(line, "\r\n");
    if (!colon || (eol && colon > eol)) continue;
    size_t vlen = eol ? (size_t)(eol - colon - 1) : strlen(colon + 1);
    char value[512];
    snprintf(value, sizeof(value), "%.*s", (int)vlen, colon + 1);
    char *v = trim(value);
    if (!strncasecmp(line, "Content-Type:", 13)) copy_str(r->type, v, sizeof(r->type));
    else if (!strncasecmp(line, "Location:", 9)) copy_str(r->location, v, sizeof(r->location));
    else if (!strncasecmp(line, "Transfer-Encoding:", 18) && strcasestr(v, "chunked")) chunked = 1;
    else if (!strncasecmp(line, "Content-Encoding:", 17) && strcasestr(v, "gzip")) r->gzip = 1;
  }
  if (chunked) decode_chunked(r->body, &r->body_len);
  return 0;
}

// GET path on an open connection to port (closed after); buf must hold
// cap + 1 bytes.
static int http_exchange(int fd, int port, const char *path, char *buf, size_t cap, response_t *r) {
  char req[768];
  int n = snprintf(req, sizeof(req),
                   "GET %s HTTP/1.0\r\nHost: 127.0.0.1:%d\r\nUser-Agent: ps5-home\r\n"
                   "Accept: */*\r\nConnection: close\r\n\r\n", path, port);
  send(fd, req, (size_t)n, 0);
  // Read until the peer closes, or the body it announced is in (some keep
  // the connection open anyway)
  size_t len = 0, want = 0;
  int64_t until = now_ms() + ANSWER_MS;
  while (len < cap && (!want || len < want)) {
    int left = (int)(until - now_ms());
    if (left <= 0 || !wait_readable(fd, left)) break;
    ssize_t got = recv(fd, buf + len, cap - len, 0);
    if (got <= 0) break;
    len += (size_t)got;
    buf[len] = 0;
    char *head_end = want ? NULL : strstr(buf, "\r\n\r\n");
    if (head_end) {
      *head_end = 0;
      const char *cl = strcasestr(buf, "\r\nContent-Length:");
      if (cl) want = (size_t)(head_end + 4 - buf) + strtoul(cl + 17, NULL, 10);
      *head_end = '\r';
    }
  }
  close(fd);
  return parse_response(buf, len, r);
}

// GET path from 127.0.0.1:port.
static int http_get(int port, const char *path, char *buf, size_t cap, response_t *r) {
  int fd = connect_to(htonl(INADDR_LOOPBACK), port, CONNECT_MS);
  if (fd < 0) return -1;
  return http_exchange(fd, port, path, buf, cap, r);
}

// The path a link on the page at page points to (relative or absolute, maybe
// a full URL to the console itself); 0 if it points elsewhere.
static int local_path(const char *href, const char *page, char *out, size_t size) {
  if (!strncmp(href, "http://", 7) || !strncmp(href, "https://", 8) || !strncmp(href, "//", 2)) {
    const char *host = strstr(href, "//") + 2;
    if (strncmp(host, "127.0.0.1", 9) && strncmp(host, "localhost", 9) &&
        (!*g_host_ip || strncmp(host, g_host_ip, strlen(g_host_ip))))
      return 0;
    const char *slash = strchr(host, '/');
    copy_str(out, slash ? slash : "/", size);
    return 1;
  }
  if (href[0] == '/') {
    snprintf(out, size, "%s", href);
    return 1;
  }
  while (!strncmp(href, "./", 2)) href += 2;
  const char *dir_end = strrchr(page, '/');
  int dir_len = dir_end ? (int)(dir_end - page) : 0;
  snprintf(out, size, "%.*s/%s", dir_len, page, href);
  return 1;
}

// GET that follows redirects while they stay on the console; path becomes
// where it ended.
// The first request goes on fd when it is open (-1: a new connection).
static int http_get_follow(int port, int fd, char *path, size_t path_size, char *buf, size_t cap,
                           response_t *r) {
  for (int hop = 0; hop < 3; hop++) {
    int failed = hop == 0 && fd >= 0 ? http_exchange(fd, port, path, buf, cap, r)
                                     : http_get(port, path, buf, cap, r);
    if (failed) return -1;
    char next[512];
    if (r->status < 300 || r->status >= 400 || !*r->location ||
        !local_path(r->location, path, next, sizeof(next)))
      return 0;
    copy_str(path, next, path_size);
  }
  return 0;
}

static void decode_entities(char *s) {
  static const struct { const char *from; char to; } k[] = {
    { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&#39;", '\'' },
    { "&nbsp;", ' ' },
  };
  char *out = s;
  for (char *in = s; *in;) {
    int done = 0;
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]) && !done; i++) {
      size_t n = strlen(k[i].from);
      if (!strncasecmp(in, k[i].from, n)) {
        *out++ = k[i].to;
        in += n;
        done = 1;
      }
    }
    if (!done) *out++ = *in++;
  }
  *out = 0;
}

// A gzip body some servers send even unasked (the web file manager), made
// plain into out; its length, 0 if it is not gzip.
static size_t gunzip(const char *in, size_t len, char *out, size_t cap) {
  z_stream z = { 0 };
  if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK) return 0;
  z.next_in = (Bytef *)in;
  z.avail_in = (uInt)len;
  z.next_out = (Bytef *)out;
  z.avail_out = (uInt)cap;
  int rc = inflate(&z, Z_FINISH);
  size_t n = (rc == Z_STREAM_END || rc == Z_BUF_ERROR || rc == Z_OK) ? z.total_out : 0;
  inflateEnd(&z);
  out[n] = 0;
  return n;
}

// The text of the page's <title>, spaces folded.
static void find_title(const char *html, char *out, size_t size) {
  out[0] = 0;
  const char *t = strcasestr(html, "<title");
  if (!t || !(t = strchr(t, '>'))) return;
  const char *end = strcasestr(++t, "</title");
  if (!end) return;
  size_t n = 0;
  int space = 0;
  for (; t < end && n + 1 < size; t++) {
    if (isspace((unsigned char)*t)) {
      space = n > 0;
      continue;
    }
    if (space && n + 2 < size) out[n++] = ' ';
    space = 0;
    out[n++] = *t;
  }
  out[n] = 0;
  decode_entities(out);
}

// A tag attribute's value (quoted or not).
static int attr(const char *tag, const char *tag_end, const char *name, char *out, size_t size) {
  size_t nlen = strlen(name);
  for (const char *p = tag; p && p < tag_end; p++) {
    if (strncasecmp(p, name, nlen) || !isspace((unsigned char)p[-1])) continue;
    const char *v = p + nlen;
    while (isspace((unsigned char)*v)) v++;
    if (*v != '=') continue;
    v++;
    while (isspace((unsigned char)*v)) v++;
    char quote = (*v == '"' || *v == '\'') ? *v++ : 0;
    size_t n = 0;
    while (v < tag_end && *v && n + 1 < size &&
           (quote ? *v != quote : !isspace((unsigned char)*v) && *v != '>'))
      out[n++] = *v++;
    out[n] = 0;
    decode_entities(out);
    return 1;
  }
  return 0;
}

// The best icon the page names: an apple-touch-icon (large) before any other.
static void find_icon(const char *html, char *out, size_t size) {
  out[0] = 0;
  int best = 0;
  for (const char *tag = strcasestr(html, "<link"); tag; tag = strcasestr(tag + 5, "<link")) {
    const char *end = strchr(tag, '>');
    if (!end) break;
    char rel[64], href[512];
    if (!attr(tag, end, "rel", rel, sizeof(rel)) || !strcasestr(rel, "icon")) continue;
    if (!attr(tag, end, "href", href, sizeof(href)) || !*href) continue;
    int score = strcasestr(rel, "apple-touch") ? 2 : 1;
    if (score > best) {
      best = score;
      copy_str(out, href, size);
    }
  }
}

static const char *sniff_image(const unsigned char *d, size_t n) {
  if (n >= 8 && !memcmp(d, "\x89PNG", 4)) return "image/png";
  if (n >= 3 && !memcmp(d, "\xff\xd8\xff", 3)) return "image/jpeg";
  if (n >= 6 && !memcmp(d, "GIF8", 4)) return "image/gif";
  if (n >= 12 && !memcmp(d, "RIFF", 4) && !memcmp(d + 8, "WEBP", 4)) return "image/webp";
  if (n >= 4 && !memcmp(d, "\0\0\1\0", 4)) return "image/x-icon";
  for (size_t i = 0; i + 4 <= n && i < 512; i++)
    if (!memcmp(d + i, "<svg", 4)) return "image/svg+xml";
  return NULL;
}

// Fetches the icon of a page into s (a data: URI is decoded by the browser:
// kept as it is in icon_href).
static void fetch_icon(service_t *s, char *buf) {
  if (!strncmp(s->icon_href, "data:", 5)) return;
  // the icon the page names, else a favicon.ico next to the page or at /
  const char *tries[3] = { s->icon_href, "favicon.ico", "/favicon.ico" };
  response_t r;
  const char *type = NULL;
  for (int i = *s->icon_href ? 0 : 1; i < 3 && !type; i++) {
    char path[512];
    if (!local_path(tries[i], s->page, path, sizeof(path))) continue;
    if (http_get_follow(s->port, -1, path, sizeof(path), buf, ICON_MAX, &r) || r.status != 200) continue;
    type = sniff_image((unsigned char *)r.body, r.body_len);
  }
  if (!type) return;
  s->icon = malloc(r.body_len);
  if (!s->icon) return;
  memcpy(s->icon, r.body, r.body_len);
  s->icon_len = r.body_len;
  copy_str(s->icon_type, type, sizeof(s->icon_type));
}

// --- installed apps --------------------------------------------------------

static void make_key(const char *name, char *key, size_t size) {
  size_t n = 0;
  for (; *name && n + 1 < size; name++)
    if (isalnum((unsigned char)*name)) key[n++] = (char)tolower((unsigned char)*name);
  key[n] = 0;
}

static char *read_file(const char *path, size_t max, size_t *len) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  char *data = malloc(max + 1);
  size_t n = data ? fread(data, 1, max, f) : 0;
  fclose(f);
  if (!data || !n) {
    free(data);
    return NULL;
  }
  data[n] = 0;
  if (len) *len = n;
  return data;
}

// An app's name from its param.json (the default language's title).
static int app_name(const char *dir, char *out, size_t size) {
  char path[700];
  snprintf(path, sizeof(path), "%s/param.json", dir);
  char *text = read_file(path, 256 * 1024, NULL);
  if (!text) return 0;
  cJSON *j = cJSON_Parse(text);
  free(text);
  cJSON *loc = cJSON_GetObjectItem(j, "localizedParameters");
  const char *lang = cJSON_GetStringValue(cJSON_GetObjectItem(loc, "defaultLanguage"));
  cJSON *entry = lang ? cJSON_GetObjectItem(loc, lang) : NULL;
  if (!entry) entry = cJSON_GetObjectItem(loc, "en-US");
  const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(entry, "titleName"));
  int ok = name && *name;
  if (ok) copy_str(out, name, size);
  cJSON_Delete(j);
  return ok;
}

static int valid_title_id(const char *id) {
  if (strlen(id) != 9) return 0;
  for (int i = 0; i < 9; i++)
    if (!isupper((unsigned char)id[i]) && !isdigit((unsigned char)id[i])) return 0;
  return 1;
}

static void load_apps(void) {
  g_app_count = 0;
  DIR *d = opendir(app_meta_dir());
  if (!d) return;
  struct dirent *e;
  while ((e = readdir(d)) && g_app_count < MAX_APPS) {
    if (!valid_title_id(e->d_name)) continue;
    app_t *a = &g_apps[g_app_count];
    char dir[600];
    snprintf(dir, sizeof(dir), "%s/%s", app_meta_dir(), e->d_name);
    if (!app_name(dir, a->name, sizeof(a->name))) continue;
    copy_str(a->id, e->d_name, sizeof(a->id));
    make_key(a->name, a->key, sizeof(a->key));
    if (strlen(a->key) >= 4) g_app_count++;
  }
  closedir(d);
}

// The installed app whose name the page title holds (or that holds it): an
// app's web page usually carries its name.
static const app_t *match_app(const char *title) {
  char key[128];
  make_key(title, key, sizeof(key));
  if (strlen(key) < 4) return NULL;
  const app_t *best = NULL;
  for (int i = 0; i < g_app_count; i++) {
    const app_t *a = &g_apps[i];
    if ((strstr(key, a->key) || strstr(a->key, key)) && (!best || strlen(a->key) > strlen(best->key)))
      best = a;
  }
  return best;
}

// --- icons kept on disk ----------------------------------------------------

// So a favorite that is off still shows its icon.
static void keep_icon(const service_t *s) {
  char path[700];
  snprintf(path, sizeof(path), "%s/icons", g_data_dir);
  mkdir_p(path);
  snprintf(path, sizeof(path), "%s/icons/%d", g_data_dir, s->port);
  size_t old_len = 0;
  char *old = read_file(path, ICON_MAX, &old_len);
  int same = old && old_len == s->icon_len && !memcmp(old, s->icon, old_len);
  free(old);
  if (same) return;
  FILE *f = fopen(path, "wb");
  if (!f) return;
  fwrite(s->icon, 1, s->icon_len, f);
  fclose(f);
}

// --- the scan --------------------------------------------------------------

static const char *known_name(int port) {
  for (size_t i = 0; i < sizeof(k_known) / sizeof(k_known[0]); i++)
    if (k_known[i].port == port) return k_known[i].name;
  return NULL;
}

static int quiet(int port) {
  for (size_t i = 0; i < sizeof(k_quiet_ports) / sizeof(k_quiet_ports[0]); i++)
    if (k_quiet_ports[i] == port) return 1;
  return 0;
}

// Asks a port what it is over one connection: some servers complain about
// a connection that sends nothing (Patch Manager shows a debug notice), so
// the same connection checks it listens, whether the network reaches it, and
// carries the request. port is set to 0 when nothing listens.
static void probe(service_t *s, char *buf) {
  if (quiet(s->port)) {
    s->kind = SVC_OTHER;
    return;
  }
  int fd = -1;
  if (*g_host_ip) {
    uint32_t ip;
    inet_pton(AF_INET, g_host_ip, &ip);
    fd = connect_to(ip, s->port, CONNECT_MS);
    s->lan = fd >= 0;
  }
  if (fd < 0) fd = connect_to(htonl(INADDR_LOOPBACK), s->port, CONNECT_MS);
  if (fd < 0) {
    s->port = 0;  // a connection's port, not a listener
    return;
  }
  // Something that talks first is not a web server.
  if (wait_readable(fd, 250)) {
    size_t n = read_all(fd, buf, 512, 300);
    close(fd);
    buf[n] = 0;
    s->kind = !strncmp(buf, "220", 3) ? SVC_FTP : SVC_OTHER;
    char *eol = strpbrk(buf, "\r\n");
    if (eol) *eol = 0;
    int printable = 1;
    for (char *p = buf; *p; p++) printable &= isprint((unsigned char)*p) != 0;
    char *text = s->kind == SVC_FTP ? buf + 3 : buf;
    while (*text == '-' || *text == ' ') text++;
    if (printable) copy_str(s->title, text, sizeof(s->title));
    return;
  }

  response_t r;
  copy_str(s->page, "/", sizeof(s->page));
  if (http_get_follow(s->port, fd, s->page, sizeof(s->page), buf, PROBE_MAX, &r)) {
    s->kind = SVC_OTHER;
    return;
  }
  s->kind = SVC_HTTP;
  s->status = r.status;
  if (strcasestr(r.type, "html") || !*r.type) {
    char *page = r.body;
    char *plain = r.gzip ? malloc(PROBE_MAX + 1) : NULL;
    if (plain && gunzip(r.body, r.body_len, plain, PROBE_MAX)) page = plain;
    find_title(page, s->title, sizeof(s->title));
    find_icon(page, s->icon_href, sizeof(s->icon_href));
    free(plain);
  }
  // No page at / (an API): not something to open
  // nor a refusal without a page (401 is a login, which is)
  if (r.status == 400 || r.status == 404 || r.status == 405 || r.status == 501 ||
      (r.status >= 400 && r.status != 401 && !*s->title)) {
    s->kind = SVC_OTHER;
    return;
  }
  const app_t *app = *s->title ? match_app(s->title) : NULL;
  if (app) {
    copy_str(s->app_id, app->id, sizeof(s->app_id));
    copy_str(s->app_name, app->name, sizeof(s->app_name));
  }
  if (!app) {
    fetch_icon(s, buf);
    if (s->icon) keep_icon(s);
  }
}

typedef struct {
  service_t *fresh;
  int found;
  int next;
  pthread_mutex_t lock;
} work_t;

// Asks the ports one after another, a few workers at once (a page that is
// slow to answer does not hold up the others).
static void *probe_worker(void *arg) {
  work_t *w = arg;
  char *buf = malloc(ICON_MAX + 1);
  if (!buf) return NULL;
  for (;;) {
    pthread_mutex_lock(&w->lock);
    int i = w->next++;
    pthread_mutex_unlock(&w->lock);
    if (i >= w->found) break;
    service_t *s = &w->fresh[i];
    const service_t *before = NULL;
    for (int j = 0; j < g_count; j++)
      if (g_services[j].port == s->port) before = &g_services[j];
    // Known and still holding its port: left alone, as it was
    if (before) {
      *s = *before;
      s->icon = NULL;
      if (before->icon && (s->icon = malloc(before->icon_len)))
        memcpy(s->icon, before->icon, before->icon_len);
      else
        s->icon_len = 0;
      continue;
    }
    probe(s, buf);
  }
  free(buf);
  return NULL;
}

static void scan_now(void) {
  if (g_apps_at < 0 || now_ms() - g_apps_at > 60000) {
    load_apps();
    g_apps_at = now_ms();
  }
  find_host_ip();
  int64_t started_at = now_ms();

  int ports[MAX_SERVICES];
  int found = 0;
#ifdef __PROSPERO__
  const int first = 1;
#else
  const int first = 1024;  // the PC: lower ports need root to bind
#endif
  for (int port = first; port <= 65535 && found < MAX_SERVICES; port++) {
    if (port != g_self_port && in_use(port)) ports[found++] = port;
  }

  int64_t ports_ms = now_ms() - started_at;
  static service_t fresh[MAX_SERVICES];
  memset(fresh, 0, sizeof(fresh));
  for (int i = 0; i < found; i++) fresh[i].port = ports[i];
  work_t work = { .fresh = fresh, .found = found, .lock = PTHREAD_MUTEX_INITIALIZER };
  pthread_t workers[PROBE_THREADS];
  int started = 0;
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, 1024 * 1024);
  for (int i = 0; i < PROBE_THREADS && i < found; i++)
    if (!pthread_create(&workers[started], &attr, probe_worker, &work)) started++;
  pthread_attr_destroy(&attr);
  if (!started) probe_worker(&work);
  for (int i = 0; i < started; i++) pthread_join(workers[i], NULL);
  // Ports that turned out to be no listener drop out
  int kept = 0;
  for (int i = 0; i < found; i++)
    if (fresh[i].port) fresh[kept++] = fresh[i];
  found = kept;
  pthread_mutex_lock(&g_lock);
  for (int i = 0; i < g_count; i++) free(g_services[i].icon);
  memcpy(g_services, fresh, sizeof(fresh));
  g_count = found;
  g_scanned_at = now_ms();
  pthread_mutex_unlock(&g_lock);
  fprintf(stderr, "scan: %d ports in %lld ms (finding them %lld ms)\n", found,
          (long long)(g_scanned_at - started_at), (long long)ports_ms);
}

void scan_host_ip(char *out, size_t size) {
  find_host_ip();
  pthread_mutex_lock(&g_lock);
  copy_str(out, g_host_ip, size);
  pthread_mutex_unlock(&g_lock);
}

void scan_init(const char *data_dir, int self_port) {
  copy_str(g_data_dir, data_dir, sizeof(g_data_dir));
  g_self_port = self_port;
}

static void *scan_in_background(void *arg) {
  (void)arg;
  pthread_mutex_lock(&g_scan_lock);
  scan_now();
  pthread_mutex_unlock(&g_scan_lock);
  pthread_mutex_lock(&g_lock);
  g_scanning = 0;
  pthread_mutex_unlock(&g_lock);
  return NULL;
}

cJSON *scan_services(int max_age_ms) {
  pthread_mutex_lock(&g_lock);
  if (g_scanned_at < 0) {
    // The first time there is nothing to show yet: wait for it.
    pthread_mutex_unlock(&g_lock);
    pthread_mutex_lock(&g_scan_lock);
    if (g_scanned_at < 0) scan_now();
    pthread_mutex_unlock(&g_scan_lock);
    pthread_mutex_lock(&g_lock);
  } else if (now_ms() - g_scanned_at > max_age_ms && !g_scanning) {
    // Later, the last results now and fresh ones for the next ask.
    g_scanning = 1;
    if (spawn_thread(scan_in_background, NULL)) g_scanning = 0;
  }
  cJSON *o = cJSON_CreateObject();
  cJSON_AddStringToObject(o, "host_ip", g_host_ip);
  cJSON_AddNumberToObject(o, "self", g_self_port);
  cJSON *list = cJSON_AddArrayToObject(o, "services");
  for (int i = 0; i < g_count; i++) {
    const service_t *s = &g_services[i];
    cJSON *j = cJSON_CreateObject();
    cJSON_AddNumberToObject(j, "port", s->port);
    cJSON_AddStringToObject(j, "kind", s->kind == SVC_HTTP ? "http" : s->kind == SVC_FTP ? "ftp" : "other");
    cJSON_AddBoolToObject(j, "lan", s->lan);
    if (s->status) cJSON_AddNumberToObject(j, "status", s->status);
    if (*s->title) cJSON_AddStringToObject(j, "title", s->title);
    if (known_name(s->port)) cJSON_AddStringToObject(j, "known", known_name(s->port));
    if (*s->app_id) {
      cJSON_AddStringToObject(j, "app", s->app_id);
      cJSON_AddStringToObject(j, "app_name", s->app_name);
    }
    char icon[600] = "";
    if (*s->app_id) snprintf(icon, sizeof(icon), "/icon/app/%s", s->app_id);
    else if (s->icon) snprintf(icon, sizeof(icon), "/icon/%d?%zu", s->port, s->icon_len);
    else if (!strncmp(s->icon_href, "data:", 5)) copy_str(icon, s->icon_href, sizeof(icon));
    if (*icon) cJSON_AddStringToObject(j, "icon", icon);
    cJSON_AddItemToArray(list, j);
  }
  cJSON_AddNumberToObject(o, "age_ms", (double)(now_ms() - g_scanned_at));
  pthread_mutex_unlock(&g_lock);
  return o;
}

size_t scan_icon(int port, unsigned char **data, const char **type) {
  size_t len = 0;
  *data = NULL;
  pthread_mutex_lock(&g_lock);
  for (int i = 0; i < g_count && !len; i++) {
    const service_t *s = &g_services[i];
    if (s->port != port || !s->icon) continue;
    if ((*data = malloc(s->icon_len))) {
      memcpy(*data, s->icon, s->icon_len);
      len = s->icon_len;
      *type = sniff_image(s->icon, s->icon_len);
    }
  }
  pthread_mutex_unlock(&g_lock);
  if (len) return len;
  char path[700];
  snprintf(path, sizeof(path), "%s/icons/%d", g_data_dir, port);
  char *kept = read_file(path, ICON_MAX, &len);
  if (!kept || !(*type = sniff_image((unsigned char *)kept, len))) {
    free(kept);
    return 0;
  }
  *data = (unsigned char *)kept;
  return len;
}

size_t scan_app_icon(const char *title_id, unsigned char **data, const char **type) {
  *data = NULL;
  if (!valid_title_id(title_id)) return 0;
  char path[700];
  snprintf(path, sizeof(path), "%s/%s/icon0.png", app_meta_dir(), title_id);
  size_t len = 0;
  char *icon = read_file(path, 4 * 1024 * 1024, &len);
  if (!icon || !(*type = sniff_image((unsigned char *)icon, len))) {
    free(icon);
    return 0;
  }
  *data = (unsigned char *)icon;
  return len;
}
