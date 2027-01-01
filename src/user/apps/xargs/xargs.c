/*
 * xargs - run a command with arguments read from standard input.
 *
 *   xargs [-0rt] [-n N] [-I rep] [-d c] [command [arg...]]
 *
 * The words of the input (separated by blanks and newlines; '...', "..."
 * and \ quote) are put after the command's own arguments, as many at a
 * time as fit, and the command run (echo without one).
 *
 *   -n N    at most N words per run
 *   -I rep  one run per input line, the line put where rep is in the arguments
 *   -0      the words are separated by NUL bytes (find -print0), no quoting
 *   -d c    the words are separated by c, no quoting
 *   -r      no run at all when there are no words (else the command runs once)
 *   -t      each command on standard error before it runs
 *
 * Exit status: 0; 123 if a run ended with 1-125; 124 if one ended with
 * 255 (no more are started); 126 the command cannot run; 127 not found.
 */

#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "argroom.h"
#include "tool.h"

static int opt_t, opt_r;
static int sep = -1;            /* -0/-d: the separator; -1: blanks with quoting */

/* Run argv and wait; its exit status, or 126/127. */
static int run(char **argv)
{
    if (opt_t) {
        for (int i = 0; argv[i]; i++)
            fprintf(stderr, "%s ", argv[i]);
        fputc('\n', stderr);
    }
    fflush(stdout);
    char path[600];
    if (tool_locate(argv[0], path, sizeof path)) {
        fprintf(stderr, "xargs: %s: command not found\n", argv[0]);
        return 127;
    }
    pid_t pid;
    int err = posix_spawn(&pid, path, NULL, NULL, argv, environ);
    if (err) {
        fprintf(stderr, "xargs: %s: %s\n", argv[0], strerror(err));
        return err == ENOENT ? 127 : 126;
    }
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR)
            return 126;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 125;
}

/* The next word of the input into w; 0 at the end. */
static int next_word(char **w, size_t *cap)
{
    size_t n = 0;
    int c, have = 0;
    if (sep >= 0) {
        while ((c = getchar()) != EOF && c != sep) {
            if (n + 2 > *cap)
                *w = tool_grow(*w, *cap = (*cap + 16) * 2);
            (*w)[n++] = (char)c;
            have = 1;
        }
        if (c == EOF && !have)
            return 0;
        if (!*w)                        /* an empty first item */
            *w = tool_grow(*w, *cap = 16);
        (*w)[n] = '\0';
        return 1;
    }
    while ((c = getchar()) == ' ' || c == '\t' || c == '\n')
        ;
    int quote = 0;
    for (; c != EOF; c = getchar()) {
        if (quote) {
            if (c == quote) {
                quote = 0;
                continue;
            }
            if (c == '\n') {
                fprintf(stderr, "xargs: unmatched %s quote\n", quote == '\'' ? "single" : "double");
                exit(1);
            }
        } else if (c == '\'' || c == '"') {
            quote = c;
            have = 1;
            continue;
        } else if (c == '\\') {
            c = getchar();
            if (c == EOF)
                break;
        } else if (c == ' ' || c == '\t' || c == '\n') {
            break;
        }
        if (n + 2 > *cap)
            *w = tool_grow(*w, *cap = (*cap + 16) * 2);
        (*w)[n++] = (char)c;
        have = 1;
    }
    if (quote) {
        fprintf(stderr, "xargs: unmatched %s quote\n", quote == '\'' ? "single" : "double");
        exit(1);
    }
    if (!have)
        return 0;
    if (!*w)
        *w = tool_grow(*w, *cap = 16);
    (*w)[n] = '\0';
    return 1;
}

/* s with every rep in it replaced by with. */
static char *replace(const char *s, const char *rep, const char *with)
{
    size_t rl = strlen(rep), wl = strlen(with), n = 0;
    for (const char *p = s; (p = strstr(p, rep)) != NULL; p += rl)
        n++;
    char *out = tool_alloc(strlen(s) + n * wl + 1), *o = out;
    for (const char *p = s;;) {
        const char *hit = rl ? strstr(p, rep) : NULL;
        if (!hit) {
            strcpy(o, p);
            break;
        }
        memcpy(o, p, (size_t)(hit - p));
        o += hit - p;
        memcpy(o, with, wl);
        o += wl;
        p = hit + rl;
    }
    return out;
}

