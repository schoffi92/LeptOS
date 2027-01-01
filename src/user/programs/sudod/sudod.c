/*
 * sudod - the sudo service: runs a program as root, or as another user, for
 * a user who may.
 *
 * Started by the kernel at boot, so it runs as root; registered as "sudo"
 * (protocol: rat/sudo.h). For each request:
 *
 *   1. who asks: the uid from the kernel (accept), its name from
 *      /etc/passwd;
 *   2. may they: root always; others only if listed in the group "wheel"
 *      in /etc/group;
 *   3. is it them: the display server's trusted prompt asks for the
 *      user's own password (up to 3 tries, a second's pause after each
 *      wrong one), checked against the PBKDF2 hash in /etc/shadow, which
 *      only root can read;
 *   4. load the program (it needs an x bit) and start it as our child,
 *      so as root, or as the user asked for (SUDO_RUN_AS).
 *
 * One request at a time: while the prompt waits for the user, other
 * callers wait in the queue.
 */

#include "rat.h"
#include "fs.h"
#include "sha256.h"
#include "auth.h"
#include "users.h"
#include <rat/sudo.h>
#include <rat/window.h>

#define TRIES 3
#define FILE_MAX 4096
#define PROGRAM_MAX (16 * 1024 * 1024)    /* what the kernel starts (SPAWN_IMAGE_MAX) */

static char file_buf[FILE_MAX];

/* ------------------------------------------------------------------------ */
/* Small text helpers (no C library here)                                   */
/* ------------------------------------------------------------------------ */

/* A whole (small) file, 0-terminated, into file_buf; its length or an error. */
static int64_t read_file(const char *path)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    int64_t n = st.size < FILE_MAX ? fs_read((uint32_t)h, 0, file_buf, st.size) : RAT_ENOSPC;
    fs_close((uint32_t)h);
    if (n < 0)
        return n;
    file_buf[n] = '\0';
    return n;
}

/* Field `index` (0-based, ':'-separated) of the line at `line`, copied to
   out; 0 if the line has no such field. */
static int field(const char *line, int index, char *out, size_t size)
{
    for (; index > 0; index--) {
        while (*line && *line != ':' && *line != '\n')
            line++;
        if (*line != ':')
            return 0;
        line++;
    }
    size_t n = 0;
    while (line[n] && line[n] != ':' && line[n] != '\n' && n + 1 < size) {
        out[n] = line[n];
        n++;
    }
    out[n] = '\0';
    return 1;
}

static const char *next_line(const char *p)
{
    while (*p && *p != '\n')
        p++;
    return *p ? p + 1 : NULL;
}

static uint64_t to_number(const char *s, int *ok)
{
    uint64_t v = 0;
    *ok = *s != '\0';
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || v > 100000000)
            *ok = 0;
        v = v * 10 + (uint64_t)(*s - '0');
    }
    return v;
}

/* ------------------------------------------------------------------------ */
/* Users, groups, passwords                                                 */
/* ------------------------------------------------------------------------ */

/* The name of user `uid` (from /etc/passwd) into name; 0 if unknown. */
static int user_name(uint32_t uid, char name[32])
{
    if (read_file("/etc/passwd") < 0)
        return 0;
    for (const char *l = file_buf; l; l = next_line(l)) {
        char id[16];
        int ok;
        if (field(l, 2, id, sizeof(id)) && to_number(id, &ok) == uid && ok &&
            field(l, 0, name, 32) && name[0])
            return 1;
    }
    return 0;
}

/* Is `user` listed as a member of `group` in /etc/group? */
static int in_group(const char *group, const char *user)
{
    if (read_file("/etc/group") < 0)
        return 0;
    for (const char *l = file_buf; l; l = next_line(l)) {
        char name[32], members[256];
        if (!field(l, 0, name, sizeof(name)) || strcmp(name, group) != 0 ||
            !field(l, 3, members, sizeof(members)))
            continue;
        for (char *m = members; *m;) {
            char *end = m;
            while (*end && *end != ',')
                end++;
            char saved = *end;
            *end = '\0';
            if (!strcmp(m, user))
                return 1;
            m = saved ? end + 1 : end;
        }
    }
    return 0;
}

/* Does `password` match the user's line in /etc/shadow? Shared with the login
   greeter, so the PBKDF2 check lives in one place (lib/auth). */
