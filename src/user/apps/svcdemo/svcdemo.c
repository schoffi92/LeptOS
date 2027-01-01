/*
 * svcdemo - a daemon for svctest to start and stop (docs/daemons.md).
 *
 *   svcdemo           says who it runs as, then waits; SIGTERM ends it (0)
 *   svcdemo fail      ends with status 3 after 100 ms (restart policies)
 *   svcdemo stubborn  ignores SIGTERM (svcd's SIGKILL after stop_timeout)
 *
 * Its output is the service's log (svcd gives it stdout and stderr).
 */

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t stop;

static void on_term(int sig)
{
    (void)sig;
    stop = 1;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("svcdemo: started as uid %d, pid %d, group %d, mode '%s', LEPT_SERVICE=%s\n",
           (int)getuid(), (int)getpid(), (int)getpgrp(), mode,
           getenv("LEPT_SERVICE") ? getenv("LEPT_SERVICE") : "");
    if (!strcmp(mode, "fail")) {
        usleep(100000);
        printf("svcdemo: failing on purpose\n");
        return 3;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = !strcmp(mode, "stubborn") ? SIG_IGN : on_term;
    sigaction(SIGTERM, &sa, NULL);
    printf("svcdemo: ready\n");          /* SIGTERM is handled (or ignored) from here */
    while (!stop)
        pause();
    printf("svcdemo: stopping\n");
    return 0;
}
