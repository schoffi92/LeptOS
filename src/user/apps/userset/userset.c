/*
 * userset - the Users panel (Settings > Users).
 *
 * The people with accounts on this computer (uid 1000 and up, from
 * /etc/passwd; lib/users.h), which of them are administrators (the group
 * wheel: they may use sudo), and buttons to add one, remove one, set a
 * password and make one an administrator or not.
 *
 * Changes need root and go through sudo (lib/rootrun), one password prompt
 * each: useradd, userdel, usermod, and passwd --stdin for someone else's
 * password, typed unseen on the command's terminal. Your own password
 * goes to the sudo service directly (SUDO_PASSWD), which asks for the
 * current one on the trusted prompt: anyone may change their own, not
 * only administrators. Nobody removes themselves here, and the last
 * administrator stays one.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <rat/sudo.h>

#include "gfx.h"
#include "libintl.h"
#include "rat.h"
#include "rootrun.h"
#include "uiform.h"
#include "users.h"

#define _(s) gettext(s)

#include "userset_ui.c"
#include "adduser_ui.c"
#include "setpw_ui.c"
#include "removeuser_ui.c"

static char ui[24 * 1024];
static char me[USERS_NAME_MAX];

/* s, XML-escaped, appended at o; the new end. */
static size_t add(char *out, size_t o, size_t cap, const char *s, int escape)
{
    for (; *s; s++) {
        const char *e = !escape ? 0 : *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;"
                      : *s == '"' ? "&quot;" : 0;
        char one[2] = { *s, 0 };
        for (const char *t = e ? e : one; *t; t++)
            if (o + 1 < cap)
                out[o++] = *t;
    }
    out[o < cap ? o : cap - 1] = '\0';
    return o;
}

/* "anna (Anna Kovács) - administrator, you": a list item. */
static void item_text(const struct users_entry *u, char *out, size_t cap)
{
    int admin = users_member("wheel", u->name), mine = !strcmp(u->name, me);
    char tags[96] = "";
    if (admin && mine)
        snprintf(tags, sizeof tags, " - %s", _("administrator, you"));
    else if (admin)
        snprintf(tags, sizeof tags, " - %s", _("administrator"));
    else if (mine)
        snprintf(tags, sizeof tags, " - %s", _("you"));
    if (u->full[0])
        snprintf(out, cap, "%s (%s)%s", u->name, u->full, tags);
    else
        snprintf(out, cap, "%s%s", u->name, tags);
}

