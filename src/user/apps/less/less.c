/*
 * less - look through text a screen at a time.
 *
 *   less [file...]       (standard input without a file: cmd | less)
 *
 *   Space f PgDn   a page on            b PgUp       a page back
 *   Enter j Down   a line on            k Up         a line back
 *   d / u          half a page on / back
 *   g Home  G End  the start / the end
 *   /re  ?re       search forward / back (a regular expression; matches shown)
 *   n N            the next / the previous match
 *   q              leave
 *
 * Long lines wrap; tabs go to every 8th column; control characters show
 * as ^X. Several files are shown one after another, each after a line
 * with its name. When the output is not a terminal, less is cat.
 *
 * The keys come from the terminal even when the text comes from a pipe:
 * there is no /dev/tty here, so they are read from standard error, which
 * is the terminal in the Terminal window.
 */

#include <sys/types.h>
#include <errno.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "tool.h"
#include "toolre.h"

struct row {
    long line;              /* which line of the text */
    size_t from, to;        /* the bytes of it this screen row shows */
};

static char *text;
static size_t size;
static size_t *starts;      /* each line's start */
static long nlines;
static struct row *rows;
static long nrows;
static int cols = 80, height = 24;
static int key_fd = STDIN_FILENO;
static struct termios saved;

static regex_t re;
static int have_re;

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

static void outs(const char *s)
{
    out(s, strlen(s));
}

static void add_text(const char *s, size_t n)
{
    static size_t cap;
    if (size + n + 1 > cap) {
        cap = (size + n + 1) * 2;
        text = tool_grow(text, cap);
    }
    memcpy(text + size, s, n);
    size += n;
    text[size] = '\0';
}

static int read_into(int fd)
{
    char buf[16384];
    ssize_t got;
    while ((got = read(fd, buf, sizeof buf)) > 0)
        add_text(buf, (size_t)got);
    return got < 0 ? -1 : 0;
}

/* Cells the bytes [i, j) of the text take, starting at column col. */
static int width_of(unsigned char c, int col)
{
    if (c == '\t')
        return 8 - col % 8;
    if (c < 0x20 || c == 0x7F)
        return 2;
    if ((c & 0xC0) == 0x80)
        return 0;
    return 1;
}

static void layout(void)
{
    free(starts);
    free(rows);
    starts = NULL;
    rows = NULL;
    nlines = nrows = 0;
    size_t cap = 0, rcap = 0;
    for (size_t i = 0; i < size || (i == 0 && size == 0);) {
        if ((size_t)nlines == cap) {
            cap = cap ? cap * 2 : 1024;
            starts = tool_grow(starts, cap * sizeof *starts);
        }
        starts[nlines] = i;
        char *nl = memchr(text + i, '\n', size - i);
        size_t end = nl ? (size_t)(nl - text) : size;
        /* the line's screen rows */
        size_t from = i;
        int col = 0;
        for (size_t k = i; k <= end; k++) {
            int w = k < end ? width_of((unsigned char)text[k], col) : 0;
            if (k == end || col + w > cols) {
                if ((size_t)nrows == rcap) {
                    rcap = rcap ? rcap * 2 : 1024;
                    rows = tool_grow(rows, rcap * sizeof *rows);
                }
                rows[nrows++] = (struct row){ nlines, from, k };
                from = k;
                col = 0;
            }
            col += w;
        }
        nlines++;
        if (!nl)
            break;
        i = end + 1;
        if (i == size)
            break;              /* the last newline ends the text */
    }
}

