/*
 * svcset - the Daemons panel (Settings > Daemons; docs/daemons.md).
 *
 * The system's daemons as the daemon manager (svcd) has them: each one's
 * state, process, whether it starts at boot, and what it runs. Anyone may
 * look: the list comes from svcd itself (SVC_LIST). The buttons change
 * things, which takes root: each runs the daemon command through sudo
 * (lib/rootrun, one password prompt), which ends with "daemon: done" when
 * it worked. The log is readable by root only, so Show the log reads it
 * the same way (daemon log NAME -n 60).
 *
 * The list is read again after every change, and with Refresh.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <rat/svc.h>

#include "gfx.h"
#include "libintl.h"
#include "rat.h"
#include "rootrun.h"
#include "uiform.h"

#define _(s)  gettext(s)
#define N_(s) (s)

#include "svcset_ui.c"
#include "log_ui.c"

/* svc.h's states, as the list shows them (SVC_STOPPED ... SVC_FAILED). */
static const char *const states[] = {
    N_("stopped"), N_("starting"), N_("running"), N_("stopping"), N_("paused"), N_("failed"),
};

static struct svc_info svcs[SVC_MAX];
static char texts[SVC_MAX][200];       /* each one's row in the list */
static int nsvcs;
static int svcd_up;
static char ui[48 * 1024];
static char out[16 * 1024];

static const char *state_text(uint32_t s)
{
    return s < sizeof states / sizeof states[0] ? _(states[s]) : "?";
}

/* svcd's list, and each row's text. */
static void read_list(void)
{
    nsvcs = 0;
    int64_t svcd = sys_lookup("svcd");
    svcd_up = svcd >= 0;
    for (uint32_t i = 0; svcd_up && nsvcs < SVC_MAX; i++) {
        struct svc_request rq;
        struct svc_reply rp;
        memset(&rq, 0, sizeof rq);
        memset(&rp, 0, sizeof rp);
        rq.op = SVC_LIST;
        rq.index = i;
        if (sys_call((uint64_t)svcd, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0)
            break;
        struct svc_info *in = &svcs[nsvcs];
        *in = rp.info;
        char pid[24] = "";
        if (in->pid)
            snprintf(pid, sizeof pid, ", pid %lld", (long long)in->pid);
        snprintf(texts[nsvcs], sizeof texts[nsvcs], "%s  -  %s%s  -  %s  -  %s", in->name,
                 state_text(in->state), pid, in->enabled ? _("starts at boot") : _("not at boot"),
                 in->what);
        nsvcs++;
    }
}

/* s, XML-escaped, appended at o; the new end. */
static size_t add(char *buf, size_t o, size_t cap, const char *s, int escape)
{
    for (; *s; s++) {
        const char *e = !escape ? 0 : *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;"
                      : *s == '"' ? "&quot;" : 0;
        char one[2] = { *s, 0 };
        for (const char *t = e ? e : one; *t; t++)
            if (o + 1 < cap)
                buf[o++] = *t;
    }
    buf[o < cap ? o : cap - 1] = '\0';
    return o;
}

/* Is the user in the group wheel (an administrator)? */
static int administrator(void)
{
    const char *me = getenv("USER");
    char line[512];
    FILE *f = fopen("/etc/group", "r");
    int yes = 0;
    if (!f || !me)
        return f ? (fclose(f), 0) : 0;
    while (!yes && fgets(line, sizeof line, f)) {
        if (strncmp(line, "wheel:", 6))
            continue;
        char *members = strrchr(line, ':');
        for (char *m = strtok(members ? members + 1 : line, ",\r\n"); m; m = strtok(NULL, ",\r\n"))
            yes |= !strcmp(m, me);
    }
    fclose(f);
    return yes;
}

/* Show a form (filled from kv) with values; 0 OK or a button, 1 closed. */
static int show(const char *tmpl, const char *const *kv, const char *values, char *res, size_t cap)
{
    if (uf_fill(ui, sizeof ui, tmpl, kv) < 0)
        return 1;
    char path[48];
    snprintf(path, sizeof path, "/tmp/.svcset-%d", (int)getpid());
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(values ? values : "", f);
        fclose(f);
    }
    int r = gfx_form(ui, path, res, cap);
    unlink(path);
    return r;
}

/* The lines the daemon command wrote about itself ("daemon: ..."), for
   a message when it did not work. */
static void said(const char *text, char *msg, size_t cap)
{
    size_t o = 0;
    msg[0] = '\0';
    for (const char *l = text; *l; ) {
        const char *e = strchr(l, '\n');
        size_t len = e ? (size_t)(e - l) : strlen(l);
        if (len > 7 && !strncmp(l, "daemon:", 7) && strncmp(l, "daemon: done", 12) && o + len + 2 < cap) {
            memcpy(msg + o, l, len);
            o += len;
            msg[o++] = '\n';
            msg[o] = '\0';
        }
        l += len + (e ? 1 : 0);
    }
}

