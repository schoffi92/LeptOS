/*
 * The POSIX functions newlib does not provide for a new operating system:
 * posix_spawn, waitpid, clocks and sleeping, terminal settings, and mmap.
 * (The working directory is in syscalls.c, with the paths.)
 */

#include <errno.h>
#include <stdarg.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/termios.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <rat/rtc.h>
#include <rat/setid.h>
#include "rat.h"
#include "fs.h"
#include "posix.h"

/* ------------------------------------------------------------------------ */
/* posix_spawn and waitpid                                                  */
/* ------------------------------------------------------------------------ */

/* Read a whole file into memory from the filesystem. */
static void *load_file(const char *name, size_t *size_out, int *err)
{
    struct fs_stat st;
    int64_t file = fs_open(name, FS_READ_ACCESS, 0, &st);
    if (file < 0) {
        *err = posix_errno(file);
        return NULL;
    }
    /* Only what has an x bit for us is a program. (We still need r too:
       the kernel reads no files, so we load the bytes ourselves.) */
    if (!posix_may(&st, X_OK)) {
        fs_close((uint32_t)file);
        *err = EACCES;
        return NULL;
    }
    uint64_t size = st.size, done = 0;
    char *buf = malloc(size ? size : 1);
    *err = buf ? 0 : ENOMEM;
    while (buf && done < size) {
        int64_t n = fs_read((uint32_t)file, done, buf + done, size - done);
        if (n <= 0) {
            free(buf);
            buf = NULL;
            *err = n < 0 ? posix_errno(n) : EIO;
        }
        done += n > 0 ? (uint64_t)n : 0;
    }
    fs_close((uint32_t)file);
    *size_out = size;
    return buf;
}

/*
 * A program with a set-user-ID or set-group-ID bit: the set-ID helper
 * (rat/setid.h) reads it for us, as root, into shared memory we may only
 * read, and has the kernel give our next exec or spawn of those bytes the
 * file's IDs. NULL with *err 0: run it as an ordinary program (not on the
 * root volume, or the helper is not there); with *err set: refused.
 */
static void *setid_image(const char *name, size_t *size_out, int *err)
{
    *err = 0;
#ifdef RAT_SIM
    (void)name, (void)size_out;
    return NULL;                        /* the simulator's programs are the host's */
#else
    static int64_t helper = -1;
    if (helper < 0)
        helper = sys_lookup(SETID_SERVICE);
    size_t len = strlen(name);
    struct setid_reply rp;
    int64_t n = helper < 0 ? helper : sys_call((uint64_t)helper, name, len, &rp, sizeof(rp));
    if (n < (int64_t)sizeof(rp) || rp.status == RAT_EPERM)
        return NULL;
    if (rp.status < 0) {
        *err = posix_errno(rp.status);
        return NULL;
    }
    int64_t address = sys_shm_map(rp.shm);
    if (address < 0) {
        *err = ENOMEM;
        return NULL;
    }
    *size_out = rp.size;
    return (void *)(uintptr_t)address;
#endif
}

/* A program's bytes: through the set-ID helper if the file has a set-ID
   bit (*mapped 1: give it back with drop_image), else read as usual. */
static void *load_program_file(const char *name, size_t *size_out, int *err, int *mapped)
{
    struct fs_stat st;
    *mapped = 0;
    if (fs_stat(name, &st) == 0 && st.type == FS_TYPE_FILE && (st.mode & 06000)) {
        void *image = setid_image(name, size_out, err);
        if (image && *size_out >= 2 && !memcmp(image, "#!", 2)) {
            sys_shm_unmap((uint64_t)(uintptr_t)image);  /* scripts: never set-ID */
            image = NULL;
        } else if (image) {
            *mapped = 1;
            return image;
        } else if (*err) {
            return NULL;
        }
    }
    return load_file(name, size_out, err);
}

static void drop_image(void *image, int mapped)
{
    if (mapped)
        sys_shm_unmap((uint64_t)(uintptr_t)image);
    else
        free(image);
}

/* File actions, applied in order to the child's copy of our descriptors. */
enum { FA_OPEN, FA_DUP2, FA_CLOSE, FA_TCSETPGRP };

#define MAX_FILE_ACTIONS 16

struct __posix_spawn_file_actions {
    int count;
    struct {
        int op, fd, newfd, flags;
        mode_t mode;
        char *path;
    } a[MAX_FILE_ACTIONS];
};

int posix_spawn_file_actions_init(posix_spawn_file_actions_t *fa)
{
    *fa = calloc(1, sizeof(**fa));
    return *fa ? 0 : ENOMEM;
}

int posix_spawn_file_actions_destroy(posix_spawn_file_actions_t *fa)
{
    if (*fa)
        for (int i = 0; i < (*fa)->count; i++)
            free((*fa)->a[i].path);
    free(*fa);
    *fa = NULL;
    return 0;
}

static int add_action(posix_spawn_file_actions_t *fa, int op, int fd, int newfd,
                      const char *path, int flags, mode_t mode)
{
    if (!fa || !*fa)
        return EINVAL;
    if (fd < 0 || newfd < 0)
        return EBADF;
    if ((*fa)->count == MAX_FILE_ACTIONS)
        return ENOMEM;
    char *copy = NULL;
    if (path && !(copy = strdup(path)))
        return ENOMEM;
    (*fa)->a[(*fa)->count++] = (typeof((*fa)->a[0])){ op, fd, newfd, flags, mode, copy };
    return 0;
}

int posix_spawn_file_actions_addopen(posix_spawn_file_actions_t *fa, int fd, const char *path,
                                     int flags, mode_t mode)
{
    return add_action(fa, FA_OPEN, fd, 0, path, flags, mode);
}

int posix_spawn_file_actions_adddup2(posix_spawn_file_actions_t *fa, int fd, int newfd)
{
    return add_action(fa, FA_DUP2, fd, newfd, NULL, 0, 0);
}

int posix_spawn_file_actions_addclose(posix_spawn_file_actions_t *fa, int fd)
{
    return add_action(fa, FA_CLOSE, fd, 0, NULL, 0, 0);
}

/* glibc's: the child's process group becomes the foreground group of the
   terminal 'tcfd' before the child runs, so a job a shell starts in front
   never reads before it owns the terminal. Here tcfd is one of ours (the
   caller's), not the child's: the shell passes its own terminal. */
int posix_spawn_file_actions_addtcsetpgrp_np(posix_spawn_file_actions_t *fa, int tcfd)
{
    return add_action(fa, FA_TCSETPGRP, tcfd, 0, NULL, 0, 0);
}

#ifndef RAT_SIM
/* Attributes: the child's process group or session, and its signals
   (those set back to their default, the blocked set it starts with).
   posix_spawn starts every child suspended, so they are all set before
   its first instruction. POSIX_SPAWN_RESETIDS changes nothing: a child
   acts for whoever started it. Scheduling: there is one policy. */