static int password_ok(const char *user, const char *password)
{
    return auth_check(user, password);
}

/* ------------------------------------------------------------------------ */
/* Asking                                                                   */
/* ------------------------------------------------------------------------ */

static int64_t display = -1;

/* Show the trusted prompt; 0 and the typed text, or an error
   (RAT_ENOENT: the user cancelled). */
static int64_t ask(const char *title, const char *l1, const char *l2, const char *l3,
                   char input[WIN_PROMPT_INPUT])
{
    if (display < 0)
        display = sys_lookup("display");
    if (display < 0)
        return RAT_ENOPROC;
    struct win_prompt_request rq = { .op = WIN_PROMPT };
    rat_snprintf(rq.title, sizeof(rq.title), "%s", title);
    rat_snprintf(rq.lines[0], sizeof(rq.lines[0]), "%s", l1);
    /* A long command goes on in a second line. */
    size_t n2 = 0;
    while (n2 < WIN_PROMPT_LINE - 1 && l2[n2])
        n2++;
    while (n2 && ((unsigned char)l2[n2] & 0xc0) == 0x80)
        n2--;                       /* not from the middle of a character */
    memcpy(rq.lines[1], l2, n2);
    if (l2[n2])
        rat_snprintf(rq.lines[2], sizeof(rq.lines[2]), "%s", l2 + n2);
    rat_snprintf(rq.lines[l2[n2] ? 3 : 2], sizeof(rq.lines[0]), "%s", l3);
    struct win_prompt_reply rp;
    int64_t n = sys_call((uint64_t)display, &rq, sizeof(rq), &rp, sizeof(rp));
    if (n < 0)
        return n;
    if (n != sizeof(rp))
        return RAT_EIO;
    if (rp.status == 0) {
        memcpy(input, rp.input, WIN_PROMPT_INPUT);
        input[WIN_PROMPT_INPUT - 1] = '\0';
    }
    sha256_wipe(rp.input, sizeof(rp.input));
    return rp.status;
}

/* ------------------------------------------------------------------------ */
/* Requests                                                                 */
/* ------------------------------------------------------------------------ */

static struct sudo_request request;

/* SUDO_ON_PTY programs are started suspended and resumed later (once the
   caller has handed over the pty), so we remember each: its pid and the
   client that is allowed to resume it. */
#define PENDING_MAX 8
static struct {
    uint64_t pid;
    uint64_t client;
} pending[PENDING_MAX];

static int remember(uint64_t pid, uint64_t client)
{
    for (int i = 0; i < PENDING_MAX; i++)
        if (!pending[i].pid) {
            pending[i].pid = pid;
            pending[i].client = client;
            return 1;
        }
    return 0;
}

/* A process has ended. A suspended program goes from the list; one whose
   client has gone will never be resumed, and goes too. */
static void pending_ended(uint64_t pid)
{
    for (int i = 0; i < PENDING_MAX; i++) {
        if (pending[i].pid && pending[i].client == pid)
            sys_kill(pending[i].pid);
        if (pending[i].pid == pid || pending[i].client == pid)
            pending[i].pid = pending[i].client = 0;
    }
}

/* Only the client that started the suspended program may resume it, and
   only once. */
static int take_pending(uint64_t pid, uint64_t client)
{
    for (int i = 0; i < PENDING_MAX; i++)
        if (pending[i].pid == pid && pending[i].client == client) {
            pending[i].pid = pending[i].client = 0;
            return 1;
        }
    return 0;
}

/* The programs on a caller's terminal, and how they ended: only we, the
   parent, can collect that, and sudo asks for it (SUDO_STATUS). */
#define RUNNING_MAX 64
static struct {
    uint64_t pid, client;
    int ended;
    uint32_t status;
} running[RUNNING_MAX];

static void running_add(uint64_t pid, uint64_t client)
{
    int at = -1;
    for (int i = 0; i < RUNNING_MAX && (at < 0 || running[at].pid); i++)
        if (!running[i].pid || (at < 0 && running[i].ended))
            at = i;                     /* a free one, or one nobody asked about */
    if (at < 0)
        return;                         /* its status will not be known */
    running[at].pid = pid;
    running[at].client = client;
    running[at].ended = 0;
}

