#pragma once

#include <stddef.h>
#include <stdint.h>

void copy_str(char *dst, const char *src, size_t size);
char *trim(char *s);
int mkdir_p(const char *path);

// Replaces characters that are unsafe in file names; rejects "." and "..".
void sanitize_filename(char *name);

// Constant-time comparison for secrets.
int secure_equals(const char *a, const char *b);

int64_t now_ms(void);

// Starts a detached thread with a stack large enough for TLS and our buffers
// (the PS5 default is small).
int spawn_thread(void *(*fn)(void *), void *arg);

// Writes a log line to stderr and forces it to disk, so the last steps survive
// a console crash.
void log_step(const char *fmt, ...);

// Sends a toast on the PS5; prints to stderr on the host build.
void notify(const char *fmt, ...);