/* One screen row, with search matches in inverse video. */
static void draw_row(const struct row *r)
{
    char buf[4096];
    size_t o = 0;
    size_t line_start = starts[r->line];
    /* the matches in this line, as byte ranges */
    size_t ms[32], me[32];
    int nm = 0;
    if (have_re) {
        size_t lend = r->line + 1 < nlines ? starts[r->line + 1] - 1 : size;
        if (lend > line_start && text[lend - 1] == '\n')
            lend--;
        size_t at = line_start;
        while (nm < 32 && at <= lend) {
            regmatch_t m = { .rm_so = (regoff_t)at, .rm_eo = (regoff_t)lend };
            if (regexec(&re, text, 1, &m, REG_STARTEND | (at > line_start ? REG_NOTBOL : 0)) != 0)
                break;
            if (m.rm_eo == m.rm_so) {
                at = (size_t)m.rm_so + 1;
                continue;
            }
            ms[nm] = (size_t)m.rm_so;
            me[nm++] = (size_t)m.rm_eo;
            at = (size_t)m.rm_eo;
        }
    }
    int col = 0, inverse = 0;
    for (size_t k = r->from; k < r->to && o < sizeof buf - 16; k++) {
        int hit = 0;
        for (int m = 0; m < nm; m++)
            if (k >= ms[m] && k < me[m])
                hit = 1;
        if (hit != inverse) {
            memcpy(buf + o, hit ? "\x1b[7m" : "\x1b[0m", 4);
            o += 4;
            inverse = hit;
        }
        unsigned char c = (unsigned char)text[k];
        int w = width_of(c, col);
        if (c == '\t') {
            for (int s = 0; s < w; s++)
                buf[o++] = ' ';
        } else if (c < 0x20 || c == 0x7F) {
            buf[o++] = '^';
            buf[o++] = c == 0x7F ? '?' : (char)(c + '@');
        } else {
            buf[o++] = (char)c;
        }
        col += w;
    }
    if (inverse) {
        memcpy(buf + o, "\x1b[0m", 4);
        o += 4;
    }
    out(buf, o);
}

static long top;            /* the first row on the screen */

static long last_top(void)
{
    long t = nrows - (height - 1);
    return t < 0 ? 0 : t;
}

static void draw(const char *status)
{
    outs("\x1b[H");
    for (int y = 0; y < height - 1; y++) {
        outs("\x1b[K");
        if (top + y < nrows)
            draw_row(&rows[top + y]);
        else
            outs("~");
        outs("\r\n");
    }
    outs("\x1b[K\x1b[7m");
    if (status) {
        outs(status);
    } else if (top >= last_top()) {
        outs("(END)");
    } else {
        char s[64];
        snprintf(s, sizeof s, ":%ld%%", nrows ? (top + height - 1) * 100 / nrows : 100);
        outs(s);
    }
    outs("\x1b[0m");
}

static void clamp_top(void)
{
    if (top > last_top())
        top = last_top();
    if (top < 0)
        top = 0;
}

static int key(void)
{
    unsigned char c;
    for (;;) {
        ssize_t r = read(key_fd, &c, 1);
        if (r == 1)
            return c;
        if (r < 0 && errno == EINTR)
            continue;
        return -1;
    }
}

/* The search: from row 'from' on (dir 1) or back (dir -1), the first row
   whose line has a match; its row, or -1. */
static long search(long from, int dir)
{
    for (long r = from; r >= 0 && r < nrows; r += dir) {
        if (r > 0 && rows[r].line == rows[r - 1].line && dir > 0)
            continue;           /* a line is tried at its first row */
        size_t ls = starts[rows[r].line];
        size_t le = rows[r].line + 1 < nlines ? starts[rows[r].line + 1] : size;
        regmatch_t m = { .rm_so = (regoff_t)ls, .rm_eo = (regoff_t)le };
        if (regexec(&re, text, 1, &m, REG_STARTEND) == 0) {
            while (r > 0 && rows[r - 1].line == rows[r].line)
                r--;
            return r;
        }
    }
    return -1;
}

/* A line typed at the bottom (for / and ?); NULL if Esc or Ctrl-C. */
static char *prompt(char lead)
{
    static char buf[256];
    size_t n = 0;
    char show[2] = { lead, 0 };
    outs("\x1b[H");
    char pos[32];
    snprintf(pos, sizeof pos, "\x1b[%d;1H\x1b[K", height);
    outs(pos);
    outs(show);
    for (;;) {
        int c = key();
        if (c < 0 || c == 0x1B || c == 3)
            return NULL;
        if (c == '\r' || c == '\n')
            break;
        if (c == 0x7F || c == 8) {
            if (n) {
                n--;
                outs("\b \b");
            } else {
                return NULL;
            }
            continue;
        }
        if (c >= 0x20 && n < sizeof buf - 1) {
            buf[n++] = (char)c;
            char ch = (char)c;
            out(&ch, 1);
        }
    }
    buf[n] = '\0';
    return buf;
}

static void restore(void)
{
    tcsetattr(key_fd, TCSANOW, &saved);
    char pos[32];
    snprintf(pos, sizeof pos, "\x1b[%d;1H\x1b[K", height);
    outs(pos);
}