struct __posix_spawnattr {
    short flags;
    pid_t pgroup;
    sigset_t sigdefault, sigmask;
    int as_user;                /* posix_spawnattr_setuser_np */
    uid_t uid;
    gid_t gid;
};

int posix_spawnattr_init(posix_spawnattr_t *attr)
{
    *attr = calloc(1, sizeof **attr);
    return *attr ? 0 : ENOMEM;
}

int posix_spawnattr_destroy(posix_spawnattr_t *attr)
{
    free(*attr);
    *attr = NULL;
    return 0;
}

int posix_spawnattr_setflags(posix_spawnattr_t *attr, short flags)
{
    if (flags & ~(POSIX_SPAWN_RESETIDS | POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGDEF |
                  POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSID))
        return EINVAL;
    (*attr)->flags = flags;
    return 0;
}

int posix_spawnattr_getflags(const posix_spawnattr_t *attr, short *flags)
{
    *flags = (*attr)->flags;
    return 0;
}

int posix_spawnattr_setpgroup(posix_spawnattr_t *attr, pid_t pgroup)
{
    (*attr)->pgroup = pgroup;
    return 0;
}

int posix_spawnattr_getpgroup(const posix_spawnattr_t *attr, pid_t *pgroup)
{
    *pgroup = (*attr)->pgroup;
    return 0;
}

int posix_spawnattr_setsigdefault(posix_spawnattr_t *attr, const sigset_t *set)
{
    (*attr)->sigdefault = *set;
    return 0;
}

int posix_spawnattr_getsigdefault(const posix_spawnattr_t *attr, sigset_t *set)
{
    *set = (*attr)->sigdefault;
    return 0;
}

int posix_spawnattr_setsigmask(posix_spawnattr_t *attr, const sigset_t *set)
{
    (*attr)->sigmask = *set;
    return 0;
}

int posix_spawnattr_getsigmask(const posix_spawnattr_t *attr, sigset_t *set)
{
    *set = (*attr)->sigmask;
    return 0;
}

/* LeptOS's: the child acts for uid/gid (RAT_SPAWN_AS; only root may ask,
   and the child never runs as root). The daemon manager starts daemons
   as their users this way. */
int posix_spawnattr_setuser_np(posix_spawnattr_t *attr, uid_t uid, gid_t gid)
{
    (*attr)->as_user = 1;
    (*attr)->uid = uid;
    (*attr)->gid = gid;
    return 0;
}

static int spawn_as(const posix_spawnattr_t *attrp, uint64_t *uid, uint64_t *gid)
{
    const struct __posix_spawnattr *a = attrp ? *attrp : NULL;
    if (!a || !a->as_user)
        return 0;
    *uid = a->uid;
    *gid = a->gid;
    return 1;
}

/* Before the suspended child runs: 0 or an error number. */
static int apply_attr(const posix_spawnattr_t *attrp, uint64_t child)
{
    const struct __posix_spawnattr *a = attrp ? *attrp : NULL;
    if (!a)
        return 0;
    int64_t r = 0;
    if (a->flags & POSIX_SPAWN_SETSID)
        r = sys_procctl(RAT_PROC_SETSID, child, 0);
    else if (a->flags & POSIX_SPAWN_SETPGROUP)
        r = sys_procctl(RAT_PROC_SETPGID, child, (uint64_t)a->pgroup);
    if (r >= 0 && (a->flags & POSIX_SPAWN_SETSIGDEF))
        r = sys_procctl(RAT_PROC_SIGDEFAULT, child, (uint64_t)a->sigdefault);
    if (r >= 0 && (a->flags & POSIX_SPAWN_SETSIGMASK))
        r = sys_procctl(RAT_PROC_SIGMASK, child, (uint64_t)a->sigmask);
    return r < 0 ? (r == RAT_EPERM ? EPERM : posix_errno(r)) : 0;
}
#else
int posix_spawnattr_init(posix_spawnattr_t *attr)
{
    *attr = NULL;
    return 0;
}

int posix_spawnattr_destroy(posix_spawnattr_t *attr)
{
    *attr = NULL;
    return 0;
}

static int apply_attr(const posix_spawnattr_t *attrp, uint64_t child)
{
    (void)child;
    return attrp && *attrp ? ENOSYS : 0;
}

static int spawn_as(const posix_spawnattr_t *attrp, uint64_t *uid, uint64_t *gid)
{
    (void)attrp, (void)uid, (void)gid;
    return 0;
}
#endif

/* Variables only the POSIX layer uses to start a child; programs never
   see them (posix_start takes them out of the environment). */
#define FDS_VAR   "RAT_FDS="
#define CWD_VAR   "RAT_CWD="
#define UMASK_VAR "RAT_UMASK="
/* The program's own path, for ld.so: a pack's libraries ($ORIGIN in its
   RUNPATH, ldso.c). ld.so believes it only if the file is the program. */
#define EXE_VAR   "RAT_EXE="
/* After exec: what the new program undoes for the descriptors the old one
   left out (posix_exec_fds). */
#define DROP_VAR  "RAT_DROP="

static int starts_with(const char *s, const char *prefix)
{
    return !strncmp(s, prefix, strlen(prefix));
}

static int is_startup_var(const char *s)
{
    return starts_with(s, FDS_VAR) || starts_with(s, CWD_VAR) || starts_with(s, UMASK_VAR) ||
           starts_with(s, EXE_VAR) || starts_with(s, DROP_VAR);
}

/* Append one string (with its 0) to the block being built. */
static int block_add(char *block, size_t *len, const char *s)
{
    size_t n = strlen(s) + 1;
    if (*len + n > RAT_ARGS_MAX)
        return E2BIG;
    memcpy(block + *len, s, n);
    *len += n;
    return 0;
}

/*
 * The block of strings a new program gets (spawn and exec): its arguments,
 * then the environment without our startup variables, then those as this
 * program image means them: the working directory and umask when not the
 * defaults, the program's path for ld.so, the descriptors (fds, "" for
 * the default) and, after exec, what to undo (drop, "" for nothing).
 */
static int build_block(char *block, size_t *len, uint64_t *argc_out, uint64_t *envc_out,
                       char *const argv[], char *const envp[], const char *name,
                       const char *fds, const char *drop)
{
    int err = 0;
    uint64_t argc = 0, envc = 0;
    for (; argv[argc] && !err; argc++)
        err = block_add(block, len, argv[argc]);
    for (int i = 0; envp[i] && !err; i++) {
        if (is_startup_var(envp[i]))
            continue;                   /* ours, from our own parent */
        err = block_add(block, len, envp[i]);
        envc++;
    }
    char var[FS_PATH_MAX + 16];
    if (!err && strcmp(posix_cwd(), "/") != 0) {
        snprintf(var, sizeof(var), "%s%s", CWD_VAR, posix_cwd());
        err = block_add(block, len, var);
        envc++;
    }
    if (!err && posix_umask() != 022) {     /* 022 is what a child starts with */
        snprintf(var, sizeof(var), "%s%03o", UMASK_VAR, (unsigned)posix_umask());
        err = block_add(block, len, var);
        envc++;
    }
    if (!err) {
        snprintf(var, sizeof(var), "%s%s", EXE_VAR, name);
        err = block_add(block, len, var);
        envc++;
    }
    const char *prefix[2] = { FDS_VAR, DROP_VAR };
    const char *value[2] = { fds, drop };
    for (int i = 0; i < 2 && !err; i++) {
        if (!value[i][0])
            continue;
        size_t n = strlen(prefix[i]) + strlen(value[i]) + 1;
        char *v = malloc(n);
        if (!v)
            return ENOMEM;
        snprintf(v, n, "%s%s", prefix[i], value[i]);
        err = block_add(block, len, v);
        free(v);
        envc++;
    }
    if (!err && (argc > RAT_ARGC_MAX || envc > RAT_ENVC_MAX))
        err = E2BIG;
    *argc_out = argc;
    *envc_out = envc;
    return err;
}

