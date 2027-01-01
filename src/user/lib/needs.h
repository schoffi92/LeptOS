/*
 * needs - a manifest's "needs": the shared libraries an app needs in /lib,
 * which library packs put there (docs/manifest.md, "needs"):
 *
 *   "needs": [ { "lib": "libfoo.so.1", "min": "1.2" }, "libbar.so.2",
 *              { "lib": "lua/vec.so" } ]
 *
 * "lib" is a path under /lib. "min", if given, is the oldest release that
 * will do: it is compared with the release in the library's file name
 * (/lib/libfoo.so.1.4.0 is 1.4.0, as /lib keeps every library), so a
 * library with no release in a file name meets no "min".
 *
 * pkg install checks them (and refuses an app whose library pack is not
 * installed), pkg remove refuses to take away a library an installed pack
 * needs, and applaunch and svcd check them before they start an app.
 * Native programs and POSIX apps both use this file.
 */
#ifndef NEEDS_H
#define NEEDS_H

#include <stddef.h>

#define NEED_LIB_MAX 96
#define NEED_VERSION_MAX 24
#define NEEDS_MAX 16

struct need {
    char lib[NEED_LIB_MAX];             /* under /lib: libfoo.so.1, lua/vec.so */
    char min[NEED_VERSION_MAX];         /* "" if any release will do */
};

/* The manifest's "needs" (manifest: its text, 0-terminated) into out[0..max):
   their number (0 for none, or no "needs"), -1 if it is not a list of
   strings and { "lib": ..., "min": ... } objects, or a "lib" is not a plain
   path under /lib (no "..", no leading /). */
int needs_parse(const char *manifest, struct need *out, int max);

/* Is the need met? NEED_MET; NEED_MISSING (no /lib/<lib>); NEED_OLD (its
   release, in have, is older than min, or "" if no file name says it). */
enum { NEED_MET, NEED_MISSING, NEED_OLD };
int need_check(const struct need *n, char *have, size_t cap);

/* Compare releases "1.2.10" and "1.10": <0, 0, >0 (missing parts are 0). */
int needs_version_cmp(const char *a, const char *b);

/* The first unmet need of the manifest: its index, with *why NEED_MISSING
   or NEED_OLD and have filled as need_check does; -1 if all are met, -2 if
   "needs" is malformed. out gets the parsed needs (NEEDS_MAX of them). */
int needs_first_unmet(const char *manifest, struct need out[NEEDS_MAX], int *why, char *have,
                      size_t cap);

#endif
