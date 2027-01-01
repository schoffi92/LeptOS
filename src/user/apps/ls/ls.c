/*
 * ls - list directories and files.
 *
 *   ls [-1aAdlhRrSt F] [path...]
 *
 *   -l  long form: mode, links-free owner, group, size, [date,] name
 *       (the modification date only where the filesystem keeps one:
 *       ext2 does, RatFS does not)
 *   -h  with -l: sizes as 1.5K, 20M, ...
 *   -a  also names that start with a dot (and . and ..); -A without . ..
 *   -d  a directory itself, not what is in it
 *   -R  the directories inside too        -1  one name per line
 *   -S  biggest first   -t  newest first  -r  the order reversed
 *   -F  a / after directories, @ after links, * after programs
 *
 * Names are sorted. On a terminal they come in columns, with -F's marks
 * for directories; into a pipe or a file, one per line and unmarked, for
 * the programs that read them. Files named on the command line come
 * first, then each directory, under a "name:" line when there is more
 * than one thing to show.
 */

#include <dirent.h>
#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "tool.h"

static int opt_l, opt_a, opt_A, opt_d, opt_R, opt_1, opt_S, opt_t, opt_r, opt_F, opt_h;
static int tty;
static int status;

struct entry {
    char *name;             /* as shown */
    char *path;             /* to stat and open */
    struct stat st;
    int ok;                 /* st is valid */
};

/* ---- one entry ---------------------------------------------------------- */

static void mode_str(mode_t m, char out[11])
{
    static const char bits[] = "rwxrwxrwx";
    out[0] = S_ISDIR(m) ? 'd' : S_ISLNK(m) ? 'l' : S_ISCHR(m) ? 'c' : S_ISBLK(m) ? 'b'
           : S_ISFIFO(m) ? 'p' : '-';
    for (int i = 0; i < 9; i++)
        out[1 + i] = (m & (0400 >> i)) ? bits[i] : '-';
    if (m & S_ISUID)
        out[3] = out[3] == 'x' ? 's' : 'S';
    if (m & S_ISGID)
        out[6] = out[6] == 'x' ? 's' : 'S';
    if (m & S_ISVTX)
        out[9] = out[9] == 'x' ? 't' : 'T';
    out[10] = '\0';
}

static char mark(const struct entry *e)
{
    if (!e->ok)
        return 0;
    if (S_ISDIR(e->st.st_mode))
        return '/';
    if (S_ISLNK(e->st.st_mode))
        return '@';
    if (opt_F && (e->st.st_mode & 0111))
        return '*';
    return 0;
}

/* -F's mark (on a terminal: the directory one without -F too). */
static char shown_mark(const struct entry *e)
{
    char m = mark(e);
    if (opt_F)
        return m;
    return tty && m == '/' ? m : 0;
}

static void human(char *buf, size_t n, unsigned long long v)
{
    const char *units = "KMGTP";
    if (v < 1024) {
        snprintf(buf, n, "%llu", v);
        return;
    }
    double d = (double)v;
    int u = -1;
    while (d >= 1024 && u < 4) {
        d /= 1024;
        u++;
    }
    if (d < 10)
        snprintf(buf, n, "%.1f%c", d, units[u]);
    else
        snprintf(buf, n, "%.0f%c", d, units[u]);
}

