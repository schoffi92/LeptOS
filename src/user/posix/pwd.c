/*
 * Users and groups by name: getpwuid, getpwnam, getgrgid, getgrnam, read
 * from /etc/passwd and /etc/group (owned by root, readable by everyone).
 *
 *   /etc/passwd   name:password:uid:gid:full name:home:shell
 *   /etc/group    name:password:gid:member,member,...
 *
 * The password field is always "x": there are no passwords yet. The files
 * only give numbers names; who a process is comes from the kernel (getuid),
 * and what it may do from the permission bits. Changing a line in
 * /etc/passwd changes what `ls` would print, not who may read a file.
 *
 * As POSIX allows, the result lives in static storage until the next call.
 */

#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "posix.h"

#define LINE_MAX_LEN 256
#define MAX_MEMBERS  16

/* Cut `s` at each ':' into at most `max` fields; returns how many. */
static int split(char *s, char sep, char **fields, int max)
{
    int n = 0;
    fields[n++] = s;
    for (; *s && n < max; s++) {
        if (*s == sep) {
            *s = '\0';
            fields[n++] = s + 1;
        }
    }
    return n;
}

/* A whole number field; -1 if it is not one. */
static long number(const char *s)
{
    char *end;
    long v = strtol(s, &end, 10);
    return (end == s || *end || v < 0) ? -1 : v;
}

static char pw_line[LINE_MAX_LEN];
static struct passwd pw;

/* The first line of /etc/passwd with this name (by_name) or uid. */
static struct passwd *find_user(const char *name, uid_t uid, int by_name)
{
    FILE *f = fopen("/etc/passwd", "r");
    if (!f)
        return NULL;
    struct passwd *found = NULL;
    while (!found && fgets(pw_line, sizeof(pw_line), f)) {
        pw_line[strcspn(pw_line, "\n")] = '\0';
        char *field[7];
        if (pw_line[0] == '#' || split(pw_line, ':', field, 7) != 7)
            continue;                   /* a comment, or not a valid line */
        long u = number(field[2]), g = number(field[3]);
        if (u < 0 || g < 0)
            continue;
        if (by_name ? strcmp(field[0], name) != 0 : (uid_t)u != uid)
            continue;
        pw = (struct passwd){ .pw_name = field[0], .pw_passwd = field[1],
                              .pw_uid = (uid_t)u, .pw_gid = (gid_t)g,
                              .pw_comment = field[4], .pw_gecos = field[4],
                              .pw_dir = field[5], .pw_shell = field[6] };
        found = &pw;
    }
    fclose(f);
    return found;                       /* NULL, errno unchanged: no such user */
}

struct passwd *getpwuid(uid_t uid)
{
    return find_user(NULL, uid, 0);
}

struct passwd *getpwnam(const char *name)
{
    return find_user(name, 0, 1);
}

/* The _r forms: the strings go into the caller's buffer, not ours. Returns
   0 (with *result NULL if there is no such user) or an errno value. */
static int copy_user(const struct passwd *src, struct passwd *pwd, char *buf, size_t buflen,
                     struct passwd **result)
{
    *result = NULL;
    if (!src)
        return 0;
    const char *from[] = { src->pw_name, src->pw_passwd, src->pw_gecos, src->pw_dir, src->pw_shell };
    char *to[5];
    size_t used = 0;
    for (int i = 0; i < 5; i++) {
        size_t n = strlen(from[i]) + 1;
        if (used + n > buflen)
            return ERANGE;
        to[i] = memcpy(buf + used, from[i], n);
        used += n;
    }
    *pwd = *src;
    pwd->pw_name = to[0];
    pwd->pw_passwd = to[1];
    pwd->pw_gecos = pwd->pw_comment = to[2];
    pwd->pw_dir = to[3];
    pwd->pw_shell = to[4];
    *result = pwd;
    return 0;
}

int getpwuid_r(uid_t uid, struct passwd *pwd, char *buf, size_t buflen, struct passwd **result)
{
    return copy_user(find_user(NULL, uid, 0), pwd, buf, buflen, result);
}

int getpwnam_r(const char *name, struct passwd *pwd, char *buf, size_t buflen, struct passwd **result)
{
    return copy_user(find_user(name, 0, 1), pwd, buf, buflen, result);
}

static char gr_line[LINE_MAX_LEN];
static char *members[MAX_MEMBERS + 1];
static struct group gr;

static struct group *find_group(const char *name, gid_t gid, int by_name)
{
    FILE *f = fopen("/etc/group", "r");
    if (!f)
        return NULL;
    struct group *found = NULL;
    while (!found && fgets(gr_line, sizeof(gr_line), f)) {
        gr_line[strcspn(gr_line, "\n")] = '\0';
        char *field[4];
        if (gr_line[0] == '#' || split(gr_line, ':', field, 4) != 4)
            continue;
        long g = number(field[2]);
        if (g < 0 || (by_name ? strcmp(field[0], name) != 0 : (gid_t)g != gid))
            continue;
        int n = field[3][0] ? split(field[3], ',', members, MAX_MEMBERS) : 0;
        members[n] = NULL;
        gr = (struct group){ .gr_name = field[0], .gr_passwd = field[1], .gr_gid = (gid_t)g,
                             .gr_mem = members };
        found = &gr;
    }
    fclose(f);
    return found;
}

struct group *getgrgid(gid_t gid)
{
    return find_group(NULL, gid, 0);
}

struct group *getgrnam(const char *name)
{
    return find_group(name, 0, 1);
}

/* The name of the user running this process (there are no login sessions
   apart from that): glob's "~" uses it. */
char *getlogin(void)
{
    struct passwd *pw = getpwuid(getuid());
    return pw ? pw->pw_name : NULL;
}

/* cuserid (POSIX.1-1990, gone from later editions): the name of the
   process's effective user, in `s` or, if s is NULL, in static storage.
   newlib declares it, and L_cuserid (9), only for _GNU_SOURCE or an
   _XOPEN_SOURCE before 600, as glibc does. LeptOS's names reach 31 bytes,
   but a caller's buffer is promised only L_cuserid bytes: there a longer
   name is cut to 8. Not found: NULL (and s[0] = 0). */
#ifndef L_cuserid
#define L_cuserid 9
#endif
char *cuserid(char *s);

char *cuserid(char *s)
{
    static char own[64];
    struct passwd *pw = getpwuid(geteuid());
    char *to = s ? s : own;
    size_t room = s ? L_cuserid : sizeof own;
    if (!pw) {
        if (s)
            s[0] = 0;
        return NULL;
    }
    snprintf(to, room, "%s", pw->pw_name);
    return to;
}

/* Is this a set-user-ID or set-group-ID program, whose environment came
   from someone with fewer rights? (Its real and effective IDs differ.) */
int issetugid(void)
{
    return getuid() != geteuid() || getgid() != getegid() || posix_started_setid();
}