/*
 * A script: "#!interpreter [one argument]" on its first line. The
 * interpreter is started instead, with the argument (if any) and the
 * script's path in front of the script's own arguments, as on Unix:
 * "#!/bin/sh" makes "./run.sh a b" into "/bin/sh ./run.sh a b". `line`
 * holds the interpreter's name and argument; *args_out (malloc'd, the
 * caller frees it) the new argv.
 */
static int script_args(const char *name, const char *image, size_t size,
                       char *const argv[], char line[256], char ***args_out)
{
    size_t n = 0;
    for (size_t i = 2; i < size && image[i] != '\n' && n < 255; i++)
        line[n++] = image[i];
    line[n] = '\0';
    char *interp = line;
    while (*interp == ' ' || *interp == '\t')
        interp++;
    char *arg = interp + strcspn(interp, " \t\r");
    if (*arg) {
        *arg++ = '\0';
        while (*arg == ' ' || *arg == '\t')
            arg++;
        arg[strcspn(arg, "\r")] = '\0';
        size_t al = strlen(arg);
        while (al && (arg[al - 1] == ' ' || arg[al - 1] == '\t'))
            arg[--al] = '\0';
    }
    if (!*interp)
        return ENOEXEC;
    int argc = 0;
    while (argv && argv[argc])
        argc++;
    char **args = malloc(((size_t)argc + 4) * sizeof(*args));
    if (!args)
        return ENOMEM;
    int k = 0;
    args[k++] = interp;
    if (*arg)
        args[k++] = arg;
    args[k++] = (char *)name;
    for (int i = 1; i < argc; i++)
        args[k++] = argv[i];
    args[k] = NULL;
    *args_out = args;
    return 0;
}

/*
 * Start `path` as a child process. The kernel reads no files, so this
 * loads the ELF file through the filesystem and passes the bytes to the
 * spawn system call, with one block of strings: the arguments, then the
 * environment. Into the environment go two variables of our own: the
 * child's descriptor table (after the file actions) and our working
 * directory, which the child's startup code takes back out.
 *
 * envp NULL means "our own environment" (POSIX wants an array; most
 * callers pass environ anyway). Attributes: see apply_attr. Like the real thing, it returns an
 * error number instead of setting errno.
 */
static int spawn(pid_t *pid, const char *path, const posix_spawn_file_actions_t *file_actions,
                 char *const argv[], char *const envp[], int depth,
                 const posix_spawnattr_t *attrp, const char *program);

/* The program file the kernel keeps for a process (RAT_PROC_GETPATH):
   0 when it does not fit, rather than refusing to start it. */
static uint64_t program_path(const char *p)
{
    return strlen(p) < RAT_PROC_PATH_MAX ? (uint64_t)(uintptr_t)p : 0;
}

int posix_spawn(pid_t *pid, const char *path,
                const posix_spawn_file_actions_t *file_actions,
                const posix_spawnattr_t *attrp,
                char *const argv[], char *const envp[])
{
    return spawn(pid, path, file_actions, argv, envp, 0, attrp, NULL);
}

/* A script (script_args): its interpreter is started instead. One that is
   itself a script is followed, four deep at most. */
static int spawn_script(pid_t *pid, const char *name, const char *image, size_t size,
                        const posix_spawn_file_actions_t *file_actions,
                        char *const argv[], char *const envp[], int depth,
                        const posix_spawnattr_t *attrp, const char *program)
{
    if (depth >= 4)
        return ELOOP;
    char line[256];
    char **args;
    int err = script_args(name, image, size, argv, line, &args);
    if (err)
        return err;
    err = spawn(pid, args[0], file_actions, args, envp, depth + 1, attrp, program);
    free(args);
    return err;
}