static void running_ended(uint64_t pid, uint32_t status)
{
    for (int i = 0; i < RUNNING_MAX; i++)
        if (running[i].pid == pid && !running[i].ended) {
            running[i].ended = 1;
            running[i].status = status;
        }
}

static struct sudo_reply status_request(uint64_t client, uint64_t pid)
{
    struct sudo_reply rp = { .result = SUDO_BAD_REQUEST, .error = RAT_ENOPROC };
    for (int i = 0; pid && i < RUNNING_MAX; i++) {
        if (running[i].pid != pid || running[i].client != client)
            continue;
        if (!running[i].ended) {
            rp.error = RAT_EAGAIN;
            break;
        }
        rp.result = SUDO_STARTED;
        rp.error = 0;
        rp.pid = running[i].status;
        running[i].pid = 0;
        break;
    }
    return rp;
}

static struct sudo_reply resume_request(uint64_t client, uint64_t pid)
{
    struct sudo_reply rp = { .result = SUDO_BAD_REQUEST };
    if (pid && take_pending(pid, client)) {
        int64_t r = sys_resume(pid);        /* our child: we may resume it */
        if (r == 0) {
            rp.result = SUDO_STARTED;
            rp.pid = pid;
        } else {
            rp.error = (int32_t)r;
        }
    }
    return rp;
}

/* The arguments are argc 0-terminated strings, all inside the request;
   with SUDO_IN_CWD the folder to run in follows them (*cwd, else NULL),
   and with SUDO_RUN_AS the user to run as (*as, else "root"). */
static int args_ok(uint64_t len, uint64_t *args_size, const char **cwd, const char **as)
{
    if (len < sizeof(request) - SUDO_ARGS_MAX ||
        (request.op != SUDO_RUN && request.op != SUDO_RUN_AS) || request.argc == 0 ||
        request.argc > RAT_ARGC_MAX)
        return 0;
    uint64_t room = len - (sizeof(request) - SUDO_ARGS_MAX), pos = 0;
    for (uint32_t i = 0; i < request.argc; i++) {
        while (pos < room && request.args[pos])
            pos++;
        if (pos == room)
            return 0;               /* not 0-terminated inside the request */
        pos++;
    }
    *args_size = pos;
    *cwd = NULL;
    if (request.flags & SUDO_IN_CWD) {
        const char *dir = request.args + pos;
        uint64_t n = 0;
        while (pos + n < room && dir[n]) {
            if ((unsigned char)dir[n] < ' ' || dir[n] == 0x7f)
                return 0;           /* it is shown on the prompt */
            n++;
        }
        if (pos + n == room || dir[0] != '/' || n >= FS_PATH_MAX)
            return 0;
        *cwd = dir;
        pos += n + 1;
    }
    *as = "root";
    if (request.op == SUDO_RUN_AS) {
        *as = request.args + pos;
        while (pos < room && request.args[pos])
            pos++;
        if (pos == room || !users_name_ok(*as))     /* it is shown, too */
            return 0;
    }
    return request.args[0] == '/';
}

/* The command line for the prompt: "a b c", cut to fit. A cut line ends
   in "...", so nobody takes part of a command for all of it. */
static void command_line(char *out, size_t size)
{
    size_t n = 0;
    int cut = 0;
    const char *p = request.args;
    for (uint32_t i = 0; i < request.argc; i++) {
        if (i) {
            if (n + 1 < size) out[n++] = ' ';
            else cut = 1;
        }
        for (; *p; p++) {
            if (n + 1 < size) out[n++] = *p;
            else cut = 1;
        }
        p++;
    }
    if (cut && size > 4)
        memcpy(out + size - 4, "...", 3), n = size - 1;
    out[n] = '\0';
}

/* "Process 12, as root in /home/jack:". A folder that does not
   fit loses its beginning, and shows that it did; so does the end of a
   long user name. */
static void who_line(char *out, size_t size, uint64_t client, const char *as, const char *cwd)
{
    char name[16];
    rat_snprintf(name, sizeof(name), "%s", as);
    if (strlen(as) >= sizeof(name))
        memcpy(name + sizeof(name) - 4, "...", 4);
    if (!cwd) {
        rat_snprintf(out, size, "Process %lu asks to run as %s:", client, name);
        return;
    }
    rat_snprintf(out, size, "Process %lu, as %s in ", client, name);
    size_t used = strlen(out) + 2, n = strlen(cwd);     /* + the ':' and the 0 */
    size_t room = used < size ? size - used : 0;
    const char *dots = "";
    if (n > room) {
        dots = "...";
        size_t keep = room > 3 ? room - 3 : 0;
        cwd += n - keep;
        while (((unsigned char)*cwd & 0xc0) == 0x80)
            cwd++;                  /* not from the middle of a character */
    }
    used = strlen(out);
    rat_snprintf(out + used, size - used, "%s%s:", dots, cwd);
}

