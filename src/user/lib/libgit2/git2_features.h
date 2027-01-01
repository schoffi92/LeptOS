/*
 * libgit2's build configuration for LeptOS.
 *
 * Upstream, CMake writes this file (src/util/git2_features.h.in) after
 * testing what the system has. LeptOS has no CMake, so it is written by
 * hand: a choice for each switch, and why.
 */
#ifndef INCLUDE_features_h__
#define INCLUDE_features_h__

#define GIT_ARCH_64 1

/* No pthreads: libgit2 is used from one thread. */
/* #undef GIT_THREADS */

/* Our struct stat has no nanosecond times: whole seconds, as old git.
   (The index then re-reads files changed in the same second as it.) */
/* #undef GIT_USE_NSEC */

/* Regular expressions (config --get-regexp, diff function names,
   revparse ":/text"): newlib has <regex.h> but no regcomp, so the PCRE2
   that libgit2 bundles (deps/pcre2). */
#define GIT_REGEX_BUILTIN 1

/* No GIT_QSORT_*: libgit2's own sort (newlib's qsort_r changes its
   argument order with the feature macros; not worth the doubt). */

/* No SSH (it would need ssh(1) and fork, or libssh2), no NTLM or
   Kerberos. Remotes are https://, git:// or a local path. */

/* HTTPS with no built-in TLS backend: apps/git/stream.c registers one
   (git_stream_register) over lib/tls.c, which checks certificates
   against /etc/ssl/certs. libgit2's own Mbed TLS stream is written for
   Mbed TLS 2/3, not 4. */
#define GIT_HTTPS 1

/* HTTP parsing: llhttp, bundled (deps/llhttp). */
#define GIT_HTTPPARSER_BUILTIN 1

/* SHA-1 with collision detection (what git itself uses), and SHA-256:
   both bundled, no crypto library needed. */
#define GIT_SHA1_COLLISIONDETECT 1
#define GIT_SHA256_BUILTIN 1

/* zlib: "the system's" -- miniz, through lib/libgit2/zlib.h. */
#define GIT_COMPRESSION_ZLIB 1

/* Random numbers (temporary file names, the packfile hash seed):
   getentropy, from the kernel's generator. */
#define GIT_RAND_GETENTROPY 1

/* Waiting on sockets with a timeout: poll. */
#define GIT_IO_POLL 1

/* Our mmap maps memory, not files. libgit2 maps files only to read them
   (it writes packs with pwrite), and NO_MMAP is its supported way without:
   a "mapping" is read into malloc'd memory. apps/git keeps those windows
   small (GIT_OPT_SET_MWINDOW_SIZE). */
#define NO_MMAP 1

#endif
