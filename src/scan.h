#pragma once

#include <stddef.h>

#include "cJSON.h"

enum { SVC_HTTP, SVC_FTP, SVC_OTHER };

// Paths and the console's own panel port, set once at start.
void scan_init(const char *data_dir, int self_port);

// The console's address on the network ("" without one).
void scan_host_ip(char *out, size_t size);

// The services listening on the console, scanned again when the last scan is
// older than max_age_ms. The caller owns the JSON.
cJSON *scan_services(int max_age_ms);

// An icon the last scan found for a port (its favicon, or the app it belongs
// to), or one kept on disk from before. Returns malloc'd bytes, 0 if none.
size_t scan_icon(int port, unsigned char **data, const char **type);

// An installed app's icon0.png by title id.
size_t scan_app_icon(const char *title_id, unsigned char **data, const char **type);
