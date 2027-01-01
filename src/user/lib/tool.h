/*
 * tool.h - small helpers the text tools share (grep, sed, sort, ...).
 *
 * Header only: each tool is one program of its own, and these are a few
 * lines each. They also build on Linux, where the tools are checked
 * against GNU's (docs/commands.md).
 */

#ifndef TOOL_H
#define TOOL_H

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* The program's name, for messages: set it first thing in main. */
static const char *tool_name = "tool";

/* One line, its '\n' kept, into *line (grown as needed); -1 at the end.
   newlib has getline under the name __getline only. */
static inline ssize_t tool_getline(char **line, size_t *cap, FILE *f)
{
#ifdef __NEWLIB__
    return __getline(line, cap, f);
#else
    return getline(line, cap, f);
#endif
}

/* As tool_open, without a message: errno says why it is NULL. */
static inline FILE *tool_open_quiet(const char *path)
{
    if (!strcmp(path, "-"))
        return stdin;
    FILE *f = fopen(path, "r");
    struct stat st;
    if (f && fstat(fileno(f), &st) == 0 && S_ISDIR(st.st_mode)) {
        fclose(f);
        errno = EISDIR;
        return NULL;
    }
    return f;
}

/* A file to read, "-" for standard input; NULL (and a message) if it
   cannot be opened. */
static inline FILE *tool_open(const char *path)
{
    FILE *f = tool_open_quiet(path);
    if (!f)
        fprintf(stderr, "%s: %s: %s\n", tool_name, path, strerror(errno));
    return f;
}

/* A file could not be read to its end: tool_end makes that the status. */
static int tool_failed;

/* The end of reading f; -1 (and a message) if it was cut short by an
   error, which looks like the end of the file to getc and getline. */
static inline int tool_close(FILE *f)
{
    int bad = f && ferror(f);
    if (bad) {
        fprintf(stderr, "%s: a file could not be read to its end\n", tool_name);
        tool_failed = 1;
    }
    if (f == stdin)
        clearerr(stdin);
    else if (f)
        fclose(f);
    return bad ? -1 : 0;
}

/* The program's exit status, once everything is written: 'trouble' if it
   was not (a full disk) or an input was cut short, and status is less. */
static inline int tool_end(int status, int trouble)
{
    int bad = tool_failed;
    if (fflush(stdout) != 0 || ferror(stdout)) {
        fprintf(stderr, "%s: write error: %s\n", tool_name, strerror(errno));
        bad = 1;
    }
    return bad && status < trouble ? trouble : status;
}

/* Is fd the regular file standard output goes to (cat f >> f)? Reading
   on would never end. */
static inline int tool_is_output(int fd)
{
    struct stat in, out;
    return fstat(fd, &in) == 0 && fstat(STDOUT_FILENO, &out) == 0 && S_ISREG(in.st_mode) &&
           in.st_dev == out.st_dev && in.st_ino == out.st_ino && in.st_size > 0;
}

/* A new version of the file path, written beside it: NULL (and a
   message), or the open file and its name in *tmp (malloc'd). Then
   tool_replace puts it in path's place. */
static inline FILE *tool_rewrite(const char *path, char **tmp)
{
    size_t n = strlen(path) + 8;
    char *t = malloc(n);
    int fd = -1;
    if (t) {
        snprintf(t, n, "%s.XXXXXX", path);
        fd = mkstemp(t);
    }
    FILE *f = fd >= 0 ? fdopen(fd, "w") : NULL;
    if (!f) {
        fprintf(stderr, "%s: cannot write a new %s: %s\n", tool_name, path, strerror(errno));
        if (fd >= 0) {
            close(fd);
            unlink(t);
        }
        free(t);
        return NULL;
    }
    *tmp = t;
    return f;
}

/* f, all written, becomes path, with st's owner and mode (the old
   file's); the old one stays if anything went wrong (-1, and a message).
   keep: the old one gets this name (NULL: none). */
static inline int tool_replace(FILE *f, char *tmp, const char *path, const struct stat *st,
                               const char *keep)
{
    int bad = fflush(f) != 0 || ferror(f), err = errno;
    if (fclose(f) != 0 && !bad)
        bad = 1, err = errno;
    if (!bad) {
        int given = chown(tmp, st->st_uid, st->st_gid);
        (void)given;                    /* only root can give a file away */
        chmod(tmp, st->st_mode & 07777);
        if ((keep && rename(path, keep) != 0) || rename(tmp, path) != 0)
            bad = 1, err = errno;
    }
    if (bad) {
        fprintf(stderr, "%s: %s: %s; it is left as it was\n", tool_name, path, strerror(err));
        unlink(tmp);
    }
    free(tmp);
    return bad ? -1 : 0;
}

/* A count from the command line: digits only, else a message and exit 2. */
static inline long tool_count(const char *s, const char *what)
{
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (!*s || *end || errno || v < 0) {
        fprintf(stderr, "%s: %s: not a valid %s\n", tool_name, s, what);
        exit(2);
    }
    return v;
}

static inline void *tool_alloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "%s: out of memory\n", tool_name);
        exit(2);
    }
    return p;
}

static inline void *tool_grow(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p) {
        fprintf(stderr, "%s: out of memory\n", tool_name);
        exit(2);
    }
    return p;
}

/* The program a command name means: a path as it is, else the first
   regular file in $PATH (/bin without one), else a pack's command
   /apps/NAME/bin/NAME - as sh finds it. 0, or ENOENT. */
static inline int tool_locate(const char *name, char *out, size_t size)
{
    struct stat st;
    if (strchr(name, '/')) {
        snprintf(out, size, "%s", name);
        return 0;
    }
    const char *path = getenv("PATH");
    if (!path || !*path)
        path = "/bin";
    for (;;) {
        const char *colon = strchr(path, ':');
        size_t dl = colon ? (size_t)(colon - path) : strlen(path);
        snprintf(out, size, "%.*s/%s", (int)(dl ? dl : 1), dl ? path : ".", name);
        if (stat(out, &st) == 0 && S_ISREG(st.st_mode))
            return 0;
        if (!colon)
            break;
        path = colon + 1;
    }
    snprintf(out, size, "/apps/%s/bin/%s", name, name);
    if (stat(out, &st) == 0 && S_ISREG(st.st_mode))
        return 0;
    return ENOENT;
}

#endif
