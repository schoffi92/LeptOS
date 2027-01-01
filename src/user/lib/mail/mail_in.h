/* mail_in.h - libmail's own. */
#pragma once

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "mail.h"

#define PRIVATE __attribute__((visibility("hidden")))

struct buf { char *s; size_t n, cap; int failed; };     /* grows; s ends with a 0 */
PRIVATE void put(struct buf *b, const char *s, size_t n);
PRIVATE void puts_(struct buf *b, const char *s);
PRIVATE void putf(struct buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
PRIVATE void put_rune(struct buf *b, uint32_t c);
PRIVATE char *take(struct buf *b);      /* the text ("" for none); NULL: memory ran out */

PRIVATE void unbase64(struct buf *out, const char *s, size_t n);
PRIVATE void unquote(struct buf *out, const char *s, size_t n, int header);     /* quoted-printable; header: _ is a space */
PRIVATE void base64(struct buf *out, const char *s, size_t n, int wrap);
/* A header with addresses, decoded: a name that says "Lee, Ann" gets quotes,
   so that it stays one name. NULL: no memory. */
PRIVATE char *decode_list(const char *raw);
PRIVATE void whole_letters(char *s);    /* cut in the middle of a letter: without its beginning */
PRIVATE time_t parse_date(const char *s);
PRIVATE time_t utc(int y, int mo, int d, int h, int mi, int s);
/* The header `name` among s..: a copy with its folds undone, not decoded; NULL. */
PRIVATE char *raw_header(const char *s, size_t n, const char *name);

/* ---- cjk.c: two-byte character sets */
PRIVATE extern const unsigned short cjk_jis[94][94], cjk_gbk[126][191], cjk_big5[126][191], cjk_korean[126][191];

/* ---- net.c: a connection, by lines */
struct net;
PRIVATE struct net *net_open(const MailServer *s, int tls_now, char *why, size_t n);
PRIVATE int  net_tls(struct net *c, const char *host, char *why, size_t n);
PRIVATE void net_close(struct net *c);
PRIVATE int  net_write(struct net *c, const char *s, size_t n);
PRIVATE long net_line(struct net *c, struct buf *out);  /* without its end; -1: gone, -2: too long */
PRIVATE int  net_read(struct net *c, char *to, size_t n);
PRIVATE int  net_wait(struct net *c, int ms, int wake);  /* 1: there is something to read, 2: woken */
PRIVATE void net_patience(struct net *c, int seconds);  /* how long an answer may take from now on */
PRIVATE void net_abort(struct net *c);  /* from another thread: its reading and writing end */
