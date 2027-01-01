/*
 * sh: the interactive line (see sh.h).
 *
 * While a command is typed the terminal is in raw mode: no echo, no line
 * discipline, every key comes here as it is pressed (arrows as ESC [ A
 * and the like, Ctrl-C as byte 3). We keep the line and draw it again
 * after every change: back to where the prompt starts, clear, write the
 * prompt and the line, put the cursor where it belongs. A line longer
 * than the window wraps; the drawing counts the rows it takes. Before a
 * command runs, the terminal goes back to the mode it was in when the
 * shell started, which is what programs expect.
 *
 *   Left Right Home End, Ctrl-B Ctrl-F Ctrl-A Ctrl-E    move
 *   Backspace, Delete, Ctrl-D (on a character)           delete one
 *   Ctrl-U Ctrl-K Ctrl-W                                 to the start, to the end, a word back
 *   Up Down, Ctrl-P Ctrl-N                               history (~/.sh_history)
 *   Tab                                                  complete a command or a path
 *   Ctrl-L                                               clear the screen
 *   Ctrl-C                                               drop the line (and the command it continues)
 *   Ctrl-D on an empty line                              end of input
 *
 * Text is UTF-8; one character is one cell (no wide characters here).
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include "sh.h"

#define HISTORY_MAX 500

static char *history[HISTORY_MAX];
static int nhistory;
static struct termios cooked;           /* the mode the shell started in */
static int have_cooked;

/* ---- output -------------------------------------------------------------- */

static void out(const char *s, size_t n)
{
    while (n) {
        ssize_t w = write(STDOUT_FILENO, s, n);
        if (w <= 0)
            return;
        s += w;
        n -= (size_t)w;
    }
}

/* Cells a text takes: UTF-8 continuation bytes and escape sequences
   (ESC [ ... letter, the prompt's colours) take none. */
static size_t cells(const char *s, size_t n)
{
    size_t w = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0x1B) {
            if (i + 1 < n && s[i + 1] == '[') {
                i += 2;
                while (i < n && !(s[i] >= 0x40 && s[i] <= 0x7E))
                    i++;
            }
            continue;
        }
        if ((c & 0xC0) == 0x80 || c < 0x20)
            continue;
        w++;
    }
    return w;
}

/* ---- the line being edited ------------------------------------------------ */

struct edit {
    const char *prompt;
    size_t plen;            /* the prompt's cells */
    struct sbuf buf;        /* the line, UTF-8 */
    size_t pos;             /* the cursor: a byte offset in buf */
    int cols;               /* the window's width */
    int rows;               /* rows the last drawing took */
    int crow;               /* the cursor's row in it */
};

static int window_cols(void)
{
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
        return ws.ws_col;
    return 80;
}

/* Draw the prompt and the line again (see the top of the file). */
static void refresh(struct edit *e)
{
    struct sbuf o = { 0 };
    int cols = e->cols;
    /* down to the last row of the old drawing, then up, clearing each */
    if (e->rows - 1 - e->crow > 0)
        sb_printf(&o, "\x1b[%dB", e->rows - 1 - e->crow);
    for (int r = 0; r < e->rows - 1; r++)
        sb_adds(&o, "\r\x1b[K\x1b[A");
    sb_adds(&o, "\r\x1b[K");
    sb_adds(&o, e->prompt);
    sb_addn(&o, sb_str(&e->buf), e->buf.len);

    size_t total = e->plen + cells(sb_str(&e->buf), e->buf.len);
    size_t at = e->plen + cells(sb_str(&e->buf), e->pos);
    int rows = (int)((total + (size_t)cols - 1) / (size_t)cols);
    if (rows == 0)
        rows = 1;
    if (e->pos == e->buf.len && total > 0 && total % (size_t)cols == 0) {
        sb_adds(&o, "\n\r");            /* the cursor goes on to a new row */
        rows++;
    }
    int end_row = rows - 1;
    int want_row = (int)(at / (size_t)cols);
    if (end_row > want_row)
        sb_printf(&o, "\x1b[%dA", end_row - want_row);
    sb_addc(&o, '\r');
    if (at % (size_t)cols)
        sb_printf(&o, "\x1b[%dC", (int)(at % (size_t)cols));
    e->rows = rows;
    e->crow = want_row;
    out(sb_str(&o), o.len);
    sb_free(&o);
}