static struct sudo_reply run(uint64_t client, uint32_t uid, uint64_t len)
{
    struct sudo_reply rp = { .result = SUDO_BAD_REQUEST };
    uint64_t args_size;
    const char *cwd, *as;
    struct users_entry to;              /* whom it runs as */
    if (!args_ok(len, &args_size, &cwd, &as))
        return rp;

    char user[32], command[2 * WIN_PROMPT_LINE - 4];   /* two lines of the prompt */
    command_line(command, sizeof(command));
    if (!user_name(uid, user)) {
        rat_printf("refused: uid %u (pid %lu) is not in /etc/passwd\n", uid, client);
        rp.result = SUDO_NOT_ALLOWED;
        return rp;
    }

    if (uid != RAT_ROOT_UID && !in_group("wheel", user)) {
        rat_printf("refused: %s (pid %lu) is not in the group wheel\n", user, client);
        rp.result = SUDO_NOT_ALLOWED;
        return rp;
    }
    if (users_get(as, &to) != 0) {
        if (request.op == SUDO_RUN_AS) {
            rp.result = SUDO_NO_USER;
            return rp;
        }
        to = (struct users_entry){ .name = "root", .home = "/" };   /* uid and gid 0 */
    }
    if (request.op == SUDO_RUN)
        to.uid = to.gid = RAT_ROOT_UID; /* whatever /etc/passwd says */

    if (uid != RAT_ROOT_UID) {
        char title[WIN_PROMPT_LINE], who[WIN_PROMPT_LINE], password[WIN_PROMPT_INPUT];
        rat_snprintf(title, sizeof(title), "Password for %s", user);
        who_line(who, sizeof(who), client, to.name, cwd);
        const char *hint = users_disc_password(user) ? "Installer disc: the password is " USERS_DISC "."
                                                     : "Type your own password.";
        int accepted = 0;
        for (int tries = 0; tries < TRIES && !accepted; tries++) {
            int64_t r = ask(title, who, command, hint, password);
            if (r == RAT_ENOENT) {
                rat_printf("%s cancelled: %s\n", user, command);
                rp.result = SUDO_CANCELLED;
                return rp;
            }
            if (r < 0) {
                rp.result = SUDO_NO_PROMPT;
                rp.error = (int32_t)r;
                return rp;
            }
            accepted = password_ok(user, password);
            sha256_wipe(password, sizeof(password));
            if (!accepted) {
                rat_printf("wrong password for %s (try %d of %d)\n", user, tries + 1, TRIES);
                sys_sleep(1000);        /* guessing gets slow */
                hint = tries + 1 < TRIES - 1 ? "Wrong password. Try again."
                                             : "Wrong password. Last try.";
            }
        }
        if (!accepted) {
            rp.result = SUDO_WRONG_PASSWORD;
            return rp;
        }
    }

