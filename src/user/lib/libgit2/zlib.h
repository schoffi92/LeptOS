/*
 * libgit2 includes <zlib.h>; LeptOS's zlib is miniz, which provides the
 * zlib names (z_stream, inflate, deflate, crc32, ...) for exactly this.
 *
 * One difference matters. libgit2 calls inflate(..., Z_FINISH) on data
 * that may be only part of a compressed object (a pack arrives from the
 * network in pieces). For zlib, Z_FINISH on inflate is a hint: when the
 * input runs out it returns Z_BUF_ERROR and can be called again with more.
 * miniz takes MZ_FINISH literally: on the first call it decompresses in one
 * go and marks the stream failed if the input was incomplete, and on later
 * calls it treats "input ran out" as an error. MZ_SYNC_FLUSH means
 * "decompress what you can, more may come", which is what zlib does, so
 * inflate's Z_FINISH becomes that. (Deflate is not affected: libgit2 gives
 * it all of its input at once.)
 */
#ifndef LEPTOS_ZLIB_H
#define LEPTOS_ZLIB_H
#include "miniz.h"

static inline int leptos_inflate(mz_streamp stream, int flush)
{
    return mz_inflate(stream, flush == MZ_FINISH ? MZ_SYNC_FLUSH : flush);
}
#undef inflate
#define inflate leptos_inflate

#endif