static void insert(struct edit *e, const char *s, size_t n)
{
    struct sbuf b = { 0 };
    sb_addn(&b, sb_str(&e->buf), e->pos);
    sb_addn(&b, s, n);
    sb_addn(&b, sb_str(&e->buf) + e->pos, e->buf.len - e->pos);
    sb_free(&e->buf);
    e->buf = b;
    e->pos += n;
}

static void cut(struct edit *e, size_t from, size_t to)
{
    if (to <= from)
        return;
    memmove(e->buf.s + from, e->buf.s + to, e->buf.len - to + 1);
    e->buf.len -= to - from;
    if (e->pos > to)
        e->pos -= to - from;
    else if (e->pos > from)
        e->pos = from;
}

static void set_text(struct edit *e, const char *s)
{
    e->buf.len = 0;
    sb_adds(&e->buf, s);
    if (!e->buf.s)
        sb_adds(&e->buf, "");
    e->pos = e->buf.len;
}

/* One character back or forward from i (UTF-8 aware). */
static size_t prev_char(struct edit *e, size_t i)
{
    while (i > 0 && ((unsigned char)e->buf.s[--i] & 0xC0) == 0x80)
        ;
    return i;
}

static size_t next_char(struct edit *e, size_t i)
{
    if (i < e->buf.len)
        i++;
    while (i < e->buf.len && ((unsigned char)e->buf.s[i] & 0xC0) == 0x80)
        i++;
    return i;
}

/* ---- history --------------------------------------------------------------- */

static char *history_path(void)
{
    const char *home = var_get("HOME");
    if (!home || !*home)
        return NULL;
    struct sbuf p = { 0 };
    sb_adds(&p, home);
    sb_adds(&p, "/.sh_history");
    return sb_take(&p);
}

static void remember(const char *line)
{
    if (nhistory == HISTORY_MAX) {
        free(history[0]);
        memmove(history, history + 1, (HISTORY_MAX - 1) * sizeof *history);
        nhistory--;
    }
    history[nhistory++] = xstrdup(line);
}

/* At start: the last HISTORY_MAX lines of ~/.sh_history (and the file cut
   down to them once it has grown to twice that). */
void line_history_load(void)
{
    char *path = history_path();
    if (!path)
        return;
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        free(path);
        return;
    }
    struct sbuf text = { 0 };
    char buf[4096];
    ssize_t r;
    while ((r = read(fd, buf, sizeof buf)) > 0)
        sb_addn(&text, buf, (size_t)r);
    close(fd);
    int lines = 0;
    char *s = text.s;
    while (s && *s) {
        char *nl = strchr(s, '\n');
        if (nl)
            *nl = '\0';
        if (*s)
            remember(s), lines++;
        if (!nl)
            break;
        s = nl + 1;
    }
    if (lines >= 2 * HISTORY_MAX) {
        fd = open(path, O_WRONLY | O_TRUNC);
        for (int i = 0; fd >= 0 && i < nhistory; i++)
            if (write(fd, history[i], strlen(history[i])) < 0 || write(fd, "\n", 1) < 0)
                break;
        if (fd >= 0)
            close(fd);
    }
    sb_free(&text);
    free(path);
}

/* A line typed: kept (not blank, not the same as the one before), and
   added to the file at once, so that it survives the window closing. */
static void history_add(const char *line)
{
    if (!line[strspn(line, " \t")])
        return;
    if (nhistory && !strcmp(history[nhistory - 1], line))
        return;
    remember(line);
    char *path = history_path();
    if (!path)
        return;
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd >= 0) {
        if (write(fd, line, strlen(line)) >= 0)
            (void)!write(fd, "\n", 1);
        close(fd);
    }
    free(path);
}

/* ---- completion ---------------------------------------------------------- */

