/*
 * seq - print a sequence of numbers.
 *
 *   seq [-w] [-s sep] [-f format] [first [step]] last
 *
 *   first and step are 1 unless given; a negative step counts down.
 *   -w  pad with zeros to one width     -s  between the numbers (a newline)
 *   -f  a printf format for one number (%g, %f, %e and their kin)
 *
 * Whole numbers are counted exactly; with a decimal point, the output
 * has as many decimals as first or step has.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tool.h"

static double number(const char *s, int *decimals, int *whole)
{
    char *end;
    double v = strtod(s, &end);
    if (end == s || *end || isnan(v)) {
        fprintf(stderr, "seq: invalid number: '%s'\n", s);
        exit(1);
    }
    const char *dot = strchr(s, '.');
    int d = 0;
    if (dot && !strpbrk(s, "eE"))
        d = (int)strspn(dot + 1, "0123456789");
    if (decimals && d > *decimals)
        *decimals = d;
    if (dot || strpbrk(s, "eE") || fabs(v) > 9e15)
        *whole = 0;
    return v;
}

int main(int argc, char **argv)
{
    tool_name = "seq";
    const char *sep = "\n", *format = NULL;
    int pad = 0;
    /* by hand: "-1" is a number, not an option */
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1] && !(argv[i][1] >= '0' && argv[i][1] <= '9') && argv[i][1] != '.'; i++) {
        if (!strcmp(argv[i], "--")) {
            i++;
            break;
        }
        char o = argv[i][1];
        const char *v = argv[i][2] ? argv[i] + 2 : NULL;
        if (o == 'w' && !v) {
            pad = 1;
            continue;
        }
        if ((o == 's' || o == 'f') && (v || i + 1 < argc)) {
            if (!v)
                v = argv[++i];
            if (o == 's')
                sep = v;
            else
                format = v;
            continue;
        }
        fprintf(stderr, "usage: seq [-w] [-s sep] [-f format] [first [step]] last\n");
        return 1;
    }
    int n = argc - i;
    if (n < 1 || n > 3) {
        fprintf(stderr, "usage: seq [-w] [-s sep] [-f format] [first [step]] last\n");
        return 1;
    }
    int decimals = 0, whole = 1;
    double first = 1, step = 1, last;
    if (n >= 2)
        first = number(argv[i], &decimals, &whole);
    if (n == 3)
        step = number(argv[i + 1], &decimals, &whole);
    int ld = 0;
    last = number(argv[argc - 1], &ld, &whole);
    if (step == 0) {
        fprintf(stderr, "seq: invalid Zero increment value: '%s'\n", argv[i + 1]);
        return 1;
    }

    /* the width -w pads to: the widest of the first and the last */
    int width = 0;
    if (pad && !format) {
        char a[64], b[64];
        int wa = snprintf(a, sizeof a, "%.*f", decimals, first);
        int wb = snprintf(b, sizeof b, "%.*f", decimals, last);
        width = wa > wb ? wa : wb;
    }
    const char *between = "";
    int any = 0;
    if (whole && !format) {
        long long f = (long long)first, s = (long long)step, l = (long long)last;
        for (long long v = f; s > 0 ? v <= l : v >= l; v += s) {
            printf(pad ? "%s%0*lld" : "%s%*lld", between, width, v);
            between = sep;
            any = 1;
        }
    } else {
        for (long k = 0;; k++) {
            double v = first + (double)k * step;
            /* a hair over the end from rounding still counts */
            double eps = fabs(step) * 1e-10;
            if (step > 0 ? v > last + eps : v < last - eps)
                break;
            fputs(between, stdout);
            if (format)
                printf(format, v);
            else
                printf(pad ? "%0*.*f" : "%*.*f", width, decimals, v);
            between = sep;
            any = 1;
        }
    }
    if (any)
        putchar('\n');
    return tool_end(0, 1);
}
