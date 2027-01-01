/*
 * linkstest - boot checks of the Links browser, the links pack (installed
 * at /apps/links), mostly through its -dump mode: it reads a page, lays it
 * out as text the way it would on the screen, writes that to stdout and
 * exits.
 *
 *   1. links -version; the pack's start page (what the desktop icon opens).
 *   2. offline: a page written to /tmp -- a heading, an entity, a list, a
 *      two-column table (both cells must end up on one line) and a link.
 *   3. interactive: links on a pseudo-terminal showing that page; we
 *      read the screen and type q, Enter (exit).
 *   4. with the internet: http://example.com/ and https://example.com/
 *      (the TLS of lib/ossl, certificate checked); and an expired
 *      certificate, which -dump must refuse rather than show.
 *
 * links runs with its output going to a file (posix_spawn opens it for it),
 * which is then read back. SKIP without the pack, or (4) without the
 * internet. Prints PASS/FAIL lines.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <pty.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static int failures;
static const char out_path[] = "/tmp/linkstest.out";
#define LINKS "/apps/links/bin/links"   /* the links pack, mounted by regd */
static char out[16384];                 /* the last run's output */

static void check(int ok, const char *what)
{
    printf("linkstest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        printf("linkstest:   the output was: \"%s\"\n", out);
        failures++;
    }
}

/* Run the program at path with these arguments (args[0] its name, NULL at
   the end); its stdout and stderr end up in out[]. Returns the exit code. */
static int run(const char *path, char **args)
{
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    pid_t pid;
    int st = -1;
    if (posix_spawn(&pid, path, &fa, NULL, args, environ) != 0 || waitpid(pid, &st, 0) < 0)
        st = -1;
    posix_spawn_file_actions_destroy(&fa);
    out[0] = 0;
    FILE *f = fopen(out_path, "r");
    if (f) {
        size_t len = fread(out, 1, sizeof out - 1, f);
        out[len] = 0;
        fclose(f);
    }
    return st < 0 ? -1 : WEXITSTATUS(st);
}

/* Run links with these arguments (NULL-terminated). */
static int links(const char *first, ...)
{
    char *args[16] = { "links", (char *)first };
    int n = 2;
    va_list ap;
    va_start(ap, first);
    for (char *a; n < 15 && (a = va_arg(ap, char *));) args[n++] = a;
    va_end(ap);
    args[n] = NULL;
    return run(LINKS, args);
}

/* The line of out[] that holds `text`, copied into line[]; 0 if none. */
static int line_with(const char *text, char *line, size_t cap)
{
    const char *p = strstr(out, text);
    if (!p) return 0;
    const char *b = p, *e = p;
    while (b > out && b[-1] != '\n') b--;
    while (*e && *e != '\n') e++;
    snprintf(line, cap, "%.*s", (int)(e - b), b);
    return 1;
}

static const char page[] =
    "<html><head><title>LeptOS test page</title></head><body>\n"
    "<h1>Links on LeptOS</h1>\n"
    "<p>Fish &amp; chips, &lt;tags&gt; and a <a href=\"https://example.com/\">link</a>.</p>\n"
    "<ul><li>first item</li><li>second item</li></ul>\n"
    "<table border=1><tr><td>Cell A</td><td>Cell B</td></tr>"
    "<tr><td>Cell C</td><td>Cell D</td></tr></table>\n"
    "</body></html>\n";

