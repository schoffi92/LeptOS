/* pim_in.h - libpim's own. */
#pragma once

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "pim.h"

#define PRIVATE __attribute__((visibility("hidden")))

struct buf { char *s; size_t n, cap; int failed; };     /* grows; s ends with a 0 */
PRIVATE void put(struct buf *b, const char *s, size_t n);
PRIVATE void puts_(struct buf *b, const char *s);
PRIVATE void putf(struct buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
PRIVATE char *take(struct buf *b);      /* the text ("" for none); NULL: memory ran out */

/* ---- store.c */
PRIVATE int store_lock(const char *dir, const char *name, int wait);    /* a descriptor to close, -1 */
PRIVATE PimItem *store_append(PimStore *s, const char *href, const char *etag, const char *text, int flags);
PRIVATE void store_drop(PimStore *s, int i);
PRIVATE const char *item_uid(const PimItem *it);
PRIVATE void item_parse(PimItem *it, int kind);