static int spawn(pid_t *pid, const char *path, const posix_spawn_file_actions_t *file_actions,
                 char *const argv[], char *const envp[], int depth,
                 const posix_spawnattr_t *attrp, const char *program)
{

    char name[FS_PATH_MAX];
    if (posix_path(path, name) < 0)
        return errno;
    const char *base = strrchr(name, '/') + 1;

    char *const default_argv[] = { (char *)base, NULL };
    if (!argv || !argv[0])
        argv = default_argv;
    if (!envp)
        envp = environ;

    uint64_t as_uid = 0, as_gid = 0;
    int as = spawn_as(attrp, &as_uid, &as_gid);

    /* The child's descriptors: ours, changed by the file actions. Files
       keep one offset with ours, in memory we share with the child -- but
       not with another user's program, which must not write to ours. */
    int share = !as;
#ifndef RAT_SIM
    if (posix_started_setid())
        share = 0;
#endif
    struct posix_fd_plan *plan = posix_fd_plan_new(share);
    if (!plan)
        return ENOMEM;
    int err = 0;
    const struct __posix_spawn_file_actions *fa = file_actions ? *file_actions : NULL;
    for (int i = 0; fa && i < fa->count && !err; i++) {
        if (fa->a[i].op == FA_OPEN)
            err = posix_fd_plan_open(plan, fa->a[i].fd, fa->a[i].path, fa->a[i].flags,
                                     fa->a[i].mode);
        else if (fa->a[i].op == FA_DUP2)
            err = posix_fd_plan_dup2(plan, fa->a[i].fd, fa->a[i].newfd);
        else if (fa->a[i].op == FA_CLOSE)
            err = posix_fd_plan_close(plan, fa->a[i].fd);
    }
    if (!err)
        err = posix_fd_plan_finish(plan);   /* close-on-exec; pipes to the pty service */
    char fds_value[1536];
    if (!err && posix_fd_plan_encode(plan, fds_value, sizeof(fds_value)) < 0)
        err = E2BIG;
    if (err) {
        posix_fd_plan_free(plan);
        return err;
    }

    /* One block: arguments, then the environment. */
    char *block = malloc(RAT_ARGS_MAX);
    if (!block) {
        posix_fd_plan_free(plan);
        return ENOMEM;
    }
    size_t len = 0;
    uint64_t argc = 0, envc = 0;
    err = build_block(block, &len, &argc, &envc, argv, envp, name, fds_value, "");
    if (err) {
        free(block);
        posix_fd_plan_free(plan);
        return err;
    }

    size_t image_size = 0;
    int mapped;
    void *image = load_program_file(name, &image_size, &err, &mapped);
    if (!image) {
        free(block);
        posix_fd_plan_free(plan);
        return err;
    }
    if (image_size >= 2 && !memcmp(image, "#!", 2)) {
        free(block);
        posix_fd_plan_free(plan);
        err = spawn_script(pid, name, image, image_size, file_actions, argv, envp, depth, attrp,
                           program ? program : name);
        free(image);
        return err;
    }

    /* The process name the kernel shows: the file name, cut to 15. */
    char short_name[16];
    strncpy(short_name, base, sizeof(short_name) - 1);
    short_name[sizeof(short_name) - 1] = '\0';

    /* Suspended: the child's open files are handles of the filesystem
       server, which only their owner can use. The child gets copies under
       the same numbers (those RAT_FDS names) before it runs. */
    const uint64_t *keep = posix_fd_plan_keep(plan);
    struct rat_spawn rs = {
        .image = (uint64_t)(uintptr_t)image, .image_size = image_size,
        .name = (uint64_t)(uintptr_t)short_name, .args = (uint64_t)(uintptr_t)block,
        .args_size = len, .argc = argc, .envc = envc,
        .flags = RAT_SPAWN_SUSPENDED | (as ? RAT_SPAWN_AS : 0) |
                 (keep ? RAT_SPAWN_KEEP : 0),
        .uid = as_uid, .gid = as_gid,
        .path = program_path(program ? program : name),  /* a script: the script */
    };
    if (keep)
        memcpy(rs.keep, keep, sizeof(rs.keep));
    int64_t child = sys_spawn_full(&rs);
    drop_image(image, mapped);
    free(block);
    if (child < 0) {
        posix_fd_plan_free(plan);
        return child == RAT_EINVAL ? ENOEXEC : posix_errno(child);
    }
    err = posix_fd_plan_grant(plan, (uint64_t)child);
    int aerr = apply_attr(attrp, (uint64_t)child);
#ifndef RAT_SIM
    for (int i = 0; fa && i < fa->count && !aerr; i++) {
        if (fa->a[i].op != FA_TCSETPGRP)
            continue;
        int64_t pg = sys_procctl(RAT_PROC_GETPGID, (uint64_t)child, 0);
        if (pg < 0 || tcsetpgrp(fa->a[i].fd, (pid_t)pg) != 0)
            aerr = pg < 0 ? posix_errno(pg) : errno;
    }
#endif
    if (aerr) {                         /* refused: ended before it runs */
        sys_resume((uint64_t)child);    /* (a suspended one is not reaped) */
        sys_kill((uint64_t)child);
        sys_wait((uint64_t)child);
        posix_fd_plan_free(plan);
        return aerr;
    }

    posix_fd_plan_free(plan);           /* our copies of what addopen opened */

    /* Started even if a grant failed (it cannot be taken back now): it then
       finds those descriptors closed. The caller gets the pid either way,
       so it can still wait for the child. */
    sys_resume((uint64_t)child);
    if (pid)
        *pid = (pid_t)child;
    return err;
}

/* A name without a slash is looked for in the folders of our PATH (/bin if
   there is none), as execvp does, then as the command of a pack of the same name: "sysmon" is
   /apps/sysmon/bin/sysmon when the sysmon pack is installed. Anything with a
   slash is a path. */
int posix_spawnp(pid_t *pid, const char *file,
                 const posix_spawn_file_actions_t *file_actions,
                 const posix_spawnattr_t *attrp,
                 char *const argv[], char *const envp[])
{
    if (file && !strchr(file, '/') && strlen(file) < FS_NAME_MAX) {
        const char *p = getenv("PATH");
        int err, denied = 0;
        for (p = p ? p : "/bin";; p++) {
            char path[FS_PATH_MAX];
            size_t len = strcspn(p, ":");
            /* (an empty one is the current directory) */
            if ((size_t)snprintf(path, sizeof path, "%.*s%s%s", (int)len, p, len ? "/" : "./", file) < sizeof path) {
                err = posix_spawn(pid, path, file_actions, attrp, argv, envp);
                if (err == EACCES)
                    denied = 1;         /* there, but not for us: look on */
                else if (err != ENOENT && err != ENOTDIR)
                    return err;
            }
            p += len;
            if (!*p)
                break;
        }
        if (denied)
            return EACCES;
        char pack[2 * FS_NAME_MAX + 16];
        strcpy(pack, "/apps/");
        strcat(pack, file);
        strcat(pack, "/bin/");
        strcat(pack, file);
        err = posix_spawn(pid, pack, file_actions, attrp, argv, envp);
        return err == ENOENT || err == ENOTDIR ? ENOENT : err;
    }
    return posix_spawn(pid, file, file_actions, attrp, argv, envp);
}

/* ------------------------------------------------------------------------ */
/* The exec family                                                          */
/* ------------------------------------------------------------------------ */

#ifndef RAT_SIM
/*
 * execve: this process runs `path` instead (SYS_EXEC). The file is loaded
 * as for spawn; a script runs its interpreter. The new program gets our
 * descriptors but those marked close-on-exec (posix_exec_fds), our
 * working directory and umask, and envp. The kernel checks everything
 * before it lets go of us: when this returns, it failed, and we go on as
 * we were (with any in-memory pipes moved to the pty service).
 */
static int exec_file(const char *path, char *const argv[], char *const envp[], int depth,
                     const char *program)
{
    if (depth >= 4)
        return ELOOP;
    char name[FS_PATH_MAX];
    if (posix_path(path, name) < 0)
        return errno;
    const char *base = strrchr(name, '/') + 1;
    char *const default_argv[] = { (char *)base, NULL };
    if (!argv || !argv[0])
        argv = default_argv;            /* the kernel wants an argv[0] */
    if (!envp)
        envp = environ;

    size_t image_size = 0;
    int err = 0, mapped;
    char *image = load_program_file(name, &image_size, &err, &mapped);
    if (!image)
        return err;
    if (image_size >= 2 && !memcmp(image, "#!", 2)) {
        char line[256];
        char **args;
        err = script_args(name, image, image_size, argv, line, &args);
        free(image);
        if (err)
            return err;
        err = exec_file(args[0], args, envp, depth + 1, program ? program : name);
        free(args);
        return err;
    }

    struct rat_exec e = { .image = (uint64_t)(uintptr_t)image, .image_size = image_size };
    char *fds = malloc(1536), *drop = malloc(768), *block = malloc(RAT_ARGS_MAX);
    err = fds && drop && block ? posix_exec_fds(fds, 1536, drop, 768, e.keep) : ENOMEM;
    size_t len = 0;
    if (!err)
        err = build_block(block, &len, &e.argc, &e.envc, argv, envp, name, fds, drop);
    if (!err) {
        char short_name[16];
        strncpy(short_name, base, sizeof(short_name) - 1);
        short_name[sizeof(short_name) - 1] = '\0';
        e.name = (uint64_t)(uintptr_t)short_name;
        e.path = program_path(program ? program : name);
        e.args = (uint64_t)(uintptr_t)block;
        e.args_size = len;
        int64_t r = sys_exec(&e);       /* only comes back on failure */
        err = r == RAT_EINVAL ? ENOEXEC : r == RAT_ENOSPC ? ENOMEM : posix_errno(r);
    }
    drop_image(image, mapped);
    free(fds);
    free(drop);
    free(block);
    return err;
}
#endif