static void test_offline(void)
{
    int code = links("-version", NULL);
    check(code == 0 && strstr(out, "Links 2.30"), "links -version says Links 2.30");

    /* The start page the desktop icon opens (applaunch links runs Links on
       it in a Terminal window): a page Links reads like any other. */
    code = links("-dump", "/apps/links/share/links/start.html", NULL);
    check(code == 0 && strstr(out, "Press g to type an address"), "the pack's start page");

    FILE *f = fopen("/tmp/linkstest.html", "w");
    if (!f) {
        check(0, "write /tmp/linkstest.html");
        return;
    }
    fputs(page, f);
    fclose(f);
    code = links("-dump", "/tmp/linkstest.html", NULL);
    check(code == 0 && strstr(out, "Links on LeptOS"), "a local page: the heading");
    check(strstr(out, "Fish & chips, <tags> and a link.") != NULL, "a local page: entities decoded, the link as text");
    check(strstr(out, "first item") && strstr(out, "second item"), "a local page: the list");
    char line[256], what[400];
    int ok = line_with("Cell A", line, sizeof line) && strstr(line, "Cell B");
    snprintf(what, sizeof what, "a local page: a table, its cells side by side: \"%s\"", ok ? line : "");
    check(ok, what);
}

/* ---- interactive: links on a pseudo-terminal, keys typed by us ------------------------ */

static long ms_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static char screen[65536];      /* everything links has drawn, escapes and all */
static size_t screen_len;

/* Read what links draws until `text` appears (1) or `ms` pass (0). NULL:
   until the end of output (links has exited). */
static int wait_screen(int m, const char *text, long ms)
{
    long deadline = ms_now() + ms;
    for (;;) {
        if (text && strstr(screen, text)) return 1;
        if (ms_now() > deadline) return 0;
        char buf[1024];
        ssize_t n = read(m, buf, sizeof buf);
        if (n == 0) return text == NULL;            /* every slave end closed */
        if (n < 0) {
            struct timespec pause = { 0, 20 * 1000000 };
            nanosleep(&pause, NULL);
            continue;
        }
        if (screen_len + (size_t)n >= sizeof screen) {     /* keep the newest half */
            memmove(screen, screen + sizeof screen / 2, screen_len - sizeof screen / 2);
            screen_len -= sizeof screen / 2;
        }
        memcpy(screen + screen_len, buf, (size_t)n);
        screen_len += (size_t)n;
        screen[screen_len] = 0;
    }
}

/* After a failed check: the last of what links drew, escapes made visible. */
static void show_screen(void)
{
    size_t from = screen_len > 1500 ? screen_len - 1500 : 0;
    printf("linkstest:   the terminal got: \"");
    for (size_t i = from; i < screen_len; i++) {
        unsigned char c = (unsigned char)screen[i];
        if (c == 27) printf("\\e");
        else if (c == '\r') printf("\\r");
        else if (c == '\n') printf("\\n");
        else if (c < 32) printf("^%c", c + 64);
        else putchar(c);
    }
    printf("\"\n");
}

static void check_screen(int ok, const char *what)
{
    check(ok, what);
    if (!ok) show_screen();
}

/* A directory and the files in it, and those of its subdirectories
   (links' $HOME/.links2 is one level deep). */
static void remove_tree(const char *path)
{
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char sub[256];
            snprintf(sub, sizeof sub, "%s/%s", path, e->d_name);
            struct stat st;
            if (stat(sub, &st) == 0 && S_ISDIR(st.st_mode)) remove_tree(sub);
            else unlink(sub);
        }
        closedir(d);
    }
    rmdir(path);
}

static const char home[] = "/tmp/linkstest-home";

