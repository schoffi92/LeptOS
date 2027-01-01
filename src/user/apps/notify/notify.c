/*
 * notify - show a notification, from the shell or a script.
 *
 *   notify [-a app] [-i icon] [-t ms] [-w seconds] <title> [body]
 *     -a app    the app's name, shown small above the title
 *     -i icon   an image (PNG, JPEG...) shown beside it
 *     -t ms     how long it stays (default 5000)
 *     -w s      wait up to s seconds for the service to start (a script
 *               run at the start of a session)
 *
 * A "\n" in the body starts a new line. It asks the session's notification
 * service (notifyd) through gfx_notify_full; the exit code is 0 when it is
 * shown, 1 when it is not (no session, say: run from a login shell over the
 * network), 2 for a wrong command line.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "rat.h"
#include "gfx.h"
#include <rat/notify.h>

static void usage(void)
{
    fprintf(stderr, "usage: notify [-a app] [-i icon] [-t ms] [-w seconds] <title> [body]\n");
    exit(2);
}

int main(int argc, char **argv)
{
    const char *app = NULL, *icon = NULL;
    int ms = 0, wait_s = 0, i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "--")) { i++; break; }
        if (i + 1 >= argc) usage();
        if (!strcmp(argv[i], "-a")) app = argv[++i];
        else if (!strcmp(argv[i], "-i")) icon = argv[++i];
        else if (!strcmp(argv[i], "-t")) ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-w")) wait_s = atoi(argv[++i]);
        else usage();
    }
    if (i >= argc || argc - i > 2) usage();
    const char *title = argv[i];
    char body[512] = "";
    if (i + 1 < argc) {                     /* "\n" -> a new line */
        const char *s = argv[i + 1];
        size_t n = 0;
        while (*s && n < sizeof body - 1) {
            if (s[0] == '\\' && s[1] == 'n') { body[n++] = '\n'; s += 2; }
            else body[n++] = *s++;
        }
        body[n] = '\0';
    }
    char full[256] = "";
    if (icon && icon[0] != '/') {           /* notifyd runs elsewhere: a full path */
        char cwd[200];
        if (getcwd(cwd, sizeof cwd)) {
            snprintf(full, sizeof full, "%s/%s", strcmp(cwd, "/") ? cwd : "", icon);
            icon = full;
        }
    }
    for (int t = 0; t < wait_s * 10 && sys_lookup(NOTIFY_NAME) < 0; t++)
        sys_sleep(100);
    int r = gfx_notify_full(app, title, body, icon, ms);
    if (r < 0) {
        fprintf(stderr, "notify: %s\n", r == RAT_ENOENT ? "no notification service in this session"
                                                         : "it was refused");
        return 1;
    }
    return 0;
}