int execve(const char *path, char *const argv[], char *const envp[])
{
#ifdef RAT_SIM
    (void)path, (void)argv, (void)envp;
    errno = ENOSYS;                     /* the simulator's processes are the host's */
#else
    errno = exec_file(path, argv, envp, 0, NULL);
#endif
    return -1;
}

int execv(const char *path, char *const argv[])
{
    return execve(path, argv, environ);
}

/*
 * execvp: `file` without a slash is looked for along PATH.
 *
 * A name with a slash is a path, tried as it is. Otherwise each PATH
 * entry is tried in turn (PATH not set: "/bin"); an empty one ("::", or
 * one at either end) is the current directory, and one whose path would
 * not fit is skipped. A file that may run but is no program and has no
 * "#!" line is a shell script written without one: /bin/sh runs it. When
 * every entry fails, EACCES -- some entry had the file, but we may not
 * run it -- says more than the last error (normally ENOENT).
 */
#define exec_argv_max (RAT_ARGC_MAX + 2)

static int exec_search(const char *file, char *const argv[])
{
    if (file == NULL || file[0] == 0) {
        errno = ENOENT;
        return -1;
    }

    if (strchr(file, '/'))
        return execve(file, argv, environ);     /* a path: nothing to look for */

    const char *path = getenv("PATH");
    if (path == NULL)
        path = "/bin";

    int saw_eacces = 0;
    int last_error = ENOENT;            /* an empty walk: not found */
    const char *p = path;
    for (;;) {
        const char *colon = strchr(p, ':');
        size_t len = colon ? (size_t)(colon - p) : strlen(p);

        /* An empty entry ("::", or one at either end) is the current
           directory. A path that does not fit is skipped. */
        char buf[FS_PATH_MAX];
        int n = len == 0 ? snprintf(buf, sizeof buf, "./%s", file)
                         : snprintf(buf, sizeof buf, "%.*s/%s", (int)len, p, file);
        if (n >= 0 && n < (int)sizeof(buf)) {
            execve(buf, argv, environ);         /* returns only on failure */

            if (errno == ENOEXEC) {
                /* No program and no #! line: a shell script. */
                char *local_args[exec_argv_max];
                int k = 0;
                local_args[k++] = "sh";
                local_args[k++] = buf;
                for (int i = 1; argv && argv[0] && argv[i] && k < exec_argv_max - 1; i++)
                    local_args[k++] = argv[i];
                local_args[k] = NULL;
                return execve("/bin/sh", local_args, environ);
            }
            if (errno == EACCES)
                saw_eacces = 1;
            last_error = errno;
        }

        if (!colon)
            break;
        p = colon + 1;
    }

    /* EACCES says more than "not found": the file is there. */
    errno = saw_eacces ? EACCES : last_error;
    return -1;
}

/* After PATH: like posix_spawnp, a pack's command of the same name
   ("sysmon" is /apps/sysmon/bin/sysmon). */
int execvp(const char *file, char *const argv[])
{
    if (!file || !*file) {
        errno = ENOENT;
        return -1;
    }
    exec_search(file, argv);
    if (errno != ENOENT || strchr(file, '/') || strlen(file) >= FS_NAME_MAX)
        return -1;
    char pack[2 * FS_NAME_MAX + 16];
    snprintf(pack, sizeof(pack), "/apps/%s/bin/%s", file, file);
    execve(pack, argv, environ);
    if (errno == ENOTDIR)
        errno = ENOENT;
    return -1;
}

/* execl, execle, execlp: the arguments one by one, up to a NULL (execle:
   then envp). Collected into an argv on the stack. */
#define COLLECT_ARGS(args, arg, last)                                   \
    char *args[exec_argv_max];                                          \
    int n_ = 0;                                                         \
    va_list ap_;                                                        \
    va_start(ap_, last);                                                \
    for (const char *a_ = arg; a_ && n_ < exec_argv_max - 1;            \
         a_ = va_arg(ap_, const char *))                                \
        args[n_++] = (char *)a_;                                        \
    args[n_] = NULL;

int execl(const char *path, const char *arg, ...)
{
    COLLECT_ARGS(args, arg, arg);
    va_end(ap_);
    return execve(path, args, environ);
}

int execlp(const char *file, const char *arg, ...)
{
    COLLECT_ARGS(args, arg, arg);
    va_end(ap_);
    return execvp(file, args);
}

int execle(const char *path, const char *arg, ...)
{
    COLLECT_ARGS(args, arg, arg);
    /* The argument after the NULL is envp. */
    char *const *envp = n_ < exec_argv_max - 1 ? va_arg(ap_, char *const *) : environ;
    va_end(ap_);
    return execve(path, args, envp);
}

/* ------------------------------------------------------------------------ */
/* Program start                                                            */
/* ------------------------------------------------------------------------ */

extern int main(int argc, char **argv, char **envp);

/*
 * A larger stack, for apps that ask (Lua: its C code recurses deeply). The
 * kernel gives every process 16 KiB; an app that defines
 *
 *     const size_t posix_stack_size = 256 * 1024;
 *
 * gets main run on a stack of that size, taken with mmap. The kernel
 * leaves an unmapped page below every mmap region, so running off its end
 * faults, as on the kernel's stack. The memory starts zeroed, which lets
 * posix_stack_used find the deepest point the stack ever reached.
 */
extern const size_t posix_stack_size __attribute__((weak));
extern long posix_call_on_stack(void *top, long (*fn)(void *), void *arg);

static uint8_t *big_stack;
static size_t big_stack_size;

struct main_args {
    int argc;
    char **argv;
};

static long call_main(void *p)
{
    struct main_args *a = p;
    return main(a->argc, a->argv, environ);
}

static int run_main(int argc, char **argv)
{
    struct main_args a = { argc, argv };
    size_t want = &posix_stack_size ? posix_stack_size : 0;
    if (want > 16 * 1024 && want <= RAT_MMAP_MAX) {
        size_t size = (want + 4095) & ~(size_t)4095;
        int64_t base = sys_mmap(0, size);
        if (base > 0) {
            big_stack = (uint8_t *)base;
            big_stack_size = size;
            return (int)posix_call_on_stack(big_stack + size, call_main, &a);
        }
        /* No memory for it: run on the normal stack, the program may still
           work (and fails safely, on the guard page, if not). */
    }
    return (int)call_main(&a);
}