static int by_string(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void add_match(struct strlist *m, const char *name, const char *prefix, const char *suffix)
{
    if (strncmp(name, prefix, strlen(prefix)))
        return;
    struct sbuf b = { 0 };
    sb_adds(&b, name);
    sb_adds(&b, suffix);
    for (int i = 0; i < m->n; i++)
        if (!strcmp(m->v[i], b.s)) {
            sb_free(&b);
            return;
        }
    sl_add(m, sb_take(&b));
}

/* Commands starting with prefix: built-ins, functions, programs in
   $PATH, packs' commands. */
static void complete_command(const char *prefix, struct strlist *m)
{
    static const char *const words[] = { "if", "then", "else", "elif", "fi", "while", "until",
                                         "for", "do", "done", "case", "esac" };
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
        add_match(m, words[i], prefix, " ");
    const char *b[] = { ":", "true", "false", "cd", "pwd", "exit", "echo", "printf", "export", "local",
                        "unset", "set", "shift", "break", "continue", "return", ".", "source",
                        "eval", "read", "test", "umask", "type", "command", "getopts", "exec",
                        "jobs", "wait", "help" };
    for (size_t i = 0; i < sizeof b / sizeof b[0]; i++)
        add_match(m, b[i], prefix, " ");
    const char *path = var_get("PATH");
    struct sbuf dirs = { 0 };
    sb_adds(&dirs, path && *path ? path : "/bin");
    for (char *d = dirs.s, *next; d; d = next) {
        next = strchr(d, ':');
        if (next)
            *next++ = '\0';
        DIR *dir = opendir(*d ? d : ".");
        struct dirent *de;
        while (dir && (de = readdir(dir)) != NULL)
            if (de->d_name[0] != '.')
                add_match(m, de->d_name, prefix, " ");
        if (dir)
            closedir(dir);
    }
    sb_free(&dirs);
    DIR *apps = opendir("/apps");
    struct dirent *de;
    while (apps && (de = readdir(apps)) != NULL) {
        if (de->d_name[0] == '.' || strncmp(de->d_name, prefix, strlen(prefix)))
            continue;
        char p[600];
        struct stat st;
        snprintf(p, sizeof p, "/apps/%s/bin/%s", de->d_name, de->d_name);
        if (stat(p, &st) == 0 && S_ISREG(st.st_mode))
            add_match(m, de->d_name, prefix, " ");
    }
    if (apps)
        closedir(apps);
}

/* Paths starting with word (a directory part, then a name's start): the
   whole word each, a '/' after a directory. */
static void complete_path(const char *word, struct strlist *m)
{
    const char *slash = strrchr(word, '/');
    struct sbuf dir = { 0 }, shown = { 0 };
    const char *base = word;
    if (slash) {
        sb_addn(&shown, word, (size_t)(slash - word) + 1);
        base = slash + 1;
        if (word[0] == '~' && (word[1] == '/' || word + 1 == slash)) {
            const char *home = var_get("HOME");
            sb_adds(&dir, home ? home : "");
            sb_addn(&dir, word + 1, (size_t)(slash - word));
        } else {
            sb_addn(&dir, word, (size_t)(slash - word) + 1);
        }
    } else {
        sb_adds(&dir, ".");
    }
    DIR *d = opendir(sb_str(&dir));
    struct dirent *de;
    while (d && (de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        if (de->d_name[0] == '.' && base[0] != '.')
            continue;                   /* hidden, unless asked for */
        if (strncmp(de->d_name, base, strlen(base)))
            continue;
        struct sbuf full = { 0 }, item = { 0 };
        sb_adds(&full, sb_str(&dir));
        if (full.len && full.s[full.len - 1] != '/')
            sb_addc(&full, '/');
        sb_adds(&full, de->d_name);
        struct stat st;
        int isdir = stat(full.s, &st) == 0 && S_ISDIR(st.st_mode);
        sb_adds(&item, sb_str(&shown));
        sb_adds(&item, de->d_name);
        add_match(m, item.s, "", isdir ? "/" : " ");
        sb_free(&full);
        sb_free(&item);
    }
    if (d)
        closedir(d);
    sb_free(&dir);
    sb_free(&shown);
}

/* A match as it goes into the line: spaces and the like escaped. */
static void escaped(struct sbuf *b, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (strchr(" \t'\"\\$&;|<>()*?[]#`", s[i]) && !(i == n - 1 && s[i] == ' '))
            sb_addc(b, '\\');
        sb_addc(b, s[i]);
    }
}

/* Show the matches in columns under the line, then draw it again. */
static void list_matches(struct edit *e, struct strlist *m)
{
    size_t width = 0;
    for (int i = 0; i < m->n; i++) {
        size_t w = cells(m->v[i], strlen(m->v[i]));
        if (w > width)
            width = w;
    }
    width += 2;
    int per_row = (int)((size_t)e->cols / width);
    if (per_row < 1)
        per_row = 1;
    struct sbuf o = { 0 };
    /* below the drawing */
    if (e->rows - 1 - e->crow > 0)
        sb_printf(&o, "\x1b[%dB", e->rows - 1 - e->crow);
    sb_adds(&o, "\r\n");
    for (int i = 0; i < m->n; i++) {
        size_t len = strlen(m->v[i]);
        if (len && m->v[i][len - 1] == ' ')
            len--;                      /* the space a completion would add */
        sb_addn(&o, m->v[i], len);
        if ((i + 1) % per_row == 0 || i == m->n - 1)
            sb_adds(&o, "\r\n");
        else
            for (size_t k = cells(m->v[i], len); k < width; k++)
                sb_addc(&o, ' ');
    }
    out(sb_str(&o), o.len);
    sb_free(&o);
    e->rows = 1;                        /* a fresh drawing under the list */
    e->crow = 0;
    refresh(e);
}

static void complete(struct edit *e, int tabs)
{
    /* the word before the cursor (backslash-escaped characters belong to it) */
    const char *s = sb_str(&e->buf);
    size_t start = e->pos;
    while (start > 0) {
        char c = s[start - 1];
        if (strchr(" \t;|&<>(", c) && !(start >= 2 && s[start - 2] == '\\'))
            break;
        start--;
    }
    struct sbuf word = { 0 };
    for (size_t i = start; i < e->pos; i++) {
        if (s[i] == '\\' && i + 1 < e->pos)
            i++;
        sb_addc(&word, s[i]);
    }
    size_t before = start;
    while (before > 0 && (s[before - 1] == ' ' || s[before - 1] == '\t'))
        before--;
    int command = (before == 0 || strchr(";|&(", s[before - 1])) && !strchr(sb_str(&word), '/');

    struct strlist m = { 0 };
    if (command)
        complete_command(sb_str(&word), &m);
    else
        complete_path(sb_str(&word), &m);
    if (m.n == 0) {
        out("\a", 1);
    } else {
        qsort(m.v, (size_t)m.n, sizeof *m.v, by_string);
        /* how far all of them agree */
        size_t common = strlen(m.v[0]);
        for (int i = 1; i < m.n; i++) {
            size_t k = 0;
            while (k < common && m.v[i][k] == m.v[0][k])
                k++;
            common = k;
        }
        if (m.n > 1 && common > 0 && m.v[0][common - 1] == ' ')
            common--;
        if (common > word.len) {
            struct sbuf add = { 0 };
            escaped(&add, m.v[0] + word.len, common - word.len);
            /* the word as typed is replaced by its escaped completion */
            struct sbuf typed = { 0 };
            escaped(&typed, sb_str(&word), word.len);
            cut(e, start, e->pos);
            insert(e, typed.s ? typed.s : "", typed.len);
            insert(e, add.s ? add.s : "", add.len);
            sb_free(&add);
            sb_free(&typed);
            refresh(e);
        } else if (m.n > 1) {
            if (tabs > 1 || m.n <= 1)
                list_matches(e, &m);
            else
                out("\a", 1);           /* a second Tab lists them */
        }
    }
    sl_free(&m);
    sb_free(&word);
}

/* ---- reading keys ---------------------------------------------------------- */

static int read_byte(int timeout_ms)
{
    if (timeout_ms >= 0) {
        struct pollfd p = { .fd = STDIN_FILENO, .events = POLLIN };
        if (poll(&p, 1, timeout_ms) <= 0)
            return -2;                  /* nothing came */
    }
    unsigned char c;
    for (;;) {
        ssize_t r = read(STDIN_FILENO, &c, 1);
        if (r == 1)
            return c;
        if (r < 0 && errno == EINTR)
            continue;
        return -1;
    }
}

static void raw_mode(int on)
{
    if (!have_cooked) {
        if (tcgetattr(STDIN_FILENO, &cooked) != 0)
            return;
        have_cooked = 1;
    }
    if (on) {
        struct termios t = cooked;
        t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG);
        t.c_iflag &= ~(tcflag_t)ICRNL;
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSANOW, &t);
    } else {
        tcsetattr(STDIN_FILENO, TCSANOW, &cooked);
    }
}