    /* Load the program; as root we may read anything, but only something
       with an x bit is a program. Its memory is only ours until it runs:
       a program may be many megabytes (the kernel has the last word). */
    struct fs_stat st;
    int64_t h = fs_open(request.args, FS_READ_ACCESS, 0, &st);
    int64_t err = h < 0 ? h : st.type != FS_TYPE_FILE || !(st.mode & 0111) ? RAT_EACCES
                          : st.size == 0          ? RAT_EINVAL
                          : st.size > PROGRAM_MAX ? RAT_ENOSPC : 0;
    uint64_t room = err ? 0 : (st.size + 4095) & ~4095ULL, done = 0;
    int64_t image = err ? err : sys_mmap(0, room);
    if (image < 0)
        err = image;
    while (err == 0 && done < st.size) {
        int64_t n = fs_read((uint32_t)h, done, (char *)image + done, st.size - done);
        if (n <= 0)
            err = n < 0 ? n : RAT_EIO;
        done += n > 0 ? (uint64_t)n : 0;
    }
    if (h >= 0)
        fs_close((uint32_t)h);
    int on_pty = (request.flags & SUDO_ON_PTY) != 0;
    if (err == 0) {
        const char *base = request.args;
        for (const char *p = request.args; *p; p++)
            if (*p == '/')
                base = p + 1;
        char name[16];
        rat_snprintf(name, sizeof(name), "%s", base);
        static char block[SUDO_ARGS_MAX + FS_PATH_MAX + 512];
        memcpy(block, request.args, args_size);
        uint64_t len = args_size, envc = 0;
        if (cwd) {                      /* posix/posix.c takes it from there */
            len += (uint64_t)rat_snprintf(block + len, sizeof(block) - len, "RAT_CWD=%s", cwd) + 1;
            envc++;
        }
        if (on_pty || request.op == SUDO_RUN_AS) {      /* whose program it is */
            len += (uint64_t)rat_snprintf(block + len, sizeof(block) - len, "HOME=%s", to.home) + 1;
            len += (uint64_t)rat_snprintf(block + len, sizeof(block) - len, "USER=%s", to.name) + 1;
            len += (uint64_t)rat_snprintf(block + len, sizeof(block) - len, "LOGNAME=%s", to.name) + 1;
            len += (uint64_t)rat_snprintf(block + len, sizeof(block) - len, "SHELL=/bin/sh") + 1;
            len += (uint64_t)rat_snprintf(block + len, sizeof(block) - len, "PATH=%s",
                                          to.uid == RAT_ROOT_UID ? "/bin:/sbin:/usr/local/bin" :
                                          "/bin:/usr/local/bin") + 1;
            envc += 5;
        }
        if (on_pty) {
            /* The program shares the caller's terminal: start it suspended,
               with stdin/stdout/stderr on their pty handle. The caller then
               grants that handle to the program and asks us to resume it. */
            len += (uint64_t)rat_snprintf(block + len, sizeof(block) - len,
                                          "RAT_FDS=0p%u,2,0;1=0;2=0", request.pty) + 1;
            len += (uint64_t)rat_snprintf(block + len, sizeof(block) - len, "TERM=ansi") + 1;
            envc += 2;
        }
        struct rat_spawn s = {
            .image = (uint64_t)image, .image_size = st.size, .name = (uint64_t)name,
            .args = (uint64_t)block, .args_size = len, .argc = request.argc, .envc = envc,
            .flags = RAT_SPAWN_AS | (on_pty ? RAT_SPAWN_SUSPENDED : 0), .uid = to.uid, .gid = to.gid,
        };
        err = sys_spawn_full(&s);
    }
    if (image > 0)
        sys_munmap((uint64_t)image, room);
    if (err < 0) {
        rp.result = SUDO_NO_PROGRAM;
        rp.error = (int32_t)err;
        return rp;
    }
    sys_watch((uint64_t)err);           /* to collect it when it ends */
    /* Never in our own process group: a signal to the program's group (a
       shell stops its own until it is in front on its terminal) would reach
       us too. On a terminal it belongs to the caller's job, as if the caller
       had started it: in front when the caller is, and Ctrl+C and Ctrl+Z
       are for both. */
    int64_t moved = on_pty ? sys_procctl(RAT_PROC_JOIN, (uint64_t)err, client)
                           : sys_procctl(RAT_PROC_SETPGID, (uint64_t)err, 0);
    if (on_pty && moved < 0) {          /* the caller has ended meanwhile */
        sys_kill((uint64_t)err);
        rp.result = SUDO_BAD_REQUEST;
        rp.error = (int32_t)moved;
        return rp;
    }
    if (on_pty && (sys_watch(client) < 0 || !remember((uint64_t)err, client))) {
        rat_printf("too many suspended sudo programs, or the caller has ended: not %s\n", command);
        sys_kill((uint64_t)err);
        rp.result = SUDO_BAD_REQUEST;
        return rp;
    }
    if (on_pty)
        running_add((uint64_t)err, client);
    rat_printf("%s (pid %lu) %s as %s: %s (pid %ld)\n", user, client,
               on_pty ? "will run on a terminal" : "ran", to.name, command, err);
    rp.result = SUDO_STARTED;
    rp.pid = (uint64_t)err;
    return rp;
}

