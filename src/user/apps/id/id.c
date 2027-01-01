/*
 * id - who am I? Prints the user, the group and every group the user is a
 * member of, numbers and names: uid=1000(anna) gid=100(users)
 * groups=100(users),10(wheel).
 *
 *   id [USER]         all that, of USER
 *   id -u [USER]      only the user, -g the group, -G all the groups
 *   id -un [USER]     ... by name (-n, with one of those three)
 *   -r is taken too: the real IDs, which are what it shows anyway
 */

#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* One group: "10(wheel)", or for -G its number or name alone. */
static void put_group(const char *before, int gid, const char *group, int only, int names)
{
    if (only && names)
        printf("%s%s", before, group);
    else if (only)
        printf("%s%d", before, gid);
    else
        printf("%s%d(%s)", before, gid, group);
}

/* gid, and the groups of /etc/group that list name. */
static void put_groups(int gid, const char *first, const char *name, int only, int names)
{
    const char *before = only ? " " : ",";
    put_group("", gid, first, only, names);
    char line[4096];                    /* name:x:gid:member,member */
    FILE *f = fopen("/etc/group", "r");
    while (f && fgets(line, sizeof line, f)) {
        char *save, *group = strtok_r(line, ":\n", &save);
        char *x = strtok_r(NULL, ":\n", &save), *num = strtok_r(NULL, ":\n", &save);
        if (!group || *group == '#' || !x || !num || atoi(num) == gid)
            continue;
        for (char *m; (m = strtok_r(NULL, ",\n", &save)); )
            if (!strcmp(m, name))
                put_group(before, atoi(num), group, only, names);
    }
    if (f)
        fclose(f);
}

int main(int argc, char **argv)
{
    int what = 0, names = 0, bad = 0, c;
    while ((c = getopt(argc, argv, "ugGnr")) != -1) {
        if (c == 'n')
            names = 1;
        else if (c == 'u' || c == 'g' || c == 'G')
            bad |= what && what != c, what = c;
        else if (c != 'r')
            bad = 1;
    }
    if (bad || argc - optind > 1 || (names && !what)) {
        fprintf(stderr, "usage: id [-u | -g | -G] [-n] [user]\n");
        return 2;
    }
    const char *user = argv[optind];
    struct passwd *pw = user ? getpwnam(user) : getpwuid(getuid());
    if (user && !pw) {
        fprintf(stderr, "id: %s: no such user\n", user);
        return 1;
    }
    int uid = user ? (int)pw->pw_uid : (int)getuid(), gid = user ? (int)pw->pw_gid : (int)getgid();
    char name[64], group[64];
    snprintf(name, sizeof name, "%s", pw ? pw->pw_name : "?");
    struct group *gr = getgrgid((gid_t)gid);
    snprintf(group, sizeof group, "%s", gr ? gr->gr_name : "?");
    if (what == 'u') {
        if (names)
            printf("%s", name);
        else
            printf("%d", uid);
    } else if (what == 'g') {
        put_group("", gid, group, 1, names);
    } else if (what == 'G') {
        put_groups(gid, group, name, 1, names);
    } else {
        printf("uid=%d(%s) gid=%d(%s) groups=", uid, name, gid, group);
        put_groups(gid, group, name, 0, 0);
    }
    printf("\n");
    return 0;
}
