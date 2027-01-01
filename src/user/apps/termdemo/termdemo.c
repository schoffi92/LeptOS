/*
 * termdemo - something to run in the terminal window until there is a
 * shell. An ordinary POSIX program: stdin and stdout are the terminal.
 *
 *   colors   the 16 colours, plain and inverse
 *   keys     raw mode: shows the bytes each key sends (q ends)
 *   lines    100 numbered lines (Shift+PgUp to look back)
 *   size     the terminal's size
 *   clear    clears the screen
 *   whoami   who this runs as
 *   exit     (or Ctrl-D) ends
 */

#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <sys/termios.h>
#include <unistd.h>

static void colors(void)
{
    for (int bright = 0; bright < 2; bright++) {
        for (int c = 0; c < 8; c++)
            printf("\x1b[%dm color %-2d\x1b[0m", (bright ? 90 : 30) + c, bright * 8 + c);
        printf("\n");
        for (int c = 0; c < 8; c++)
            printf("\x1b[%dm\x1b[%dm color %-2d\x1b[0m", bright ? 30 : 97,
                   (bright ? 100 : 40) + c, bright * 8 + c);
        printf("\n");
    }
    printf("\x1b[1mbold\x1b[0m  \x1b[7minverse\x1b[0m  normal\n");
}

/* Raw mode: no line editing, no echo; every key at once. */
static void keys(void)
{
    struct termios saved, raw;
    if (tcgetattr(0, &saved) != 0) {
        printf("not a terminal\n");
        return;
    }
    raw = saved;
    cfmakeraw(&raw);
    tcsetattr(0, TCSANOW, &raw);
    printf("Raw mode: press keys, q to stop.\r\n");
    for (;;) {
        unsigned char buf[16];
        ssize_t n = read(0, buf, sizeof(buf));
        if (n <= 0 || (n == 1 && buf[0] == 'q'))
            break;
        printf("%zd byte(s):", n);
        for (ssize_t i = 0; i < n; i++)
            printf(" %02X", buf[i]);
        printf("\r\n");                 /* raw: no \n -> \r\n for us */
        fflush(stdout);
    }
    tcsetattr(0, TCSANOW, &saved);
    printf("Back to line mode.\n");
}

int main(void)
{
    printf("\x1b[2J\x1b[H\x1b[1;96mLeptOS terminal\x1b[0m - termdemo, until there is a shell.\n"
           "Commands: colors keys lines size clear whoami exit\n\n");
    char line[128];
    for (;;) {
        printf("\x1b[92mtermdemo\x1b[0m> ");
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin)) {
            printf("\nend of input\n");
            break;
        }
        line[strcspn(line, "\n")] = '\0';
        if (!strcmp(line, "colors")) {
            colors();
        } else if (!strcmp(line, "keys")) {
            keys();
        } else if (!strcmp(line, "lines")) {
            for (int i = 1; i <= 100; i++)
                printf("line %3d %.*s\n", i, i % 60, "------------------------------------------------------------");
        } else if (!strcmp(line, "size")) {
            struct winsize ws;
            if (tcgetwinsize(0, &ws) == 0)
                printf("%u columns, %u rows\n", ws.ws_col, ws.ws_row);
        } else if (!strcmp(line, "clear")) {
            printf("\x1b[2J\x1b[H");
        } else if (!strcmp(line, "whoami")) {
            struct passwd *pw = getpwuid(getuid());
            printf("%s (uid %d)\n", pw ? pw->pw_name : "?", (int)getuid());
        } else if (!strcmp(line, "exit")) {
            break;
        } else if (line[0]) {
            printf("unknown: '%s'\n", line);
        }
    }
    return 0;
}