static void print_long(const struct entry *e)
{
    if (!e->ok) {
        printf("?????????? %s\n", e->name);
        return;
    }
    char m[11], size[32], date[24] = "", u[24], g[24];
    mode_str(e->st.st_mode, m);
    struct passwd *pw = getpwuid(e->st.st_uid);
    struct group *gr = getgrgid(e->st.st_gid);
    snprintf(u, sizeof u, "%s", pw ? pw->pw_name : "");
    if (!pw)
        snprintf(u, sizeof u, "%u", (unsigned)e->st.st_uid);
    snprintf(g, sizeof g, "%s", gr ? gr->gr_name : "");
    if (!gr)
        snprintf(g, sizeof g, "%u", (unsigned)e->st.st_gid);
    if (opt_h)
        human(size, sizeof size, (unsigned long long)e->st.st_size);
    else
        snprintf(size, sizeof size, "%llu", (unsigned long long)e->st.st_size);
    if (e->st.st_mtime) {
        time_t t = e->st.st_mtime;
        struct tm *tm = localtime(&t);
        if (tm)
            strftime(date, sizeof date, "%Y-%m-%d %H:%M ", tm);
    }
    printf("%s %-8s %-8s %8s %s%s", m, u, g, size, date, e->name);
    char mk = shown_mark(e);
    if (S_ISLNK(e->st.st_mode)) {
        char target[1024];
        ssize_t n = readlink(e->path, target, sizeof target - 1);
        if (n >= 0) {
            target[n] = '\0';
            printf(" -> %s", target);
        }
    } else if (mk) {
        putchar(mk);
    }
    putchar('\n');
}

/* ---- sorting and showing a list ------------------------------------------- */

static int by_order(const void *pa, const void *pb)
{
    const struct entry *a = pa, *b = pb;
    int r = 0;
    if (opt_S && a->ok && b->ok && a->st.st_size != b->st.st_size)
        r = a->st.st_size > b->st.st_size ? -1 : 1;
    else if (opt_t && a->ok && b->ok && a->st.st_mtime != b->st.st_mtime)
        r = a->st.st_mtime > b->st.st_mtime ? -1 : 1;
    else
        r = strcmp(a->name, b->name);
    return opt_r ? -r : r;
}

static int term_width(void)
{
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
        return ws.ws_col;
    return 80;
}

/* Cells a name takes (UTF-8: one per character). */
static size_t cells(const char *s)
{
    size_t n = 0;
    for (; *s; s++)
        n += ((unsigned char)*s & 0xC0) != 0x80;
    return n;
}

static void show(struct entry *v, size_t n)
{
    if (n)
        qsort(v, n, sizeof *v, by_order);
    if (opt_l) {
        for (size_t i = 0; i < n; i++)
            print_long(&v[i]);
        return;
    }
    if (!tty || opt_1) {
        for (size_t i = 0; i < n; i++) {
            char mk = shown_mark(&v[i]);
            printf("%s", v[i].name);
            if (mk)
                putchar(mk);
            putchar('\n');
        }
        return;
    }
    /* columns, filled downwards, as few rows as fit the window */
    size_t width = term_width(), widest = 0;
    for (size_t i = 0; i < n; i++) {
        size_t w = cells(v[i].name) + (shown_mark(&v[i]) != 0);
        if (w > widest)
            widest = w;
    }
    size_t col = widest + 2;
    size_t ncols = col ? width / col : 1;
    if (ncols < 1)
        ncols = 1;
    size_t rows = (n + ncols - 1) / ncols;
    for (size_t r = 0; r < rows; r++) {
        for (size_t c = 0; c < ncols; c++) {
            size_t i = c * rows + r;
            if (i >= n)
                break;
            char mk = shown_mark(&v[i]);
            size_t w = cells(v[i].name) + (mk != 0);
            printf("%s", v[i].name);
            if (mk)
                putchar(mk);
            if (c + 1 < ncols && (c + 1) * rows + r < n)
                printf("%*s", (int)(col - w), "");
        }
        putchar('\n');
    }
}

static void fill(struct entry *e, const char *name, const char *path)
{
    e->name = strdup(name);
    e->path = strdup(path);
    e->ok = lstat(path, &e->st) == 0;
}

static void free_list(struct entry *v, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        free(v[i].name);
        free(v[i].path);
    }
    free(v);
}

static char *join(const char *dir, const char *name)
{
    size_t n = strlen(dir) + strlen(name) + 2;
    char *p = tool_alloc(n);
    snprintf(p, n, "%s%s%s", dir, dir[0] && dir[strlen(dir) - 1] == '/' ? "" : "/", name);
    return p;
}

