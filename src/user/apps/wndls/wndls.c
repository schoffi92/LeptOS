/*
 * wndls - list the windows on the desktop: whose they are, where, how big.
 *
 *   wndls [-j]
 *
 *   -j, --json    for programs: an array of objects, one a line
 *
 * The frontmost window comes first. POSITION and SIZE are the whole window's,
 * its frame included. The JSON has the content's too (content_x, ...): what
 * the program draws in, and what its mouse events count from.
 *
 * It only looks (WIN_LIST, rat/window.h): the display server tells the user
 * at the screen and root, and nobody while the password prompt is up or the
 * screen is locked. A title is another program's text: its control characters
 * are printed as '?', so that it cannot command the terminal.
 *
 *   wndls --test    the boot's checks
 */
#include <pwd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "gfx.h"
#include "rat.h"
#include "utf8.h"
#include <rat/window.h>

static int ask(struct win_list_reply *l)
{
    struct win_list_request q = { .op = WIN_LIST };
    int64_t display = sys_lookup("display");
    if (display < 0)
        return (int)display;
    memset(l, 0, sizeof *l);
    int64_t n = sys_call((uint64_t)display, &q, sizeof q, l, sizeof *l);
    if (n < 0)
        return (int)n;
    if (n != sizeof *l || l->count > WIN_LIST_MAX)
        return RAT_EIO;
    return (int)l->status;
}

/* A title as text that is safe to print, or as the inside of a JSON string. */
static void clean(const char *title, int json, char *out, size_t room)
{
    char in[WINDOW_TITLE_MAX + 1];
    memcpy(in, title, WINDOW_TITLE_MAX);
    in[WINDOW_TITLE_MAX] = '\0';
    size_t n = 0;
    for (const char *p = in; *p && n + 6 < room; ) {
        uint32_t c = utf8_decode(&p);
        if (c < ' ' || (c >= 0x7F && c < 0xA0))
            c = '?';
        if (json && (c == '"' || c == '\\'))
            out[n++] = '\\';
        n += (size_t)utf8_encode(c, out + n);
    }
    out[n] = '\0';
}

static const struct { uint32_t flag; const char *name; } states[] = {
    { WIN_LIST_FOCUSED, "focused" }, { WIN_LIST_MINIMISED, "minimised" },
    { WIN_LIST_HIDDEN, "hidden" }, { WIN_LIST_MAXIMISED, "maximised" },
    { WIN_LIST_DIALOG, "dialog" }, { WIN_LIST_DESKTOP, "desktop" },
    { WIN_LIST_TOAST, "notification" },
};

static void state_text(uint32_t flags, const char *between, const char *quote, char *out, size_t room)
{
    size_t n = 0;
    out[0] = '\0';
    for (size_t i = 0; i < sizeof states / sizeof states[0]; i++)
        if ((flags & states[i].flag) && n < room)
            n += (size_t)snprintf(out + n, room - n, "%s%s%s%s", n ? between : "", quote, states[i].name, quote);
}

static void show(const struct win_list_reply *l, int json)
{
    if (json)
        printf("[");
    else
        printf("%4s %5s %-10s %-11s %-10s %-18s %s\n", "ID", "PID", "USER", "POSITION", "SIZE", "STATE", "TITLE");
    for (uint32_t i = 0; i < l->count; i++) {
        const struct win_list_entry *e = &l->window[i];
        char title[WINDOW_TITLE_MAX * 4 + 8], state[160], user[40], pos[24], size[24];
        clean(e->title, json, title, sizeof title);
        const struct passwd *pw = getpwuid(e->uid);
        if (pw)
            snprintf(user, sizeof user, "%s", pw->pw_name);
        else
            snprintf(user, sizeof user, "%u", (unsigned)e->uid);
        if (json) {
            state_text(e->flags, ", ", "\"", state, sizeof state);
            printf("%s\n  {\"id\": %u, \"pid\": %llu, \"user\": \"%s\", \"x\": %d, \"y\": %d, \"width\": %d, \"height\": %d, "
                   "\"content_x\": %d, \"content_y\": %d, \"content_width\": %d, \"content_height\": %d, "
                   "\"state\": [%s], \"title\": \"%s\"}",
                   i ? "," : "", (unsigned)e->id, (unsigned long long)e->pid, user, (int)e->x, (int)e->y,
                   (int)e->width, (int)e->height, (int)e->content_x, (int)e->content_y,
                   (int)e->content_width, (int)e->content_height, state, title);
            continue;
        }
        state_text(e->flags, ",", "", state, sizeof state);
        snprintf(pos, sizeof pos, "%d,%d", (int)e->x, (int)e->y);
        snprintf(size, sizeof size, "%dx%d", (int)e->width, (int)e->height);
        printf("%4u %5llu %-10s %-11s %-10s %-18s %s\n", (unsigned)e->id, (unsigned long long)e->pid, user, pos, size,
               state[0] ? state : "-", title);
    }
    if (json)
        printf("\n]\n");
}