/* daemon <op> <name>, as root. 0 if it was done. */
static int change(const char *op, const char *name)
{
    char *argv[] = { "/bin/daemon", (char *)op, (char *)name, NULL };
    int r = root_run(argv, out, sizeof out);
    if (r == 0 && strstr(out, "daemon: done"))
        return 0;
    if (r == 1 && strstr(out, "cancelled"))
        return -1;                      /* the password prompt was cancelled */
    char msg[1200], why[1000];
    said(out, why, sizeof why);
    if (r < 0)
        snprintf(msg, sizeof msg, _("Could not run sudo: %s."), strerror(errno));
    else if (r == 1)
        snprintf(msg, sizeof msg, "%s\n\n%.900s", _("sudo refused."), out);
    else
        snprintf(msg, sizeof msg, "%s\n\n%.900s", _("The change was not made."), why[0] ? why : out);
    gfx_error(msg);
    return -1;
}

static void show_log(const struct svc_info *in)
{
    char *argv[] = { "/bin/daemon", "log", (char *)in->name, "-n", "60", NULL };
    int r = root_run(argv, out, sizeof out);
    if (r == 1 && strstr(out, "cancelled"))
        return;
    if (r != 0) {
        char msg[1200];
        if (r < 0)
            snprintf(msg, sizeof msg, _("Could not run sudo: %s."), strerror(errno));
        else
            snprintf(msg, sizeof msg, "%s\n\n%.900s", _("sudo refused."), out);
        gfx_error(msg);
        return;
    }
    static char log[20 * 1024];
    add(log, 0, sizeof log, out, 1);
    char title[200];
    snprintf(title, sizeof title, _("The last lines of %s's log (/var/log/daemons/%s.log):"), in->name,
             in->name);
    static char res[512];
    const char *kv[] = { "title", title, "log", log, 0 };
    show(log_ui, kv, "", res, sizeof res);
}

int main(void)
{
    textdomain("svcset");
    int admin = administrator();
    static char items[SVC_MAX * 260], res[4096], info[400], values[300];
    char selected[200] = "", keep[SVC_NAME_MAX] = "";
    for (;;) {
        read_list();
        for (int i = 0; keep[0] && i < nsvcs; i++)
            if (!strcmp(svcs[i].name, keep))
                snprintf(selected, sizeof selected, "%s", texts[i]);
        size_t o = 0;
        items[0] = '\0';
        for (int i = 0; i < nsvcs; i++) {
            if (i)
                o = add(items, o, sizeof items, "</string></property></item><item><property name=\"text\"><string>", 0);
            o = add(items, o, sizeof items, texts[i], 1);
        }
        snprintf(info, sizeof info, "%s",
                 !svcd_up ? _("The daemon manager (svcd) is not running.")
                 : !nsvcs ? _("There are no daemons. A daemon pack brings its own when it is installed; "
                              "others are files in /etc/daemons.")
                 : !admin ? _("These are the system's daemons. Only an administrator may start, stop or change them.")
                 : _("Choose a daemon. Each change asks for your password."));
        const char *kv[] = { "items", items, "info", info, 0 };
        snprintf(values, sizeof values, "svc=%s\n", selected);
        if (show(svcset_ui, kv, values, res, sizeof res) != 0)
            return 0;

        const struct svc_info *sel = NULL;
        if (gfx_form_get(res, "svc", selected, sizeof selected))
            for (int i = 0; i < nsvcs; i++)
                if (!strcmp(texts[i], selected))
                    sel = &svcs[i];
        snprintf(keep, sizeof keep, "%s", sel ? sel->name : "");
        char v[8];
#define PRESSED(name) (gfx_form_get(res, name, v, sizeof v) && v[0] == '1')
        if (PRESSED("refresh"))
            continue;
        const char *op = PRESSED("startSvc") ? "start" : PRESSED("stopSvc") ? "stop"
                       : PRESSED("restartSvc") ? "restart" : PRESSED("pauseSvc") ? "pause"
                       : PRESSED("resumeSvc") ? "resume" : PRESSED("bootSvc") ? "boot"
                       : PRESSED("logSvc") ? "log" : NULL;
        if (!op)
            continue;
        if (!sel) {
            gfx_info(_("Choose a daemon in the list first."));
            continue;
        }
        if (!admin) {
            gfx_error(_("Only an administrator may do this."));
            continue;
        }
        if (!strcmp(op, "log")) {
            show_log(sel);
            continue;
        }
        if (!strcmp(op, "boot"))
            op = sel->enabled ? "disable" : "enable";
        else if (!strcmp(op, "pause") && sel->state != SVC_RUNNING) {
            gfx_info(_("Only a running daemon can be paused."));
            continue;
        } else if (!strcmp(op, "resume") && sel->state != SVC_PAUSED) {
            gfx_info(_("It is not paused."));
            continue;
        }
        change(op, sel->name);
    }
}