size_t posix_stack_used(void)
{
    if (!big_stack)
        return 0;
    size_t untouched = 0;
    while (untouched < big_stack_size && big_stack[untouched] == 0)
        untouched++;
    return big_stack_size - untouched;
}

size_t posix_stack_total(void)
{
    return big_stack_size;
}

/* The program's constructors and destructors, as user.ld collects them.
   (A dynamically linked program's crt0 passes its own: see
   posix_start_dyn.) Weak: in libc.so nothing defines them (only a
   program's link does), and there they are 0 and unused, since a
   dynamically linked program starts at posix_start_dyn. */
typedef void (*posix_ctor)(void);
extern posix_ctor __init_array_start[] __attribute__((weak)), __init_array_end[] __attribute__((weak));
extern posix_ctor __fini_array_start[] __attribute__((weak)), __fini_array_end[] __attribute__((weak));

static posix_ctor *fini_start, *fini_end;

static void run_destructors(void)
{
    for (posix_ctor *f = fini_end; f > fini_start; )
        (*--f)();                       /* the reverse of construction */
}

/*
 * crt0 comes here, before main. The kernel put the environment right after
 * argv's NULL. Our own startup variables are taken out of it, so the
 * program only sees what its parent meant to give it. Then the
 * constructors run (they may read the environment), then main.
 */
/* The GNU names for argv[0] and its last part, set before main: how a
   library (SDL_GetBasePath) finds the program's own path. */
char *program_invocation_name = "";
char *program_invocation_short_name = "";

static void start(int argc, char **argv, posix_ctor *init_start, posix_ctor *init_end,
                  posix_ctor *fini_from, posix_ctor *fini_to)
{
    static char *no_args[1] = { NULL };
    if (!argv) {
        argc = 0;                       /* started by the kernel at boot */
        argv = no_args;
    } else {
        char **envp = argv + argc + 1;
        int out = 0;
#ifndef RAT_SIM
        int secure = posix_started_setid();
#endif
        for (int in = 0; envp[in]; in++) {
            if (starts_with(envp[in], FDS_VAR))
                posix_fds_inherit(envp[in] + strlen(FDS_VAR));
            else if (starts_with(envp[in], CWD_VAR))
                posix_set_cwd(envp[in] + strlen(CWD_VAR));
            else if (starts_with(envp[in], UMASK_VAR))
                posix_set_umask(envp[in] + strlen(UMASK_VAR));
            else if (starts_with(envp[in], EXE_VAR))
                ;                       /* ld.so's (it has read it already) */
#ifndef RAT_SIM
            else if (starts_with(envp[in], DROP_VAR)) {
                /* Writes at addresses the caller named: never for a
                   set-ID program. (Their counts in the caller's tables
                   stay one too high: the caller's last close keeps its
                   handle until it exits.) */
                if (!secure)
                    posix_exec_drop(envp[in] + strlen(DROP_VAR));
            }
#endif
            else
                envp[out++] = envp[in];
        }
        envp[out] = NULL;
        environ = envp;
    }
    if (argc > 0 && argv[0]) {
        program_invocation_name = argv[0];
        char *slash = strrchr(argv[0], '/');
        program_invocation_short_name = slash ? slash + 1 : argv[0];
    }
    for (posix_ctor *f = init_start; f < init_end; f++)
        (*f)();
    fini_start = fini_from;
    fini_end = fini_to;
    if (fini_end > fini_start)
        atexit(run_destructors);
    exit(run_main(argc, argv));
}

void posix_start(int argc, char **argv)
{
    start(argc, argv, __init_array_start, __init_array_end, __fini_array_start, __fini_array_end);
}

void posix_set_ldso(const void *api);    /* dlfcn.c */

/* A dynamically linked program's crt0 (crt0_dyn.asm) comes here: the
   POSIX layer is in libc.so, whose __init_array_start and friends are
   libc's own lists (already run by the dynamic loader), so the program
   passes its own; and the dynamic loader's services, for dlopen. */
void posix_start_dyn(int argc, char **argv, posix_ctor *init_start, posix_ctor *init_end,
                     posix_ctor *fini_from, posix_ctor *fini_to, const void *ldso_api)
{
    posix_set_ldso(ldso_api);
    start(argc, argv, init_start, init_end, fini_from, fini_to);
}

/* One child (pid > 0), any child (-1), any child in our process group
   (0) or in the group -pid. WNOHANG: 0 while it runs. The kernel gives
   the POSIX status (RAT_WAIT_STATUS): an exit code, the signal that
   ended it, or (WUNTRACED, WCONTINUED) a stop or continue. A signal
   handler without SA_RESTART cuts the wait short: EINTR. */
pid_t waitpid(pid_t pid, int *status, int options)
{
    uint64_t which = pid > 0 ? (uint64_t)pid : pid < -1 ? (uint64_t)-pid : 0;
#ifdef RAT_SIM
    if (pid < -1)
        which = 0;                      /* no groups: any child */
#endif
    uint64_t flags = RAT_WAIT_STATUS;
#ifndef RAT_SIM
    if (pid == 0 || pid < -1)
        flags |= RAT_WAIT_PGROUP;
#endif
    if (options & WNOHANG)
        flags |= RAT_WAIT_NOHANG;
    if (options & WUNTRACED)
        flags |= RAT_WAIT_UNTRACED;
    if (options & WCONTINUED)
        flags |= RAT_WAIT_CONTINUED;
    int64_t r;
    do
        r = sys_wait_flags(which, flags);
    while (rat_restartable(r));
    if (r == RAT_EAGAIN)
        return 0;
    if (r < 0) {
        errno = r == RAT_ENOPROC ? ECHILD : posix_errno(r);
        return -1;
    }
    if (pid <= 0) {
        pid = (pid_t)(r >> 16);
        r &= 0xFFFF;
    }
    if (status)
        *status = (int)r;
    return pid;
}

/* ------------------------------------------------------------------------ */
/* Clocks and sleeping                                                      */
/* ------------------------------------------------------------------------ */

/* The wall clock, in nanoseconds since 1970-01-01 00:00 UTC: the rtc
   driver's epoch (rat/rtc.h) plus the time since boot (sys_clock). The
   epoch is asked for again when it is more than two seconds old, so a
   clock set by root (date -s, timesync) reaches every program within two
   seconds. Without an RTC driver it is "since boot". */
#define WALL_RECHECK_NS 2000000000LL

static int64_t wall_epoch_ns;
static int64_t wall_checked_ns = -WALL_RECHECK_NS - 1;     /* never yet */

int64_t posix_wall_ns(void)
{
    int64_t now = (int64_t)sys_clock();
    if (now - wall_checked_ns > WALL_RECHECK_NS) {
        int64_t rtc = sys_lookup("rtc");
        char op = RTC_EPOCH;
        int64_t epoch;
        if (rtc >= 0 && sys_call((uint64_t)rtc, &op, 1, &epoch, sizeof epoch) == (int64_t)sizeof epoch)
            wall_epoch_ns = epoch;
        wall_checked_ns = now;
    }
    return wall_epoch_ns + now;
}

