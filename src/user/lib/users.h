/*
 * users.h - the accounts: /etc/passwd, /etc/group and /etc/shadow, read
 * and changed safely.
 *
 *   /etc/passwd   name:x:uid:gid:full name:home:shell     (everyone reads)
 *   /etc/group    name:x:gid:member,member,...            (everyone reads)
 *   /etc/shadow   name:pbkdf2-sha256$iterations$salt$hash, or name:! for
 *                 a locked account (root only; lib/auth.h checks it)
 *
 * A person's account has a uid from 1000 up, the group users (100) and a
 * home /home/<name>. An administrator is a member of wheel: sudo lets them
 * run programs as root.
 *
 * Every change writes a whole new file beside the old one and renames it
 * over it, so a reader never sees half a file and a crash leaves the old
 * one. A change touching several files checks first that all of it fits,
 * then writes shadow, group, passwd in that order (an account appears when
 * its passwd line does). Only root may write the files.
 *
 * Shared by the tools (passwd, useradd, userdel, usermod), the Users window
 * and sudod (a user changing their own password). It uses the fs_ calls, so
 * native programs and POSIX ones can both link it.
 */
#ifndef USERS_H
#define USERS_H

#include <stddef.h>
#include <stdint.h>

#define USERS_NAME_MAX     32           /* with its terminating 0 */
#define USERS_FULL_MAX     64
#define USERS_PASSWORD_MAX 63           /* what the trusted prompt can take */
#define USERS_FILE_MAX     4096         /* what the readers (greeter, sudod, auth) take */
#define USERS_MAX          16           /* people's accounts: what the greeter lists */
#define USERS_FIRST_UID    1000
#define USERS_GID          100          /* the group users */

struct users_entry {
    char name[USERS_NAME_MAX];
    uint32_t uid, gid;
    char full[USERS_FULL_MAX];
    char home[128];
};

/* Every account in /etc/passwd, in its order: how many (at most max), or
   a RAT_E* error. */
int users_list(struct users_entry *out, int max);
/* One account: 0, or RAT_ENOENT. */
int users_get(const char *name, struct users_entry *u);
/* Is name a member of group in /etc/group? 1 or 0. */
int users_member(const char *group, const char *name);

/* A name: 1 to 31 of a-z, 0-9, _ and -, starting with a letter or _. */
int users_name_ok(const char *name);
/* A full name: no ':' or line break, shorter than USERS_FULL_MAX. */
int users_full_ok(const char *full);
/* A password: 1 to USERS_PASSWORD_MAX characters, no line break. */
int users_password_ok(const char *password);

/* The changes (root). 0, or:
     RAT_EINVAL   a wrong name, full name or password
     RAT_EEXIST   users_add: the name is taken
     RAT_ENOENT   no such account
     RAT_EPERM    not a person's account (uid below 1000: root, ...)
     RAT_EBUSY    it would leave no administrator (nobody could use sudo)
     RAT_ENOSPC   too many accounts, or a file would grow too big
   or an error from the filesystem. */

/* A new account: the next free uid from 1000, group users (and wheel if
   admin), home /home/<name> (made, theirs; a new one gets what is in
   /etc/skel: the desktop's icons). password NULL: locked until one is set. */
int64_t users_add(const char *name, const char *full, int admin, const char *password);
/* The account away: its lines, its group memberships; with remove_home its
   home too, if that is /home/<name>. */
int64_t users_remove(const char *name, int remove_home);
/* In wheel or not. */
int64_t users_set_admin(const char *name, int admin);
/* In the group audio or not: may add sound nodes and link them (docs/sound.md,
   "The audio graph"). The first person's account gets it from users_add. */
int64_t users_set_audio(const char *name, int member);

/* In the group virt or not: may have virtual machines (rat/virt.h). An
   /etc/group from before that group gets its line. */
int64_t users_set_virt(const char *name, int member);
/* A new password (a new salt, PBKDF2); NULL locks the account. */
int64_t users_set_password(const char *name, const char *password);

/* The first start of an installed system (docs/install.md, "The first
   start"). The accounts the disc's system comes with have passwords anyone
   can look up, so while the file USERS_FIRSTRUN is there the login screen
   asks for a person's name and password before anything else. users_first
   makes the disc's user that person: the same uid and groups, the home (with
   whatever was set or saved from the disc) moved to /home/<name>. The other
   accounts of the disc go, so does autologin, and last the file. Cut off half
   way, it can be done again. */
#define USERS_FIRSTRUN "/etc/firstrun"
#define USERS_DISC     "jack"           /* the disc's user, */
int64_t users_first(const char *name, const char *full, const char *password);
/* Is name the disc's user, still with the password the disc gives them?
   Then prompts may say it: it is no secret, and nobody else tells. Root. */
int users_disc_password(const char *name);

/* An error from above in English words, for the tools. */
const char *users_error(int64_t err);

#endif
