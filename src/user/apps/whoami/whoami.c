/*
 * whoami - the name of the user the program runs as (its effective uid).
 */

#include <pwd.h>
#include <stdio.h>
#include <unistd.h>

int main(void)
{
    uid_t uid = geteuid();
    struct passwd *pw = getpwuid(uid);
    if (!pw) {
        fprintf(stderr, "whoami: no name for uid %u\n", (unsigned)uid);
        return 1;
    }
    puts(pw->pw_name);
    return 0;
}
