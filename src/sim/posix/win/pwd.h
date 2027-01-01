/* <pwd.h>: the user database (LeptOS's posix/pwd.c reads /etc/passwd). */
#ifndef LX_WIN_PWD_H
#define LX_WIN_PWD_H

#include <stddef.h>
#include <sys/types.h>

struct passwd {
    char *pw_name;
    char *pw_passwd;
    uid_t pw_uid;
    gid_t pw_gid;
    char *pw_gecos;             /* pw_comment: the same (lxhost.h) */
    char *pw_dir;
    char *pw_shell;
};

struct passwd *getpwuid(uid_t uid);
struct passwd *getpwnam(const char *name);
int getpwnam_r(const char *name, struct passwd *pwd, char *buf, size_t size,
               struct passwd **result);
int getpwuid_r(uid_t uid, struct passwd *pwd, char *buf, size_t size,
               struct passwd **result);

#endif
