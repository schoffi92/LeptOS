/*
 * getpass() - read a password without showing it.
 *
 * The prompt goes to stderr; the line is read from stdin with the
 * terminal's echo off (termios ECHO), then echo is put back and a newline
 * printed, since the user's Enter was not shown. The newline is not kept.
 *
 * As the BSDs and glibc do, but on stdin rather than /dev/tty (LeptOS has
 * no controlling terminal device). When stdin is not a terminal the line
 * is read as it is: a script can pipe a password in.
 *
 * The result is a static buffer, overwritten by the next call: copy it,
 * and wipe it when done. Lines longer than the buffer are cut, the rest of
 * the line read and dropped.
 */
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#define GETPASS_MAX 256

char *getpass(const char *prompt)
{
    static char buf[GETPASS_MAX];
    struct termios old, quiet;
    int restore = isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &old) == 0;

    fputs(prompt, stderr);
    fflush(stderr);
    if (restore) {
        quiet = old;
        quiet.c_lflag &= ~(tcflag_t)ECHO;
        tcsetattr(STDIN_FILENO, TCSANOW, &quiet);
    }

    size_t n = 0;
    int c, got = 0;
    while ((c = getchar()) != EOF && c != '\n') {
        got = 1;
        if (c != '\r' && n < sizeof buf - 1)
            buf[n++] = (char)c;
    }
    buf[n] = 0;

    if (restore) {
        tcsetattr(STDIN_FILENO, TCSANOW, &old);
        fputc('\n', stderr);
    }
    if (c == EOF && !got && n == 0) {
        clearerr(stdin);
        return NULL;
    }
    return buf;
}