int line_read(const char *prompt, struct sbuf *line)
{
    /* of a prompt of several lines only the last is drawn again */
    const char *whole = prompt, *nl = strrchr(prompt, '\n');
    if (nl)
        prompt = nl + 1;
    struct edit e = { .prompt = prompt, .plen = cells(prompt, strlen(prompt)),
                      .cols = window_cols(), .rows = 1 };
    sb_adds(&e.buf, "");
    fflush(stdout);
    fflush(stderr);
    raw_mode(1);
    out(whole, strlen(whole));

    int hist = nhistory;                /* which entry is shown: nhistory = the new line */
    char *pending = NULL;               /* the new line, while history is shown */
    int tabs = 0, rc = 1;
    for (;;) {
        int c = read_byte(-1);
        if (c < 0) {
            rc = 0;
            break;
        }
        tabs = c == '\t' ? tabs + 1 : 0;
        if (c == '\r' || c == '\n') {
            e.pos = e.buf.len;
            refresh(&e);
            out("\r\n", 2);
            break;
        }
        if (c == 3) {                   /* Ctrl-C */
            e.pos = e.buf.len;
            refresh(&e);
            out("^C\r\n", 4);
            rc = -1;
            break;
        }
        if (c == 4) {                   /* Ctrl-D */
            if (e.buf.len == 0) {
                out("\r\n", 2);
                rc = 0;
                break;
            }
            cut(&e, e.pos, next_char(&e, e.pos));
        } else if (c == 0x7F || c == 8) {
            cut(&e, prev_char(&e, e.pos), e.pos);
        } else if (c == '\t') {
            complete(&e, tabs);
            continue;
        } else if (c == 1) {
            e.pos = 0;
        } else if (c == 5) {
            e.pos = e.buf.len;
        } else if (c == 2) {
            e.pos = prev_char(&e, e.pos);
        } else if (c == 6) {
            e.pos = next_char(&e, e.pos);
        } else if (c == 0x15) {         /* Ctrl-U */
            cut(&e, 0, e.pos);
        } else if (c == 0x0B) {         /* Ctrl-K */
            cut(&e, e.pos, e.buf.len);
        } else if (c == 0x17) {         /* Ctrl-W: the word before the cursor */
            size_t i = e.pos;
            while (i > 0 && e.buf.s[i - 1] == ' ')
                i--;
            while (i > 0 && e.buf.s[i - 1] != ' ')
                i--;
            cut(&e, i, e.pos);
        } else if (c == 0x0C) {         /* Ctrl-L */
            out("\x1b[H\x1b[2J", 7);
            out(whole, (size_t)(prompt - whole));
            e.rows = 1;
            e.crow = 0;
        } else if (c == 0x10 || c == 0x0E) {
            c = c == 0x10 ? 'A' : 'B';
            goto arrow;
        } else if (c == 0x1B) {
            int d = read_byte(50);      /* Esc alone: nothing follows */
            if (d != '[' && d != 'O')
                continue;
            int num = 0;
            for (;;) {
                c = read_byte(50);
                if (c >= '0' && c <= '9')
                    num = num * 10 + (c - '0');
                else
                    break;
            }
            if (c == '~') {
                if (num == 3)
                    cut(&e, e.pos, next_char(&e, e.pos));
                else if (num == 1 || num == 7)
                    e.pos = 0;
                else if (num == 4 || num == 8)
                    e.pos = e.buf.len;
            } else if (c == 'C') {
                e.pos = next_char(&e, e.pos);
            } else if (c == 'D') {
                e.pos = prev_char(&e, e.pos);
            } else if (c == 'H') {
                e.pos = 0;
            } else if (c == 'F') {
                e.pos = e.buf.len;
            } else if (c == 'A' || c == 'B') {
            arrow:
                if (c == 'A' && hist > 0) {
                    if (hist == nhistory) {
                        free(pending);
                        pending = xstrdup(sb_str(&e.buf));
                    }
                    set_text(&e, history[--hist]);
                } else if (c == 'B' && hist < nhistory) {
                    hist++;
                    set_text(&e, hist == nhistory ? (pending ? pending : "") : history[hist]);
                }
            }
        } else if (c >= 0x20) {
            /* a character: all of its UTF-8 bytes before it is drawn */
            char ch[4] = { (char)c };
            size_t n = 1, more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
            while (more--) {
                int d = read_byte(100);
                if (d < 0)
                    break;
                ch[n++] = (char)d;
            }
            insert(&e, ch, n);
        } else {
            continue;                   /* other control keys: nothing */
        }
        refresh(&e);
    }
    raw_mode(0);
    free(pending);
    if (rc == 1) {
        history_add(sb_str(&e.buf));
        sb_addn(line, sb_str(&e.buf), e.buf.len);
        sb_addc(line, '\n');
    }
    sb_free(&e.buf);
    return rc;
}