/* SUDO_PASSWD: the caller's own password, after the current one. */
static struct sudo_reply change_password(uint64_t client, uint32_t uid, uint64_t len)
{
    struct sudo_reply rp = { .result = SUDO_BAD_REQUEST };
    uint64_t head = sizeof(request) - SUDO_ARGS_MAX;
    char user[32];
    if (len <= head || request.argc != 1) {
        sha256_wipe(request.args, sizeof(request.args));
        return rp;
    }
    request.args[len - head < SUDO_ARGS_MAX ? len - head : SUDO_ARGS_MAX - 1] = '\0';
    if (!user_name(uid, user)) {
        rp.result = SUDO_NOT_ALLOWED;
    } else if (!users_password_ok(request.args)) {
        rp.error = RAT_EINVAL;
    } else {
        int accepted = uid == RAT_ROOT_UID;
        if (!accepted && !auth_has_password(user)) {
            rat_printf("refused: %s (pid %lu) has no password to change\n", user, client);
            rp.result = SUDO_NOT_ALLOWED;
        }
        char title[WIN_PROMPT_LINE], who[WIN_PROMPT_LINE], password[WIN_PROMPT_INPUT];
        rat_snprintf(title, sizeof(title), "Password for %s", user);
        rat_snprintf(who, sizeof(who), "Process %lu asks to change", client);
        const char *hint = "Type your current password.";
        for (int tries = 0; tries < TRIES && !accepted && rp.result == SUDO_BAD_REQUEST; tries++) {
            int64_t r = ask(title, who, "your password.", hint, password);
            if (r == RAT_ENOENT) {
                rp.result = SUDO_CANCELLED;
                break;
            }
            if (r < 0) {
                rp.result = SUDO_NO_PROMPT;
                rp.error = (int32_t)r;
                break;
            }
            accepted = password_ok(user, password);
            sha256_wipe(password, sizeof(password));
            if (!accepted) {
                rat_printf("wrong password for %s (try %d of %d)\n", user, tries + 1, TRIES);
                sys_sleep(1000);
                hint = tries + 1 < TRIES - 1 ? "Wrong password. Try again." : "Wrong password. Last try.";
                if (tries + 1 == TRIES)
                    rp.result = SUDO_WRONG_PASSWORD;
            }
        }
        if (accepted) {
            int64_t r = users_set_password(user, request.args);
            rat_printf("%s (pid %lu) %s their password\n", user, client, r == 0 ? "changed" : "could not change");
            if (r == 0)
                rp.result = SUDO_STARTED;
            else
                rp.error = (int32_t)r;
        }
    }
    sha256_wipe(request.args, sizeof(request.args));
    return rp;
}

int main(void)
{
    /* The hash code must be right, or nobody could ever be let in. */
    uint8_t h[SHA256_SIZE];
    static const uint8_t abc[SHA256_SIZE] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
    };
    sha256("abc", 3, h);
    if (!sha256_equal(h, abc, SHA256_SIZE)) {
        print("SHA-256 self-test failed\n");
        return 1;
    }
    if (sys_register("sudo") < 0) {
        print("cannot register as 'sudo'\n");
        return 2;
    }
    print("sudo service ready (members of wheel, own password, asked every time)\n");

    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(&request, sizeof(request), &len, 1, &uid, &gid);
        if (client == RAT_EMSG) {
            /* A program we started has ended: collect it (only the kernel
               says so). */
            struct rat_message msg;
            if (sys_receive(&msg) >= 0 && msg.sender == RAT_KERNEL_PID &&
                msg.type == RAT_MSG_EXITED) {
                uint64_t pid;
                memcpy(&pid, msg.data, sizeof(pid));
                pending_ended(pid);
                int64_t status = sys_wait_flags(pid, RAT_WAIT_STATUS);
                if (status >= 0)
                    running_ended(pid, (uint32_t)status);
            }
            continue;
        }
        if (client < 0)
            continue;
        struct sudo_reply rp = request.op == SUDO_RESUME ? resume_request((uint64_t)client, request.pid)
                             : request.op == SUDO_STATUS ? status_request((uint64_t)client, request.pid)
                             : request.op == SUDO_PASSWD ? change_password((uint64_t)client, uid, len)
                             : run((uint64_t)client, uid, len);
        sys_reply((uint64_t)client, &rp, sizeof(rp));
    }
}
