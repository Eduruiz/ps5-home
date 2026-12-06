#pragma once

enum { HTTPD_LOST = 1 };  // the socket stopped working (network down, rest mode): retry

void httpd_init(const char *data_dir, int port);

// A listening socket on port, or -1.
int httpd_listen(int port);

// Serves the page and its API until the socket stops working.
int httpd_serve(int srv);