static void test_interactive(void)
{
    out[0] = 0;          /* check()'s "the output was" is for -dump runs */
    struct winsize ws = { .ws_row = 25, .ws_col = 80 };
    int m, s;
    if (openpty(&m, &s, NULL, NULL, &ws) != 0) {
        check_screen(0, "interactive: openpty");
        return;
    }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, s, 0);
    posix_spawn_file_actions_adddup2(&fa, s, 1);
    posix_spawn_file_actions_adddup2(&fa, s, 2);
    posix_spawn_file_actions_addclose(&fa, s);
    posix_spawn_file_actions_addclose(&fa, m);
    /* As the terminal program starts it (TERM=ansi), in a home of its own. */
    char *argv[] = { "links", "/tmp/linkstest.html", NULL };
    remove_tree(home);                   /* a first run: no ~/.links2 yet */
    mkdir(home, 0700);
    char *envp[] = { "TERM=ansi", "HOME=/tmp/linkstest-home", NULL };
    pid_t pid;
    int err = posix_spawn(&pid, LINKS, &fa, NULL, argv, envp);
    posix_spawn_file_actions_destroy(&fa);
    close(s);
    if (err) {
        close(m);
        check_screen(0, "interactive: start links on a pseudo-terminal");
        return;
    }
    screen_len = 0;
    screen[0] = 0;

    check_screen(wait_screen(m, "Links on LeptOS", 15000), "interactive: the page is drawn on the terminal");
    /* The first link is selected; the status line shows where it goes. */
    check_screen(wait_screen(m, "https://example.com/", 3000), "interactive: the status line shows the selected link");
    /* The first run ($HOME/.links2 is new) greets with a dialog over the
       page; Enter is its OK, and the page under it is drawn again. */
    check_screen(wait_screen(m, "To display menu, press ESC", 3000), "interactive: the first-run welcome dialog");
    screen_len = 0;
    screen[0] = 0;
    write(m, "\r", 1);
    check_screen(wait_screen(m, "Cell D", 5000), "interactive: Enter closes it; the table under it comes back");

    screen_len = 0;
    screen[0] = 0;
    write(m, "q", 1);                    /* "Exit Links?" -- Enter is Yes */
    int asked = wait_screen(m, "really want to exit", 5000);
    write(m, "\r", 1);
    int ended = wait_screen(m, NULL, 10000);
    if (!ended) close(m);                /* links then sees its terminal go, and quits */
    int st = -1;
    waitpid(pid, &st, 0);
    if (ended) close(m);
    char what[200];
    snprintf(what, sizeof what, "interactive: q asks, Enter exits (exit code %d)", st < 0 ? -1 : WEXITSTATUS(st));
    check_screen(asked && ended && st >= 0 && WEXITSTATUS(st) == 0, what);
    remove_tree(home);
}

static void test_online(void)
{
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *res;
    int e = getaddrinfo("example.com", "80", &hints, &res);
    if (e) {
        printf("linkstest: SKIP online: example.com: %s (no internet?)\n", gai_strerror(e));
        return;
    }
    freeaddrinfo(res);

    int code = links("-dump", "http://example.com/", NULL);
    check(code == 0 && strstr(out, "documentation examples"), "http://example.com/: the page as text");
    code = links("-dump", "https://example.com/", NULL);
    check(code == 0 && strstr(out, "documentation examples"), "https://example.com/: the page as text (TLS, certificate checked)");

    if (getaddrinfo("expired.badssl.com", "443", &hints, &res)) {
        printf("linkstest: SKIP expired.badssl.com not found\n");
        return;
    }
    int s = socket(AF_INET, SOCK_STREAM, 0);
    int up = s >= 0 && connect(s, res->ai_addr, res->ai_addrlen) == 0;
    if (!up)
        printf("linkstest: SKIP expired.badssl.com cannot be reached: %s\n", strerror(errno));
    if (s >= 0)
        close(s);
    freeaddrinfo(res);
    if (!up)
        return;
    code = links("-dump", "https://expired.badssl.com/", NULL);
    char first[120];
    snprintf(first, sizeof first, "%.*s", (int)strcspn(out, "\n"), out);
    char what[300];
    snprintf(what, sizeof what, "https://expired.badssl.com/: refused, exit %d: \"%s\"", code, first);
    check(code != 0 && strstr(out, "certificate"), what);
}

int main(void)
{
    struct stat st;
    if (stat(LINKS, &st) != 0) {
        printf("linkstest: SKIP no " LINKS " (the links pack)\n");
        return 0;
    }
    test_offline();
    test_interactive();
    test_online();
    unlink("/tmp/linkstest.html");
    unlink(out_path);
    if (!failures) printf("linkstest: all checks passed\n");
    return failures ? 1 : 0;
}
