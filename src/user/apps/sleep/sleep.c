/*
 * sleep - wait a while.
 *
 *   sleep 5        five seconds        sleep 0.25   a quarter of one
 *   sleep 2m 30s   several: added      (s m h d: seconds, minutes, hours, days)
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: sleep number[smhd]...\n");
        return 1;
    }
    double total = 0;
    for (int i = 1; i < argc; i++) {
        char *end;
        double v = strtod(argv[i], &end);
        double unit = 1;
        if (*end == 'm')
            unit = 60, end++;
        else if (*end == 'h')
            unit = 3600, end++;
        else if (*end == 'd')
            unit = 86400, end++;
        else if (*end == 's')
            end++;
        if (end == argv[i] || *end || !(v >= 0))        /* (not a number: nan) */ {
            fprintf(stderr, "sleep: invalid time interval '%s'\n", argv[i]);
            return 1;
        }
        total += v * unit;
    }
    while (total > 0) {                 /* in pieces: "infinity" fits no timespec */
        double now = total < 1e6 ? total : 1e6;
        struct timespec ts = { (time_t)now, (long)((now - (double)(time_t)now) * 1e9) };
        while (nanosleep(&ts, &ts) != 0)
            if (errno != EINTR) {
                perror("sleep");
                return 1;
            }
        total -= now;
    }
    return 0;
}
