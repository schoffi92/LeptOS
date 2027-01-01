/*
 * chown - change a file's owner and/or group.
 *
 *   chown jack file          set the owner
 *   chown jack:users file    set owner and group
 *   chown :users file        set the group only
 *
 * Names are looked up in /etc/passwd and /etc/group; a number is taken as is.
 * The server lets only root give a file away; a plain user may change the
 * group of their own file to a group they are in.
 */

#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--")) {       /* the end of the options */
        argv++;
        argc--;
    }
    if (argc < 3) {
        fprintf(stderr, "usage: chown user[:group] file ...\n");
        return 1;
    }

    char spec[64];
    snprintf(spec, sizeof spec, "%s", argv[1]);

    uid_t uid = (uid_t)-1;              /* -1: leave unchanged */
    gid_t gid = (gid_t)-1;

    char *colon = strchr(spec, ':');
    char *ustr = spec, *gstr = NULL;
    if (colon) {
        *colon = '\0';
        gstr = colon + 1;
        if (*gstr == '\0') gstr = NULL;
    }

    if (*ustr) {
        struct passwd *pw = getpwnam(ustr);
        if (pw) uid = pw->pw_uid;
        else {
            char *e; long v = strtol(ustr, &e, 10);
            if (*e != '\0') { fprintf(stderr, "chown: no such user: %s\n", ustr); return 1; }
            uid = (uid_t)v;
        }
    }
    if (gstr) {
        struct group *gr = getgrnam(gstr);
        if (gr) gid = gr->gr_gid;
        else {
            char *e; long v = strtol(gstr, &e, 10);
            if (*e != '\0') { fprintf(stderr, "chown: no such group: %s\n", gstr); return 1; }
            gid = (gid_t)v;
        }
    }

    int rc = 0;
    for (int i = 2; i < argc; i++) {
        if (chown(argv[i], uid, gid) != 0) {
            fprintf(stderr, "chown: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}
