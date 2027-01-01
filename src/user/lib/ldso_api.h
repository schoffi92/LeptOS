/*
 * ldso_api.h - what the dynamic loader offers a running program: the
 * functions behind <dlfcn.h> (posix/dlfcn.c).
 *
 * ld.so starts a dynamically linked program with a pointer to its
 * struct ldso_api in rdx (a static program finds 0 there); crt0_dyn hands
 * it to posix_start_dyn, which keeps it for dlopen and dlsym. The
 * functions run ld.so's own code, on the caller's stack, with ld.so's
 * data: its list of loaded objects, the same one it started the program
 * with.
 */
#ifndef LDSO_API_H
#define LDSO_API_H

#define LDSO_API_MAGIC   0x4C44534Fu     /* "LDSO" */
#define LDSO_API_VERSION 2      /* 2: tls_new, tls_free */

struct ldso_api {
    unsigned magic, version;
    /* Load a library (and what it needs), relocate it, run its
       constructors: its handle, or NULL with the reason for error().
       A name without a slash is looked for in /lib; one already loaded
       (by its name or its soname) is not loaded again. NULL: the program
       itself (dlsym through it searches everything). */
    void *(*open)(const char *file);
    /* A symbol's address: in everything loaded, the program first
       (handle NULL, or the program's), or in a library and those it
       needs. NULL if there is none. */
    void *(*sym)(void *handle, const char *name);
    /* The reason the last open or sym failed, or NULL; cleared by reading. */
    const char *(*error)(void);

    /* Version 2. Thread-local storage for a new thread (docs/threads.md):
       a fresh block for every module with thread-locals, holding their
       initial values, and its thread control block. Returns the thread
       pointer, to give the thread as its FS base; NULL if out of memory.
       tls_free gives a block back once its thread has ended. */
    void *(*tls_new)(void);
    void (*tls_free)(void *tp);
};

#endif