static void list_dir(const char *path, int header, int *first)
{
    DIR *d = opendir(path);
    if (!d) {
        fprintf(stderr, "ls: %s: %s\n", path, strerror(errno));
        status = 2;
        return;
    }
    struct entry *v = NULL;
    size_t n = 0;
    struct dirent *de;
    int saw_dot = 0, saw_dotdot = 0;
    while ((de = readdir(d)) != NULL) {
        const char *nm = de->d_name;
        int dots = !strcmp(nm, ".") || !strcmp(nm, "..");
        if (!strcmp(nm, "."))
            saw_dot = 1;
        if (!strcmp(nm, ".."))
            saw_dotdot = 1;
        if (nm[0] == '.' && !opt_a && !(opt_A && !dots))
            continue;
        v = tool_grow(v, (n + 1) * sizeof *v);
        char *p = join(path, nm);
        fill(&v[n++], nm, p);
        free(p);
    }
    closedir(d);
    /* -a: . and .. even where the filesystem does not list them */
    if (opt_a && !saw_dot) {
        v = tool_grow(v, (n + 1) * sizeof *v);
        fill(&v[n++], ".", path);
    }
    if (opt_a && !saw_dotdot) {
        v = tool_grow(v, (n + 1) * sizeof *v);
        char *p = join(path, "..");
        fill(&v[n++], "..", p);
        free(p);
    }
    if (header) {
        if (!*first)
            putchar('\n');
        printf("%s:\n", path);
    }
    *first = 0;
    show(v, n);
    if (opt_R)
        for (size_t i = 0; i < n; i++)
            if (v[i].ok && S_ISDIR(v[i].st.st_mode) && strcmp(v[i].name, ".") && strcmp(v[i].name, ".."))
                list_dir(v[i].path, 1, first);
    free_list(v, n);
}

int main(int argc, char **argv)
{
    tool_name = "ls";
    int c;
    while ((c = getopt(argc, argv, "1aAdlhRrStFC")) != -1) {
        switch (c) {
        case '1': opt_1 = 1; break;
        case 'a': opt_a = 1; break;
        case 'A': opt_A = 1; break;
        case 'd': opt_d = 1; break;
        case 'l': opt_l = 1; break;
        case 'h': opt_h = 1; break;
        case 'R': opt_R = 1; break;
        case 'r': opt_r = 1; break;
        case 'S': opt_S = 1; break;
        case 't': opt_t = 1; break;
        case 'F': opt_F = 1; break;
        case 'C': break;
        default:
            fprintf(stderr, "usage: ls [-1aAdlhRrStF] [path...]\n");
            return 2;
        }
    }
    tty = isatty(STDOUT_FILENO);

    static char *dot[] = { "." };
    char **args = optind < argc ? argv + optind : dot;
    int nargs = optind < argc ? argc - optind : 1;

    /* files (and -d's directories) first, together; then each directory */
    struct entry *files = NULL, *dirs = NULL;
    size_t nf = 0, nd = 0;
    for (int i = 0; i < nargs; i++) {
        struct entry e;
        fill(&e, args[i], args[i]);
        if (!e.ok) {
            fprintf(stderr, "ls: %s: %s\n", args[i], strerror(errno));
            status = 2;
            free(e.name);
            free(e.path);
            continue;
        }
        /* a link to a directory, named: the directory */
        struct stat target;
        int isdir = S_ISDIR(e.st.st_mode)
                 || (S_ISLNK(e.st.st_mode) && !opt_l && stat(args[i], &target) == 0 && S_ISDIR(target.st_mode));
        if (isdir && !opt_d) {
            dirs = tool_grow(dirs, (nd + 1) * sizeof *dirs);
            dirs[nd++] = e;
        } else {
            files = tool_grow(files, (nf + 1) * sizeof *files);
            files[nf++] = e;
        }
    }
    int first = 1;
    if (nf) {
        show(files, nf);
        first = 0;
    }
    if (nd)
        qsort(dirs, nd, sizeof *dirs, by_order);
    int headers = nf + nd > 1 || opt_R;
    for (size_t i = 0; i < nd; i++)
        list_dir(dirs[i].path, headers, &first);
    free_list(files, nf);
    free_list(dirs, nd);
    fflush(stdout);
    return status;
}