/* A form's values file: key=value lines. */
static void write_values(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

/* Show the form ui (filled from kv) with values; 0 OK or a button, 1
   cancelled. */
static int show(const char *tmpl, const char *const *kv, const char *values, char *res, size_t cap)
{
    if (uf_fill(ui, sizeof ui, tmpl, kv) < 0)
        return 1;
    char path[48];
    snprintf(path, sizeof path, "/tmp/.userset-%d", (int)getpid());
    write_values(path, values ? values : "");
    int r = gfx_form(ui, path, res, cap);
    unlink(path);
    return r;
}

/* What a root command said, if it did not end with its done line. */
static int report(int r, const char *out, const char *done)
{
    if (r == 0 && strstr(out, done))
        return 0;
    char msg[4400];
    if (r < 0)
        snprintf(msg, sizeof msg, _("Could not run sudo: %s."), strerror(errno));
    else
        snprintf(msg, sizeof msg, "%s\n\n%s", _("The change was not made."), out);
    gfx_error(msg);
    return -1;
}

static int run(char *const argv[], const char *input, const char *done)
{
    static char out[4096];
    return report(root_run_input(argv, input, out, sizeof out), out, done);
}

/* A new password, typed twice: 0, or -1 (cancelled or not the same). */
static int ask_password(const char *who, char *pw, size_t cap)
{
    static char res[2048];
    const char *kv[] = { "who", who, 0 };
    for (;;) {
        if (show(setpw_ui, kv, NULL, res, sizeof res) != 0)
            return -1;
        char again[128];
        if (!gfx_form_get(res, "password", pw, cap))
            pw[0] = '\0';
        if (!gfx_form_get(res, "again", again, sizeof again))
            again[0] = '\0';
        int same = !strcmp(pw, again);
        memset(again, 0, sizeof again);
        memset(res, 0, sizeof res);
        if (!users_password_ok(pw))
            gfx_error(_("A password is 1 to 63 characters."));
        else if (!same)
            gfx_error(_("The two passwords are not the same."));
        else
            return 0;
    }
}

static void add_user(void)
{
    static char res[2048], values[512];
    values[0] = '\0';
    for (;;) {
        if (show(adduser_ui, NULL, values, res, sizeof res) != 0)
            return;
        char name[64] = "", full[128] = "", pw[128] = "", again[128] = "", admin[8] = "";
        gfx_form_get(res, "name", name, sizeof name);
        gfx_form_get(res, "full", full, sizeof full);
        gfx_form_get(res, "password", pw, sizeof pw);
        gfx_form_get(res, "again", again, sizeof again);
        gfx_form_get(res, "admin", admin, sizeof admin);
        memset(res, 0, sizeof res);
        int same = !strcmp(pw, again);
        memset(again, 0, sizeof again);
        /* Shown again as it was, without the passwords. */
        snprintf(values, sizeof values, "name=%s\nfull=%s\nadmin=%s\n", name, full, admin);
        struct users_entry u;
        const char *why = !users_name_ok(name)
            ? _("A name is 1 to 31 small letters (a-z), digits, _ and -, starting with a letter.")
            : users_get(name, &u) == 0 ? _("That name is taken.")
            : !users_full_ok(full) ? _("The full name is too long, or has a ':' in it.")
            : !users_password_ok(pw) ? _("A password is 1 to 63 characters.")
            : !same ? _("The two passwords are not the same.") : NULL;
        if (why) {
            memset(pw, 0, sizeof pw);
            gfx_error(why);
            continue;
        }
        char *argv[8];
        int a = 0;
        argv[a++] = "/bin/useradd";
        if (admin[0] == '1')
            argv[a++] = "-a";
        argv[a++] = "--stdin";
        argv[a++] = name;
        if (full[0])
            argv[a++] = full;
        argv[a] = NULL;
        int r = run(argv, pw, "useradd: done");
        memset(pw, 0, sizeof pw);
        if (r == 0)
            return;
    }
}

static void remove_user(const char *name)
{
    if (!strcmp(name, me)) {
        gfx_error(_("You cannot remove your own account while you use it."));
        return;
    }
    struct users_entry u;
    if (users_get(name, &u) < 0)
        return;
    char question[300];
    snprintf(question, sizeof question, _("Remove %s? They will not be able to log in any more."), name);
    const char *kv[] = { "question", question, "home", u.home, 0 };
    static char res[1024];
    if (show(removeuser_ui, kv, NULL, res, sizeof res) != 0)
        return;
    char home[8] = "";
    gfx_form_get(res, "home", home, sizeof home);
    char *argv[] = { "/bin/userdel", home[0] == '1' ? "-r" : (char *)name, home[0] == '1' ? (char *)name : NULL, NULL };
    run(argv, NULL, "userdel: done");
}

/* Our own password, through the sudo service: it asks for the current
   one on the trusted prompt. */
static void own_password(void)
{
    char pw[128];
    if (ask_password(_("Your new password. Then the system asks for your current one."), pw, sizeof pw) < 0)
        return;
    static struct sudo_request rq;
    int64_t sudo = sys_lookup("sudo");
    rq.op = SUDO_PASSWD;
    rq.argc = 1;
    size_t n = strlen(pw) + 1;
    memcpy(rq.args, pw, n);
    memset(pw, 0, sizeof pw);
    struct sudo_reply rp = { .result = -1 };
    int64_t r = sudo < 0 ? sudo : sys_call((uint64_t)sudo, &rq, sizeof rq - SUDO_ARGS_MAX + n, &rp, sizeof rp);
    memset(rq.args, 0, n);
    if (r >= 0 && rp.result == SUDO_STARTED)
        gfx_info(_("Your password is changed."));
    else if (rp.result != SUDO_CANCELLED)
        gfx_error(rp.result == SUDO_WRONG_PASSWORD ? _("Wrong password: it is not changed.")
                  : rp.result == SUDO_NOT_ALLOWED ? _("Your account has no password to change: an administrator sets it.")
                  : _("The password could not be changed."));
}

static void set_password(const char *name)
{
    if (!strcmp(name, me)) {
        own_password();
        return;
    }
    char who[200], pw[128];
    snprintf(who, sizeof who, _("A new password for %s."), name);
    if (ask_password(who, pw, sizeof pw) < 0)
        return;
    char *argv[] = { "/bin/passwd", "--stdin", (char *)name, NULL };
    run(argv, pw, "passwd: done");
    memset(pw, 0, sizeof pw);
}

int main(void)
{
    textdomain("userset");
    snprintf(me, sizeof me, "%s", getenv("USER") ? getenv("USER") : "");
    static char items[16 * 1024], res[4096], info[400], values[320];
    char selected[300] = "";
    for (;;) {
        struct users_entry list[64];
        int n = users_list(list, 64), first = 1;
        size_t o = 0;
        items[0] = '\0';
        for (int i = 0; i < n; i++) {
            if (list[i].uid < USERS_FIRST_UID)
                continue;               /* root and the system's */
            char t[200];
            item_text(&list[i], t, sizeof t);
            if (!first)
                o = add(items, o, sizeof items, "</string></property></item><item><property name=\"text\"><string>", 0);
            first = 0;
            o = add(items, o, sizeof items, t, 1);
            if (!selected[0] && !strcmp(list[i].name, me))
                snprintf(selected, sizeof selected, "%s", t);
        }
        snprintf(info, sizeof info, "%s",
                 users_member("wheel", me) ? _("You are an administrator: you may change the accounts. Each change asks for your password.")
                                           : _("Only an administrator may change the accounts; you may set your own password."));
        const char *kv[] = { "users", items, "info", info, 0 };
        snprintf(values, sizeof values, "user=%s\n", selected);
        if (show(userset_ui, kv, values, res, sizeof res) != 0)
            return 0;
        char v[8], name[USERS_NAME_MAX] = "";
        if (gfx_form_get(res, "user", selected, sizeof selected)) {
            size_t k = strcspn(selected, " ");
            if (k < sizeof name) {
                memcpy(name, selected, k);
                name[k] = '\0';
            }
        }
        if (gfx_form_get(res, "addUser", v, sizeof v) && v[0] == '1') {
            add_user();
            continue;
        }
        if (!name[0]) {
            gfx_info(_("Choose a user in the list first."));
            continue;
        }
        if (gfx_form_get(res, "removeUser", v, sizeof v) && v[0] == '1') {
            remove_user(name);
            selected[0] = '\0';
        } else if (gfx_form_get(res, "setPassword", v, sizeof v) && v[0] == '1') {
            set_password(name);
        } else if ((gfx_form_get(res, "makeAdmin", v, sizeof v) && v[0] == '1') ||
                   (gfx_form_get(res, "notAdmin", v, sizeof v) && v[0] == '1')) {
            int make = gfx_form_get(res, "makeAdmin", v, sizeof v) && v[0] == '1';
            char *argv[] = { "/bin/usermod", make ? "-a" : "-A", name, NULL };
            run(argv, NULL, "usermod: done");
        }
        /* The item text changes (administrator or not): find it again. */
        struct users_entry u;
        if (selected[0] && users_get(name, &u) == 0)
            item_text(&u, selected, sizeof selected);
        else
            selected[0] = '\0';
    }
}
