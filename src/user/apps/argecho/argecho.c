/*
 * argecho - prints its command line, the GREETING environment variable and
 * its working directory, and a line to standard error; the exit code is
 * argc. posixtest starts it with posix_spawn to check what a child gets
 * from its parent.
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    printf("argc = %d:", argc);
    for (int i = 0; i < argc; i++)
        printf(" [%s]", argv[i]);
    printf("\n");

    const char *greeting = getenv("GREETING");
    char cwd[64];
    printf("GREETING=%s cwd=%s\n", greeting ? greeting : "(none)",
           getcwd(cwd, sizeof(cwd)) ? cwd : "?");
    fprintf(stderr, "argecho: this went to stderr\n");
    return argc;
}