/* ---- the boot's checks ---------------------------------------------------- */

static int failures;

static void check(int ok, const char *what)
{
    printf("wndls: %s %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

static int test(void)
{
    static struct win_list_reply l;
    char text[WINDOW_TITLE_MAX * 4 + 8];
    clean("a\033[2J\"\\\xC3\xA9", 0, text, sizeof text);
    check(!strcmp(text, "a?[2J\"\\\xC3\xA9"), "a title's control characters are not printed");
    clean("\"\\\n", 1, text, sizeof text);
    check(!strcmp(text, "\\\"\\\\?"), "a title as a JSON string");

    struct gfx_window win;
    if (gfx_open(&win, 123, 45, "wndls test") < 0) {
        check(0, "a window to look for");
        return 1;
    }
    int r = ask(&l);
    const struct win_list_entry *e = NULL;
    for (uint32_t i = 0; r == 0 && i < l.count; i++)
        if (l.window[i].pid == (uint64_t)getpid())
            e = &l.window[i];
    check(e != NULL, "WIN_LIST: our window is in it");
    check(e && !strcmp(e->title, "wndls test") && e->uid == getuid(), "WIN_LIST: its title and its user");
    check(e && e->content_width == 123 && e->content_height == 45 && e->width >= 123 && e->height > 45 &&
          e->content_x >= e->x && e->content_y > e->y, "WIN_LIST: its size, inside its frame");
    gfx_close(&win);
    int still = 1;                      /* closing is a message: it may take a moment */
    for (int tries = 0; still && tries < 40; tries++) {
        usleep(50000);
        r = ask(&l);
        still = 0;
        for (uint32_t i = 0; r == 0 && i < l.count; i++)
            still |= l.window[i].pid == (uint64_t)getpid();
    }
    check(r == 0 && !still, "WIN_LIST: gone once closed");

    fflush(stdout);
    if (getuid() == 0) {                /* only root can become somebody else */
        int st = -1;
        pid_t pid = fork();
        if (pid == 0)                   /* someone who is not at the screen */
            _exit(setuid(4321) == 0 && ask(&l) == RAT_EPERM && l.count == 0 ? 0 : 1);
        if (pid > 0)
            waitpid(pid, &st, 0);
        check(st == 0, "WIN_LIST: another user is refused");
    }
    printf(failures ? "wndls: FAILED\n" : "wndls: all checks passed\n");
    return failures != 0;
}

int main(int argc, char **argv)
{
    int json = 0;
    if (argc == 2 && !strcmp(argv[1], "--test"))
        return test();
    if (argc == 2 && (!strcmp(argv[1], "-j") || !strcmp(argv[1], "--json"))) {
        json = 1;
    } else if (argc != 1) {
        fprintf(stderr, "usage: wndls [-j | --json]\n");
        return 2;
    }
    static struct win_list_reply l;
    int r = ask(&l);
    if (r < 0) {
        if (r == RAT_EPERM)
            fprintf(stderr, "wndls: only the user at the screen and root may list the windows\n");
        else if (r == RAT_EBUSY)
            fprintf(stderr, "wndls: not while the screen is locked or the password prompt is up\n");
        else
            fprintf(stderr, "wndls: the display server did not answer (error %d)\n", r);
        return 1;
    }
    show(&l, json);
    return 0;
}