int main(int argc, char **argv)
{
    tool_name = "less";
    int status = 0, opt;
    while ((opt = getopt(argc, argv, "FRSXir")) != -1)
        if (opt == '?') {               /* the others change nothing here */
            fprintf(stderr, "usage: less [file...]\n");
            return 2;
        }
    argc -= optind - 1;
    argv += optind - 1;
    if (argc < 2) {
        if (read_into(STDIN_FILENO) < 0) {
            fprintf(stderr, "less: standard input: %s\n", strerror(errno));
            return 1;
        }
    }
    for (int i = 1; i < argc; i++) {
        FILE *f = tool_open(argv[i]);
        if (!f) {
            status = 1;
            continue;
        }
        if (argc > 2) {
            char head[600];
            snprintf(head, sizeof head, "%s:::::::::::::: %s ::::::::::::::\n", size ? "\n" : "", argv[i]);
            add_text(head, strlen(head));
        }
        if (read_into(fileno(f)) < 0) {
            fprintf(stderr, "less: %s: %s\n", argv[i], strerror(errno));
            status = 1;
        }
        tool_close(f);
    }
    if (!text)
        add_text("", 0);
    if (!isatty(STDOUT_FILENO)) {
        out(text, size);
        return status;
    }
    if (!isatty(STDIN_FILENO) || argc < 2)
        key_fd = isatty(STDERR_FILENO) ? STDERR_FILENO : STDIN_FILENO;
    if (!isatty(key_fd)) {
        out(text, size);
        return status;
    }
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) {
        cols = ws.ws_col;
        height = ws.ws_row > 2 ? ws.ws_row : 24;
    }
    layout();
    /* a text shorter than the screen: just shown, as less -F does */
    if (nrows < height) {
        out(text, size);
        if (size && text[size - 1] != '\n')
            outs("\n");
        return status;
    }
    tcgetattr(key_fd, &saved);
    struct termios raw = saved;
    raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG);
    raw.c_iflag &= ~(tcflag_t)ICRNL;
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(key_fd, TCSANOW, &raw);

    int dir = 1;
    const char *status_line = NULL;
    char msg[300];
    for (;;) {
        clamp_top();
        draw(status_line);
        status_line = NULL;
        int c = key();
        if (c < 0 || c == 'q' || c == 'Q' || c == 3)
            break;
        int page = height - 1;
        if (c == 0x1B) {
            int d = key();
            if (d != '[') {
                continue;
            }
            int num = 0;
            for (;;) {
                d = key();
                if (d >= '0' && d <= '9')
                    num = num * 10 + (d - '0');
                else
                    break;
            }
            if (d == 'A') c = 'k';
            else if (d == 'B') c = 'j';
            else if (d == 'H') c = 'g';
            else if (d == 'F') c = 'G';
            else if (d == '~' && num == 5) c = 'b';
            else if (d == '~' && num == 6) c = 'f';
            else continue;
        }
        switch (c) {
        case ' ': case 'f': case 6: top += page; break;
        case 'b': case 2: top -= page; break;
        case '\r': case '\n': case 'j': case 'e': case 14: top++; break;
        case 'k': case 'y': case 16: top--; break;
        case 'd': case 4: top += page / 2; break;
        case 'u': case 21: top -= page / 2; break;
        case 'g': case '<': top = 0; break;
        case 'G': case '>': top = last_top(); break;
        case '/': case '?': {
            char *p = prompt((char)c);
            if (!p)
                break;
            if (*p) {
                if (have_re)
                    regfree(&re);
                have_re = tool_regcomp(&re, p, 1, 0, REG_NEWLINE, msg, sizeof msg) == 0;
                if (!have_re) {
                    status_line = msg;
                    break;
                }
            }
            if (!have_re)
                break;
            dir = c == '/' ? 1 : -1;
            long r = search(dir > 0 ? top + 1 : top - 1, dir);
            if (r < 0)
                status_line = "Pattern not found";
            else
                top = r;
            break;
        }
        case 'n': case 'N': {
            if (!have_re)
                break;
            int d = c == 'n' ? dir : -dir;
            long r = search(d > 0 ? top + 1 : top - 1, d);
            if (r < 0)
                status_line = "Pattern not found";
            else
                top = r;
            break;
        }
        case 'h':
            status_line = "Space/b page, j/k line, d/u half, g/G ends, /re ?re n N search, q quit";
            break;
        }
    }
    restore();
    return status;
}
