/* termline - see termline.h. */

#include <errno.h>
#include <string.h>
#include <sys/termios.h>
#include <unistd.h>

#include "termline.h"

static int tty, active;
static struct termios saved;
static char line[1024];
static size_t len;
static int ended;               /* Ctrl-D was typed */

int tl_start(void)
{
    /* Only a terminal we can put in raw mode. isatty() alone is not enough:
       the boot console says yes but has no settings, and there a read of 0
       is the end of input, not "no key yet". */
    tty = 0;
    if (isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &saved) == 0) {
        struct termios raw = saved;
        raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG);   /* we edit, echo, and see Ctrl-C */
        raw.c_cc[VMIN] = 0;                                  /* a read never waits */
        raw.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0)
            tty = active = 1;
    }
    return tty;
}

void tl_stop(void)
{
    if (active) {
        tcsetattr(STDIN_FILENO, TCSANOW, &saved);
        active = 0;
    }
}

static int put(const void *p, size_t n)
{
    const char *c = p;
    while (n) {
        ssize_t w = write(STDOUT_FILENO, c, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        c += w;
        n -= (size_t)w;
    }
    return 0;
}

int tl_read(char *buf, size_t cap)
{
    if (!tty) {                         /* a file or the console: just read */
        ssize_t n = read(STDIN_FILENO, buf, cap);
        return n > 0 ? (int)n : TL_EOF;
    }
    static char k[256];                 /* keys read but not handled yet (a paste) */
    static size_t kpos, klen;
    if (kpos == klen) {
        ssize_t n = read(STDIN_FILENO, k, sizeof k);
        if (n <= 0)
            return TL_NOTHING;
        kpos = 0;
        klen = (size_t)n;
    }
    while (kpos < klen) {
        unsigned char c = (unsigned char)k[kpos++];
        if (c == 0x1D) return TL_ESCAPE;                /* Ctrl-] */
        if (c == 0x03) return TL_INTERRUPT;             /* Ctrl-C */
        if (ended) continue;
        if (c == 0x04 && !len) {                        /* Ctrl-D on an empty line */
            ended = 1;
            return TL_EOF;
        }
        if (c == 0x7F || c == 0x08) {                   /* Backspace */
            if (len) {
                do                              /* a whole UTF-8 character */
                    len--;
                while (len && ((unsigned char)line[len] & 0xC0) == 0x80);
                put("\b \b", 3);
            }
        } else if (c == '\r' || c == '\n') {            /* Enter: the line is done */
            put("\n", 1);
            size_t m = len < cap - 1 ? len : cap - 1;
            memcpy(buf, line, m);
            buf[m++] = '\n';
            len = 0;
            return (int)m;      /* the keys after it wait for the next call */
        } else if (c >= 0x20 && len < sizeof line - 1) {
            line[len++] = (char)c;
            put(&c, 1);
        }
    }
    return TL_NOTHING;
}

int tl_output(const void *data, size_t n)
{
    if (tty && len)
        put("\r\033[K", 4);             /* the half-typed line off the screen */
    int r = put(data, n);
    if (tty && len) {
        const char *d = data;
        if (n && d[n - 1] != '\n')
            put("\n", 1);               /* our line on a line of its own */
        put(line, len);                 /* and back */
    }
    return r;
}
