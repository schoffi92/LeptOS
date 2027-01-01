/*
 * usertest - checks of the account tools at boot (docs/settings.md,
 * "Users").
 *
 * Runs as root (launch.list). With a test account, usertest1, through the
 * real tools and the shell:
 *   1. useradd -p (the password from a pipe): its lines in passwd, group
 *      and shadow, its home, the password checks (lib/auth)
 *   2. usermod -a / -A: in wheel and out again
 *   3. passwd --stdin: the new password checks, the old one does not;
 *      passwd -l locks it
 *   4. refusals: the same name again, a wrong name, removing root,
 *      making the last administrator not one (jack stays in wheel)
 *   5. userdel -r: every line and the home gone; the other accounts and
 *      the files' size as before
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "auth.h"
#include "users.h"

static int failures, checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        printf("usertest: FAIL %s\n", what);
    } else {
        printf("usertest: PASS %s\n", what);
    }
}

/* Run a shell command; its output into out. */
static void sh(const char *cmd, char *out, size_t cap)
{
    out[0] = '\0';
    FILE *p = popen(cmd, "r");
    if (!p)
        return;
    size_t n = fread(out, 1, cap - 1, p);
    out[n] = '\0';
    pclose(p);
}

static long file_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

/* Does path hold text? */
static int holds(const char *path, const char *text)
{
    static char buf[USERS_FILE_MAX + 1];
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    size_t n = fread(buf, 1, USERS_FILE_MAX, f);
    fclose(f);
    buf[n] = '\0';
    return strstr(buf, text) != NULL;
}

int main(void)
{
    static char out[4096];
    const char *T = "usertest1";
    long pw0 = file_size("/etc/passwd"), gr0 = file_size("/etc/group"), sh0 = file_size("/etc/shadow");
    struct users_entry u;
    if (users_get(T, &u) == 0)
        sh("/bin/userdel -r usertest1", out, sizeof out);      /* left by a crash */

    /* 1. a new account */
    sh("echo 'first secret' | /bin/useradd -p usertest1 Test Account 2>&1", out, sizeof out);
    check(strstr(out, "useradd: done") != NULL, "useradd -p says done");
    check(users_get(T, &u) == 0 && u.uid >= 1000 && u.gid == USERS_GID, "usertest1 in /etc/passwd, uid >= 1000, group users");
    check(!strcmp(u.full, "Test Account") && !strcmp(u.home, "/home/usertest1"), "its full name and home");
    check(users_member("users", T) && !users_member("wheel", T), "a member of users, not of wheel");
    struct stat st;
    check(stat("/home/usertest1", &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == u.uid, "its home exists and is its own");
    check(stat("/home/usertest1/Desktop/Settings.desktop", &st) == 0 && st.st_uid == u.uid,
          "with the desktop's icons (/etc/skel), its own too");
    check(auth_check(T, "first secret") == 1, "the password checks");
    check(auth_check(T, "first secreT") == 0, "a wrong password does not");
    check(file_size("/etc/shadow") > 0 && holds("/etc/shadow", "usertest1:pbkdf2-sha256$100000$"), "a PBKDF2 line in /etc/shadow");
    struct stat ss;
    check(stat("/etc/shadow", &ss) == 0 && (ss.st_mode & 0777) == 0600 && ss.st_uid == 0, "/etc/shadow still 0600, root's");

    /* 2. administrator */
    sh("/bin/usermod -a usertest1 2>&1", out, sizeof out);
    check(strstr(out, "usermod: done") && users_member("wheel", T), "usermod -a: in wheel");
    sh("/bin/usermod -A usertest1 2>&1", out, sizeof out);
    check(strstr(out, "usermod: done") && !users_member("wheel", T) && users_member("wheel", "jack"),
          "usermod -A: out of wheel, jack still in");

    /* 3. passwords */
    sh("echo 'second secret' | /bin/passwd --stdin usertest1 2>&1", out, sizeof out);
    check(strstr(out, "passwd: done") && auth_check(T, "second secret") == 1 && auth_check(T, "first secret") == 0,
          "passwd --stdin: the new one checks, the old one not");
    sh("/bin/passwd -l usertest1 2>&1", out, sizeof out);
    check(strstr(out, "passwd: done") && !auth_has_password(T), "passwd -l locks it");

    /* 4. refusals */
    sh("/bin/useradd usertest1 2>&1", out, sizeof out);
    check(strstr(out, "taken") && !strstr(out, "done"), "the same name again is refused");
    sh("/bin/useradd 'Bad Name' 2>&1", out, sizeof out);
    check(!strstr(out, "done") && users_get("Bad Name", &u) < 0, "a wrong name is refused");
    sh("/bin/userdel root 2>&1", out, sizeof out);
    check(!strstr(out, "done") && users_get("root", &u) == 0, "root is not removed");
    int jack_alone = users_member("wheel", "jack");
    sh("/bin/usermod -A jack 2>&1", out, sizeof out);
    check(!jack_alone || (strstr(out, "last administrator") && users_member("wheel", "jack")),
          "the last administrator stays one");

    /* 5. away again */
    sh("/bin/userdel -r usertest1 2>&1", out, sizeof out);
    check(strstr(out, "userdel: done") && users_get(T, &u) < 0, "userdel -r: gone from /etc/passwd");
    check(!holds("/etc/group", T) && !holds("/etc/shadow", T), "and from /etc/group and /etc/shadow");
    check(stat("/home/usertest1", &st) < 0, "its home is gone");
    check(file_size("/etc/passwd") == pw0 && file_size("/etc/group") == gr0 && file_size("/etc/shadow") == sh0,
          "the three files as big as before");
    check(auth_check("jack", "jack") == 1, "jack's password still checks");

    printf("usertest: %s (%d checks, %d failures)\n", failures ? "FAILED" : "all passed", checks, failures);
    return failures ? 1 : 0;
}
