/*
 * fileops.h - copying, moving and deleting for Files: whole trees, between
 * file systems too. Every call returns 0 (or more), or a negative RAT_E*
 * code: the first thing that went wrong.
 */
#ifndef FILEOPS_H
#define FILEOPS_H

#include <stddef.h>
#include <stdint.h>

/* dir/name in out; RAT_ENAMETOOLONG, never a path cut short: half a path
   can be the name of something else. */
int64_t fileops_join(const char *dir, const char *name, char *out, size_t sz);
const char *fileops_base(const char *path);     /* "/a/b" -> "b" */

/* A path in dir that nothing has: name, or with -copy, -copy2, ... (before
   the extension: "notes-copy.txt"; a folder's name has none). */
int64_t fileops_free_name(const char *dir, const char *name, int is_dir, char *out, size_t sz);

/* Copy a file or a folder with all in it; a symbolic link is copied as one.
   What could not be copied is left out, the rest is there. */
int64_t fileops_copy(const char *src, const char *dst);
/* Move: a rename, or to another file system a copy and then the deletion of
   the original, if all of it was copied (else the copy is taken away again
   and the original stays). dst must be free (fileops_free_name). A place
   where a volume is mounted, or a folder with one in it: RAT_EBUSY. */
int64_t fileops_move(const char *src, const char *dst);
int64_t fileops_remove(const char *path);       /* for good */

/* 1 when dir is src itself or somewhere inside it. */
int fileops_inside(const char *dir, const char *src);

/* What went wrong, in the user's language. */
const char *fileops_error(int64_t err);

#endif
