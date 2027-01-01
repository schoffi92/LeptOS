/* tls.h - for mail-check: the server is on this computer, without encryption. */
#pragma once
#include <sys/types.h>
struct tls;
static inline struct tls *tls_connect(int fd, const char *host, char *err, size_t n) { (void)fd; (void)host; (void)err; (void)n; return 0; }
static inline ssize_t tls_read(struct tls *t, void *b, size_t n) { (void)t; (void)b; (void)n; return -1; }
static inline ssize_t tls_write(struct tls *t, const void *b, size_t n) { (void)t; (void)b; (void)n; return -1; }
static inline void tls_close(struct tls *t) { (void)t; }
