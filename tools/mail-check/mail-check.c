/*
 * mail-check - Mail's threads (apps/mail/worker.c) and libmail against
 * servers that misbehave (server.py, which starts this):
 *   mail-check IMAPPORT SMTPPORT DIRECTORY [slow]
 */
#include <arpa/inet.h>
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "app.h"

static int port, sport, failed;
static void check(int ok, const char *what)
{
    printf("mail-check: %s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    failed += !ok;
}
static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* What the server has: "CTL uids box folder". */
static const char *ctl(const char *line)
{
    static char t[2000];
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int fd = socket(AF_INET, SOCK_STREAM, 0), n = 0;
    FILE *f = connect(fd, (struct sockaddr *)&a, sizeof a) == 0 ? fdopen(fd, "r+") : NULL;
    *t = '\0';
    if (f && fgets(t, sizeof t, f)) {
        fseek(f, 0, SEEK_CUR);
        dprintf(fd, "CTL %s\r\n", line);
        if (!fgets(t, sizeof t, f)) *t = '\0';
    }
    if (f) fclose(f);
    else close(fd);
    (void)n;
    t[strcspn(t, "\r\n")] = '\0';
    return t;
}
static int is(const char *line, const char *want, double seconds)       /* it becomes so in this time */
{
    double end = now() + seconds;
    while (strcmp(ctl(line), want)) {
        if (now() > end) {
            printf("mail-check: %s: \"%s\", not \"%s\"\n", line, ctl(line), want);
            return 0;
        }
        usleep(50000);
    }
    return 1;
}

static struct account *account(int id, const char *mode, int at)
{
    struct account *a = calloc(1, sizeof *a);
    a->id = id;
    a->in = (MailServer){ "127.0.0.1", at, MAIL_PLAIN, "", "x" };
    snprintf(a->in.user, sizeof a->in.user, "%s", mode);
    return a;
}

/* Wait for an answer of this kind; others are dropped. The caller frees it. */
static struct answer *wait_for(int account, int what, double seconds)
{
    for (double end = now() + seconds; now() < end; usleep(10000))
        for (struct answer *a; (a = answer_next()) != NULL; answer_free(a))
            if (a->account == account && a->what == what) return a;
    return NULL;
}
static int came(int account, int what, double seconds)
{
    struct answer *a = wait_for(account, what, seconds);
    answer_free(a);
    return a != NULL;
}

static void send_job(struct worker *w, int what, const uint32_t *u, int n, uint32_t validity, const char *to)
{
    struct job *j = job_new(what, "INBOX", u, n);
    j->validity = validity;
    j->flags = MAIL_SEEN;
    j->on = 1;
    snprintf(j->to, sizeof j->to, "%s", to ? to : "");
    worker_do(w, j);
}
static void count(void *data, const struct job *j) { *(int *)data += j->n; }
static int written(int id)              /* the changes on the disk */
{
    char p[500];
    int n = 0;
    snprintf(p, sizeof p, "%s/%d/%%todo", data_dir, id);
    DIR *d = opendir(p);
    for (struct dirent *e; d && (e = readdir(d)) != NULL;) n += *e->d_name != '.';
    if (d) closedir(d);
    return n;
}

static void changes(void)
{
    struct account *a = account(1, "ok", port);
    struct worker *w = worker_start(a);
    uint32_t u[] = { 2, 3 }, one[] = { 5 };
    check(came(1, A_SYNCED, 5), "a folder read");
    send_job(w, J_DELETE, u, 2, 7, NULL);
    send_job(w, J_MOVE, one, 1, 7, "Trash");
    check(is("uids ok INBOX", "1,4,6", 5) && is("uids ok Trash", "7", 5), "deleted and moved");
    usleep(300000);
    check(written(1) == 0, "nothing of it left to do");
    ctl("renumber ok");
    send_job(w, J_DELETE, one, 1, 7, NULL);
    struct answer *f = wait_for(1, A_FAILED, 5);
    check(f && f->job == J_DELETE && is("uids ok INBOX", "3,5", 1), "numbered anew: another message is not deleted instead");
    answer_free(f);
    worker_stop(w);
    /* Refused: told, and not tried for ever. */
    struct account *n = account(8, "nochange", port);
    w = worker_start(n);
    came(8, A_SYNCED, 5);
    send_job(w, J_DELETE, u, 2, 7, NULL);
    f = wait_for(8, A_FAILED, 5);
    int left = 0;
    worker_waiting(w, "INBOX", count, &left);
    check(f && strstr(f->why, "Read only") && !left && !written(8), "a change refused is told, and nothing hides the messages any more");
    answer_free(f);
    worker_stop(w);
    free(n);
    free(a);
}

static void offline(void)
{
    struct account *a = account(2, "offline", 1);       /* (nobody answers there) */
    struct worker *w = worker_start(a);
    uint32_t u[] = { 2, 3 }, one[] = { 4 };
    send_job(w, J_DELETE, u, 2, 7, NULL);
    send_job(w, J_MARK, one, 1, 7, NULL);
    int n = 0;
    worker_waiting(w, "INBOX", count, &n);
    check(n == 3 && written(2) == 2 && !worker_busy(w), "without a connection changes wait, written down");
    worker_stop(w);
    a->in.port = port;
    w = worker_start(a);
    check(is("uids offline INBOX", "1,4s,5,6", 5), "the next start does them");
    usleep(300000);
    check(written(2) == 0, "once");
    /* The accounts change while work waits: nothing is lost or done by two. */
    char box[] = "uids slow INBOX";
    a->id = 3;
    strcpy(a->in.user, "slow");
    w = worker_start(a);
    came(3, A_SYNCED, 5);
    for (uint32_t i = 1; i < 6; i++) send_job(w, J_DELETE, &i, 1, 7, NULL);
    for (int i = 0; i < 4; i++) {
        usleep(150000);
        worker_stop(w);
        w = worker_start(a);
    }
    check(is(box, "6", 15), "a worker replaced again and again loses nothing");
    usleep(500000);
    check(written(3) == 0, "and leaves nothing");
    worker_stop(w);
    free(a);
}

static void patience(void)
{
    struct account *a = account(4, "refused", port), *b = account(5, "noselect", port), *c = account(6, "between", port);
    struct worker *w = worker_start(a), *v = worker_start(b), *x = worker_start(c);
    sleep(2);
    struct job *j = job_new(J_SYNC, "INBOX", NULL, 0);
    worker_do(w, j);
    sleep(1);
    check(is("count refused LOGIN", "1", 0), "a refused password is not tried again by itself");
    j = job_new(J_SYNC, "INBOX", NULL, 0);
    j->on = 1;
    worker_do(w, j);
    check(is("count refused LOGIN", "2", 3), "but when the user asks");
    int n = atoi(ctl("count noselect SELECT"));
    check(n > 0 && n < 4, "an inbox refused is not asked for without a pause");
    struct answer *s;
    int news = 0;
    while (!news && (s = wait_for(6, A_SYNCED, 5)) != NULL) {
        news = s->unseen == 7;
        answer_free(s);
    }
    check(is("count between SELECT", "4", 5), "what comes between looking and waiting is seen");
    (void)news;
    worker_stop(w);
    worker_stop(v);
    worker_stop(x);
    free(a);
    free(b);
    free(c);
}

static MailImap *open_box(const char *mode)
{
    char why[300];
    struct account *a = account(9, mode, port);
    MailState st;
    MailImap *c = imap_open(&a->in, why, sizeof why);
    if (c) imap_select(c, "INBOX", &st);
    free(a);
    return c;
}

static void library(void)
{
    MailImap *c = open_box("big");
    size_t n = 0;
    uint32_t *u = NULL;
    char *raw = imap_message(c, 1, &n);
    check(!raw && strstr(imap_error(c), "too big") && !imap_lost(c) && imap_search(c, "x", &u) == 0, "a message too big: told, and the connection goes on");
    free(raw);
    free(u);
    imap_close(c);
    c = open_box("bye");
    check(imap_wait(c, 3000) == -1 && imap_lost(c) && strstr(imap_error(c), "maintenance"), "the server's goodbye is told");
    imap_close(c);
    c = open_box("chatty");
    double t = now();
    check(imap_wait(c, 1000) == 0 && now() - t < 2, "a talkative server does not make the waiting longer");
    imap_close(c);

    char why[300];
    MailServer o = { "127.0.0.1", sport, MAIL_PLAIN, "", "" };
    MailAddress from = { "", "breaks@x.org" };
    const char *const to[] = { "a@x.org", NULL };
    static const char m[] = "Subject: x\r\n\r\nx\r\n";
    check(smtp_send(&o, &from, to, m, sizeof m - 1, why, sizeof why) == -1 && strstr(why, "may have been sent"), "a connection that breaks at the end: told as it is");
    strcpy(from.address, "endless@x.org");
    check(smtp_send(&o, &from, to, m, sizeof m - 1, why, sizeof why) == -1, "an answer without end is not read for ever");
    strcpy(from.address, "ok@x.org");
    check(smtp_send(&o, &from, to, m, sizeof m - 1, why, sizeof why) == 0, "sent");
}

static void *slow(void *data)
{
    char why[300];
    MailServer o = { "127.0.0.1", sport, MAIL_PLAIN, "", "" };
    MailAddress from = { "", "slow@x.org" };
    const char *const to[] = { "a@x.org", NULL };
    (void)data;
    check(smtp_send(&o, &from, to, "x: y\r\n\r\nx\r\n", 11, why, sizeof why) == 0, "a server that takes 70 seconds to say yes");
    return NULL;
}

int main(int argc, char **argv)
{
    pthread_t t;
    if (argc < 4)
        return 2;
    port = atoi(argv[1]);
    sport = atoi(argv[2]);
    snprintf(data_dir, sizeof data_dir, "%s", argv[3]);
    if (argc > 4) pthread_create(&t, NULL, slow, NULL);
    changes();
    offline();
    patience();
    library();
    if (argc > 4) pthread_join(t, NULL);
    sleep(1);                           /* (the workers end by themselves) */
    for (struct answer *a; (a = answer_next()) != NULL;) answer_free(a);
    printf(failed ? "mail-check: %d FAILED\n" : "mail-check: all passed\n", failed);
    return failed != 0;
}
