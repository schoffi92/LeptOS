/*
 * sysmon - a live terminal system monitor (a small "top").
 *
 * It asks the kernel for the process list and a few totals (sys_procstat, a
 * system call added for this), and redraws a full-screen table about once a
 * second until 'q'. The terminal is put in raw mode with VMIN = 0, so a read
 * returns at once when no key is waiting; the loop sleeps between polls, so a
 * keypress is noticed within a tenth of a second while the screen refreshes
 * every second.
 *
 * Only reading: there is no way to signal or kill a process yet.
 */

#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/termios.h>
#include <unistd.h>

#include <libintl.h>              /* intl_size: sizes the language's way */
#include "rat.h"                 /* sys_procstat, sys_sleep, struct rat_procstat */

#define MAX_PROCS 256

static struct termios saved;
static int is_raw;

static void raw_mode(void)
{
    if (tcgetattr(0, &saved) != 0)
        return;
    struct termios raw = saved;
    cfmakeraw(&raw);
    raw.c_oflag |= OPOST | ONLCR;       /* keep "\n" -> "\r\n" on output */
    raw.c_cc[VMIN] = 0;                 /* a read returns at once, even empty */
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(0, TCSANOW, &raw) == 0)
        is_raw = 1;
}

static void restore(void)
{
    if (is_raw)
        tcsetattr(0, TCSANOW, &saved);
    is_raw = 0;
}

/* uid -> user name, cached so a redraw does not re-read /etc/passwd. */
static const char *user_name(uint32_t uid)
{
    static struct { uint32_t uid; char name[9]; int set; } cache[16];
    for (int i = 0; i < 16; i++)
        if (cache[i].set && cache[i].uid == uid)
            return cache[i].name;
    int slot = 0;
    for (int i = 0; i < 16; i++)
        if (!cache[i].set) { slot = i; break; }
    struct passwd *pw = getpwuid(uid);
    if (pw && pw->pw_name)
        snprintf(cache[slot].name, sizeof(cache[slot].name), "%s", pw->pw_name);
    else
        snprintf(cache[slot].name, sizeof(cache[slot].name), "%u", uid);
    cache[slot].uid = uid;
    cache[slot].set = 1;
    return cache[slot].name;
}

static const char *state_text(uint32_t state, uint32_t flags)
{
    if (flags & RAT_PROC_SUSPENDED)
        return "susp";
    switch (state) {
    case 0:  return "run";
    case 1:  return "exit";
    case 2:  return "zmb";
    default: return "?";
    }
}

static int by_pid(const void *a, const void *b)
{
    uint64_t pa = ((const struct rat_procinfo *)a)->pid;
    uint64_t pb = ((const struct rat_procinfo *)b)->pid;
    return pa < pb ? -1 : pa > pb ? 1 : 0;
}

static void draw(void)
{
    static struct rat_procinfo procs[MAX_PROCS];
    struct rat_procstat st = { .buffer = (uint64_t)procs, .max = MAX_PROCS };
    int64_t n = sys_procstat(&st);
    if (n < 0)
        n = 0;
    qsort(procs, (size_t)n, sizeof(procs[0]), by_pid);

    int rows = 25, cols = 80;
    struct winsize ws;
    if (tcgetwinsize(0, &ws) == 0 && ws.ws_row > 6) {
        rows = ws.ws_row;
        cols = ws.ws_col;
    }
    if (cols > 120) cols = 120;

    /* static: this is 16 KiB, as big as the whole user stack. */
    static char out[16384];
    int o = 0;
    o += snprintf(out + o, sizeof(out) - o, "\x1b[?25l\x1b[H");   /* hide, home */

    uint64_t secs = st.uptime_ns / 1000000000ull;
    o += snprintf(out + o, sizeof(out) - o,
                  "\x1b[1mLeptOS monitor\x1b[0m   up %llu:%02llu:%02llu   "
                  "%llu processes\x1b[K\r\n",
                  (unsigned long long)(secs / 3600),
                  (unsigned long long)((secs / 60) % 60),
                  (unsigned long long)(secs % 60),
                  (unsigned long long)st.total);

    uint64_t total = st.mem_total_kib, freek = st.mem_free_kib;
    uint64_t used = total > freek ? total - freek : 0;
    int barw = 20, fill = total ? (int)(used * (uint64_t)barw / total) : 0;
    char bar[32];
    for (int i = 0; i < barw; i++)
        bar[i] = i < fill ? '#' : '-';
    bar[barw] = '\0';
    char s_used[32], s_total[32], s_free[32];    /* "1.2 GiB", "1,2 Gio" */
    o += snprintf(out + o, sizeof(out) - o,
                  "Memory: %s / %s  [%s]  %s free\x1b[K\r\n",
                  intl_size(s_used, sizeof s_used, used * 1024),
                  intl_size(s_total, sizeof s_total, total * 1024), bar,
                  intl_size(s_free, sizeof s_free, freek * 1024));

    /* Column header, in inverse. */
    o += snprintf(out + o, sizeof(out) - o,
                  "\x1b[7m%6s %6s %-8s %-4s %s\x1b[0m\x1b[K\r\n",
                  "PID", "PPID", "USER", "ST", "NAME");

    int body = rows - 4;                /* three header lines and a footer */
    int shown = (int)n < body ? (int)n : body;
    for (int i = 0; i < shown; i++) {
        struct rat_procinfo *p = &procs[i];
        o += snprintf(out + o, sizeof(out) - o,
                      "%6llu %6llu %-8s %-4s %.*s\x1b[K\r\n",
                      (unsigned long long)p->pid, (unsigned long long)p->ppid,
                      user_name(p->uid), state_text(p->state, p->flags),
                      (int)sizeof(p->name), p->name);
    }
    if ((int)n > shown)
        o += snprintf(out + o, sizeof(out) - o, "  (+%d more)\x1b[K\r\n",
                      (int)n - shown);

    o += snprintf(out + o, sizeof(out) - o, "\x1b[J\r\n\x1b[7m q \x1b[0m quit");
    (void)cols;
    write(1, out, (size_t)o);
}

int main(void)
{
    if (!isatty(0)) {
        fprintf(stderr, "sysmon: needs a terminal\n");
        return 1;
    }
    raw_mode();

    int running = 1;
    while (running) {
        draw();
        /* About a second, but notice a key within ~100 ms. */
        for (int i = 0; i < 10 && running; i++) {
            char c;
            ssize_t r = read(0, &c, 1);
            if (r == 1) {
                if (c == 'q' || c == 3)         /* q or Ctrl-C */
                    running = 0;
                else
                    break;                      /* any other key: refresh now */
            }
            if (running)
                sys_sleep(100);
        }
    }

    restore();
    const char *clear = "\x1b[2J\x1b[H\x1b[?25h";   /* clear, home, show cursor */
    write(1, clear, strlen(clear));
    return 0;
}