/* Set the wall clock (root): the rtc driver's RTC_SET. 0, or -1 and errno. */
static int posix_set_wall_ns(int64_t ns)
{
    int64_t rtc = sys_lookup("rtc");
    if (rtc < 0) {
        errno = ENODEV;
        return -1;
    }
    struct rtc_set req = { .op = RTC_SET, .wall_ns = ns };
    int64_t r;
    if (sys_call((uint64_t)rtc, &req, sizeof req, &r, sizeof r) != (int64_t)sizeof r) {
        errno = EIO;
        return -1;
    }
    if (r != 0) {
        errno = r == RAT_EPERM ? EPERM : EINVAL;
        return -1;
    }
    wall_checked_ns = -WALL_RECHECK_NS - 1;     /* ask again at once */
    return 0;
}

int clock_settime(clockid_t clock_id, const struct timespec *ts)
{
    if (clock_id != CLOCK_REALTIME || ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000) {
        errno = EINVAL;
        return -1;
    }
    return posix_set_wall_ns((int64_t)ts->tv_sec * 1000000000 + ts->tv_nsec);
}

int settimeofday(const struct timeval *tv, const struct timezone *tz)
{
    (void)tz;
    if (!tv || tv->tv_usec < 0 || tv->tv_usec >= 1000000) {
        errno = EINVAL;
        return -1;
    }
    return posix_set_wall_ns((int64_t)tv->tv_sec * 1000000000 + (int64_t)tv->tv_usec * 1000);
}

/* CLOCK_REALTIME: the date and time. CLOCK_MONOTONIC (and the others):
   time since boot, which never goes back -- for measuring durations. */
int clock_gettime(clockid_t clock_id, struct timespec *ts)
{
    int64_t ns = clock_id == CLOCK_REALTIME ? posix_wall_ns() : sys_clock();
    ts->tv_sec = (time_t)(ns / 1000000000);
    ts->tv_nsec = (long)(ns % 1000000000);
    return 0;
}

int nanosleep(const struct timespec *req, struct timespec *rem)
{
    if (req->tv_sec < 0 || req->tv_nsec < 0 || req->tv_nsec >= 1000000000) {
        errno = EINVAL;
        return -1;
    }
    /* Whole milliseconds, rounded up: sleeping too short is the worse error.
       A signal handler wakes it: EINTR, with what was left in *rem. */
    uint64_t ms = (uint64_t)req->tv_sec * 1000 + ((uint64_t)req->tv_nsec + 999999) / 1000000;
    while (ms) {
        uint64_t step = ms < 60000 ? ms : 60000;
        uint64_t start = (uint64_t)sys_clock() / 1000000;
        if (sys_sleep(step) == RAT_EINTR) {
            uint64_t slept = (uint64_t)sys_clock() / 1000000 - start;
            ms -= slept < step ? slept : step;
            if (rem) {
                rem->tv_sec = (time_t)(ms / 1000);
                rem->tv_nsec = (long)(ms % 1000) * 1000000;
            }
            errno = EINTR;
            return -1;
        }
        ms -= step;
    }
    if (rem)
        rem->tv_sec = rem->tv_nsec = 0;
    return 0;
}

/* What was left of it when a signal woke it. */
unsigned int sleep(unsigned int seconds)
{
    struct timespec ts = { .tv_sec = seconds }, rem = { 0, 0 };
    if (nanosleep(&ts, &rem) < 0)
        return (unsigned int)rem.tv_sec + (rem.tv_nsec > 0);
    return 0;
}

int usleep(useconds_t microseconds)
{
    struct timespec ts = { .tv_sec = microseconds / 1000000,
                           .tv_nsec = (long)(microseconds % 1000000) * 1000 };
    return nanosleep(&ts, NULL);
}

/* ------------------------------------------------------------------------ */
/* Memory mappings                                                          */
/* ------------------------------------------------------------------------ */

/*
 * mmap. Memory without a file, as a rule, is made at once, so a program
 * learns here when there is none. It is only reserved (rat/abi.h, SYS_VM:
 * a page's memory comes with its first use) when the program says that is
 * enough (MAP_NORESERVE), may not write to it (PROT_NONE as a rule), wants
 * more than the kernel makes at once, or puts it over something (MAP_FIXED).
 *
 * A file is not mapped but read: the pages are a private copy, made of
 * fresh pages, filled with the file's bytes from `offset` (zeros past its
 * end). That is what MAP_PRIVATE promises, and all a read-only MAP_SHARED
 * needs. A writable MAP_SHARED, whose writes must reach the file, is
 * refused.
 *
 * Nothing is ever writable and executable at once (W^X).
 */
#ifndef RAT_SIM
static int64_t sys_vm(uint64_t op, uint64_t addr, uint64_t len, uint64_t arg)
{
    return syscall4(SYS_VM, op, addr, len, arg);
}
#endif

static uint64_t rat_prot(int prot)
{
    return (prot ? RAT_PROT_READ : 0) | (prot & PROT_WRITE ? RAT_PROT_WRITE : 0) |
           (prot & PROT_EXEC ? RAT_PROT_EXEC : 0);
}

/* The pages for mmap: at `at` (0: anywhere), an address or RAT_E*. */
static int64_t map_pages(uint64_t at, size_t length, int prot, int flags)
{
#ifndef RAT_SIM
    if (!(prot & PROT_WRITE) || length > RAT_MMAP_MAX ||
        (flags & (MAP_NORESERVE | MAP_FIXED)))
        return sys_vm(RAT_VM_RESERVE, at, length,
                      rat_prot(prot) | (at && (flags & MAP_FIXED) ? RAT_VM_REPLACE : 0));
#else
    (void)prot, (void)flags;
#endif
    return sys_mmap(at, length);
}

struct posix_lock posix_maps_lock;

#ifndef RAT_SIM
/*
 * MAP_SHARED | MAP_ANONYMOUS: memory a process shares with the children it
 * forks (counters, a pool of workers' board). Ordinary pages are copied at
 * the first write after fork; these are a shared memory object, which the
 * kernel maps in the child as it is. munmap must know them: whole ones only.
 */
#define SHARED_MAPS 64                  /* as many as the kernel maps */
static struct { uint64_t at, length; } shared_maps[SHARED_MAPS];

static void *map_shared(size_t length)
{
    struct rat_shm shm;
    int64_t r = length > RAT_SHM_MAX ? RAT_ENOSPC : sys_shm_create(length, &shm);
    if (r < 0) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    posix_lock(&posix_maps_lock);
    for (int i = 0; i < SHARED_MAPS; i++)
        if (!shared_maps[i].length) {
            shared_maps[i].at = shm.address;
            shared_maps[i].length = (length + 4095) & ~(size_t)4095;
            posix_unlock(&posix_maps_lock);
            return (void *)shm.address;
        }
    posix_unlock(&posix_maps_lock);
    sys_shm_unmap(shm.address);
    errno = ENOMEM;
    return MAP_FAILED;
}