static int status;

/* A run's exit status into ours; 1 if no more runs should start. */
static int account(int st)
{
    if (st == 255) {
        fprintf(stderr, "xargs: a command ended with 255: stopping\n");
        status = 124;
        return 1;
    }
    if (st == 126 || st == 127) {
        status = st;
        return 1;
    }
    if (st)
        status = 123;
    return 0;
}

int main(int argc, char **argv)
{
    tool_name = "xargs";
    long max_n = 0;
    const char *rep = NULL;
    int c;
    while ((c = getopt(argc, argv, "+0rtn:I:i::d:")) != -1) {
        switch (c) {
        case '0': sep = 0; break;
        case 'r': opt_r = 1; break;
        case 't': opt_t = 1; break;
        case 'n': max_n = tool_count(optarg, "number of arguments"); break;
        case 'I': rep = optarg; break;
        case 'i': rep = optarg ? optarg : "{}"; break;
        case 'd':
            if (optarg[0] == '\\' && optarg[1] == 'n')
                sep = '\n';
            else if (optarg[0] == '\\' && optarg[1] == 't')
                sep = '\t';
            else
                sep = (unsigned char)optarg[0];
            break;
        default:
            fprintf(stderr, "usage: xargs [-0rt] [-n N] [-I rep] [-d c] [command [arg...]]\n");
            return 1;
        }
    }
    static char *echo[] = { "echo", NULL };
    char **cmd = optind < argc ? argv + optind : echo;
    int ncmd = optind < argc ? argc - optind : 1;

    char *word = NULL;
    size_t cap = 0;
    if (rep) {
        /* one run per line (blanks before it dropped), or with -0 and -d per
           item, just as it is: it replaces rep */
        char *line = NULL;
        size_t lcap = 0;
        ssize_t r;
        for (;;) {
            char *l;
            if (sep >= 0) {
                if (!next_word(&word, &cap))
                    break;
                l = word;
            } else {
                if ((r = tool_getline(&line, &lcap, stdin)) < 0)
                    break;
                if (r && line[r - 1] == '\n')
                    line[--r] = '\0';
                l = line;
                while (*l == ' ' || *l == '\t')
                    l++;
                if (!*l)
                    continue;
            }
            char **av = tool_alloc(sizeof *av * (size_t)(ncmd + 1));
            for (int i = 0; i < ncmd; i++)
                av[i] = replace(cmd[i], rep, l);
            av[ncmd] = NULL;
            int stop = account(run(av));
            for (int i = 0; i < ncmd; i++)
                free(av[i]);
            free(av);
            if (stop)
                break;
        }
        free(line);
        free(word);
        return status;
    }

    const size_t bytes = arg_room(cmd, ncmd);
    long words = arg_words(ncmd);
    if (max_n && max_n < words)
        words = max_n;
    char **av = tool_alloc(sizeof *av * (size_t)(ncmd + words + 1));
    int more = 1, runs = 0, held = 0;   /* held: word is one the last run had no room for */
    while (more) {
        int n = 0;
        size_t chars = 0;
        for (int i = 0; i < ncmd; i++)
            av[n++] = cmd[i];
        while (n - ncmd < words) {
            if (!held && !next_word(&word, &cap)) {
                more = 0;
                break;
            }
            size_t len = strlen(word) + 1;
            held = n > ncmd && chars + len > bytes;
            if (held)
                break;
            av[n++] = strdup(word);
            chars += len;
        }
        av[n] = NULL;
        if (n == ncmd && (runs || opt_r))
            break;              /* no words (left): nothing to run */
        runs++;
        int stop = account(run(av));
        for (int i = ncmd; i < n; i++)
            free(av[i]);
        if (stop)
            break;
    }
    free(av);
    free(word);
    return status;
}
