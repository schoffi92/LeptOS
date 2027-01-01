/*
 * unz.h - reading a compressed file as a plain stream, whatever packed it.
 *
 * unz_open looks at the first bytes: gzip (zlib), bzip2 (libbz2) and xz
 * (XZ Embedded) are expanded; anything else is passed through as it is.
 * tar, bzip2 and xz read with it. Files made of several compressed streams
 * one after another are read to the end.
 *
 * zw_* is the way out: gzip or bzip2 (there is no xz compressor here).
 */

#ifndef UNZ_H
#define UNZ_H

#include <stddef.h>
#include <sys/types.h>

enum unz_kind { UNZ_PLAIN, UNZ_GZIP, UNZ_BZIP2, UNZ_XZ };

struct unz;

/* A reader on fd (which stays the caller's to close); NULL: no memory, or
   the first read failed (errno). */
struct unz *unz_open(int fd);
enum unz_kind unz_kind(const struct unz *u);

/* Up to n bytes: fewer only at the end, 0 after it, -1 on an error, which
   unz_error describes. */
ssize_t unz_read(struct unz *u, void *buf, size_t n);
const char *unz_error(const struct unz *u);
void unz_close(struct unz *u);

struct zw;

/* A writer on fd; level 1-9. NULL: no memory, or kind cannot be written. */
struct zw *zw_open(int fd, enum unz_kind kind, int level);
int zw_write(struct zw *w, const void *buf, size_t n);  /* 0, or -1 (errno) */
int zw_close(struct zw *w);     /* writes what is left; fd stays open */

#endif