/* 1: the range was one of those, and is gone; 0: it touches none; -1: a
   part of one. */
static int unmap_shared(uint64_t at, size_t length)
{
    uint64_t end = at + ((length + 4095) & ~(size_t)4095);
    int r = 0;
    posix_lock(&posix_maps_lock);
    for (int i = 0; i < SHARED_MAPS; i++) {
        uint64_t from = shared_maps[i].at, to = from + shared_maps[i].length;
        if (from == to || end <= from || to <= at)
            continue;
        r = -1;
        if (from == at && to == end) {
            sys_shm_unmap(at);
            shared_maps[i].length = 0;
            r = 1;
        }
        break;
    }
    posix_unlock(&posix_maps_lock);
    return r;
}
#endif

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset)
{
    int anon = (flags & MAP_ANONYMOUS) != 0;
    int fixed = (flags & (MAP_FIXED | MAP_FIXED_NOREPLACE)) != 0;
    uint64_t at = (uint64_t)addr;
    if (!anon && (flags & MAP_SHARED) && (prot & PROT_WRITE)) {
        errno = ENODEV;
        return MAP_FAILED;
    }
    if ((prot & PROT_WRITE) && (prot & PROT_EXEC)) {
        errno = EACCES;
        return MAP_FAILED;
    }
    if (length == 0 || (!anon && (offset < 0 || offset % 4096)) || (fixed && (!at || at % 4096))) {
        errno = EINVAL;
        return MAP_FAILED;
    }
#ifndef RAT_SIM
    if (anon && (flags & MAP_SHARED)) {
        if (fixed || !(prot & PROT_WRITE)) {    /* the kernel chooses the place */
            errno = ENODEV;
            return MAP_FAILED;
        }
        return map_shared(length);
    }
#endif
    /* A file's pages are written first; their rights come after. */
    int first = anon ? prot : PROT_READ | PROT_WRITE;
    int64_t r = -1;
    if (fixed || (at && at % 4096 == 0))
        r = map_pages(at, length, first, flags);
    if (r < 0 && !fixed)
        r = map_pages(0, length, first, flags);     /* the address was only a wish */
    if (r < 0) {
        errno = r == RAT_ENOSPC ? ENOMEM : posix_errno(r);
        return MAP_FAILED;
    }
    if (!anon) {
        size_t done = 0;
        while (done < length) {
            ssize_t n = pread(fd, (char *)r + done, length - done, offset + (off_t)done);
            if (n < 0) {
                int e = errno;
                sys_munmap((uint64_t)r, length);
                errno = e == EISDIR ? ENODEV : e;
                return MAP_FAILED;
            }
            if (n == 0)
                break;          /* past the end: the pages stay zero */
            done += (size_t)n;
        }
        if ((prot & PROT_EXEC) || prot == PROT_NONE) {
            if (mprotect((void *)r, length, prot) != 0) {
                int e = errno;
                sys_munmap((uint64_t)r, length);
                errno = e;
                return MAP_FAILED;
            }
        }
    }
    return (void *)r;
}

int munmap(void *addr, size_t length)
{
#ifndef RAT_SIM
    int shared = unmap_shared((uint64_t)addr, length);
    if (shared) {
        if (shared < 0)
            errno = EINVAL;
        return shared < 0 ? -1 : 0;
    }
#endif
    int64_t r = sys_munmap((uint64_t)addr, length);
    return r < 0 ? posix_fail(r) : 0;
}

/* Change what the program may do with its own pages (whole pages, from a
   page boundary). The kernel never lets a page be writable and executable
   at once (W^X): asking for both is EACCES. A page that may be written or
   run may also be read (PROT_READ is implied); PROT_NONE closes it and
   keeps its contents. */
int mprotect(void *addr, size_t length, int prot)
{
    if ((uint64_t)addr % 4096 || (prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC))) {
        errno = EINVAL;
        return -1;
    }
    if ((prot & PROT_WRITE) && (prot & PROT_EXEC)) {
        errno = EACCES;
        return -1;
    }
    if (length == 0)
        return 0;
#ifdef RAT_SIM
    int64_t r = prot ? sys_mprotect((uint64_t)addr, length, rat_prot(prot)) : RAT_EINVAL;
#else
    int64_t r = sys_vm(RAT_VM_PROTECT, (uint64_t)addr, length, rat_prot(prot));
#endif
    if (r == RAT_EFAULT || r == RAT_ENOSPC) {
        errno = ENOMEM;                 /* nothing mapped there, in part or whole */
        return -1;
    }
    return r < 0 ? posix_fail(r) : 0;
}

/* Advice is free to ignore, but one kind that programs rely on: after
   MADV_DONTNEED the pages read as zeros, and their memory is given back. */
int madvise(void *addr, size_t length, int advice)
{
    if ((uint64_t)addr % 4096 || advice < 0 || advice > MADV_FREE) {
        errno = EINVAL;
        return -1;
    }
    if (length == 0 || (advice != MADV_DONTNEED && advice != MADV_FREE))
        return 0;
#ifdef RAT_SIM
    if (advice == MADV_DONTNEED)
        memset(addr, 0, length);
    return 0;
#else
    int64_t r = sys_vm(RAT_VM_DISCARD, (uint64_t)addr, length, 0);
    if (r == RAT_EFAULT || r == RAT_ENOSPC) {
        errno = ENOMEM;
        return -1;
    }
    return r < 0 ? posix_fail(r) : 0;
#endif
}

int posix_madvise(void *addr, size_t length, int advice)
{
    /* POSIX's DONTNEED only says the program is done for now: the contents
       must stay. */
    (void)length;
    return (uint64_t)addr % 4096 || advice < 0 || advice > POSIX_MADV_DONTNEED ? EINVAL : 0;
}

/* The same pages twice (sys/mman.h). */
int jit_map_np(size_t length, void **write, void **exec)
{
#ifdef RAT_SIM
    (void)length, (void)write, (void)exec;
    return ENOSYS;
#else
    struct rat_shm shm;
    int64_t r = sys_shm_create(length, &shm);
    if (r < 0)
        return r == RAT_ENOSPC ? ENOMEM : posix_errno(r);
    r = sys_shm_map(shm.id | RAT_SHM_EXEC);
    if (r < 0) {
        sys_shm_unmap(shm.address);
        return r == RAT_EFULL || r == RAT_ENOSPC ? ENOMEM : posix_errno(r);
    }
    *write = (void *)shm.address;
    *exec = (void *)r;
    return 0;
#endif
}

int jit_unmap_np(void *write, void *exec)
{
    int64_t a = sys_shm_unmap((uint64_t)exec), b = sys_shm_unmap((uint64_t)write);
    return a < 0 || b < 0 ? EINVAL : 0;
}
