/* smtp.c - sending: SMTP (RFC 5321) with STARTTLS and AUTH. */
#include <ctype.h>

#include "mail_in.h"

#define LAST_ANSWER 600                 /* seconds: a server may look through the message first (RFC 5321, 4.5.3.2) */

struct talk { struct net *net; struct buf in; char *why; size_t nwhy; int plain, login, tls; unsigned long max; };

/* Say it, and read the answer: its code; -1: gone. */
static int say(struct talk *t, const char *s, size_t n)
{
    if (s && net_write(t->net, s, n) != 0) {
        snprintf(t->why, t->nwhy, "the connection broke");
        return -1;
    }
    t->in.n = 0;
    for (;;) {
        size_t at = t->in.n;
        long k = net_line(t->net, &t->in);
        if (k < 3 || t->in.n > 256 << 10) {
            snprintf(t->why, t->nwhy, "the server closed the connection");
            return -1;
        }
        const char *l = t->in.s + at;
        if (k > 4 && !strncasecmp(l + 4, "AUTH", 4)) {
            t->plain |= strstr(l, "PLAIN") != NULL;
            t->login |= strstr(l, "LOGIN") != NULL;
        }
        if (k > 4 && !strncasecmp(l + 4, "STARTTLS", 8)) t->tls = 1;
        if (k > 4 && !strncasecmp(l + 4, "SIZE ", 5)) t->max = strtoul(l + 9, NULL, 10);
        if (k == 3 || l[3] != '-') {
            int code = atoi(l);
            if (code >= 400) snprintf(t->why, t->nwhy, "the server says: %.250s", l + (k > 4 ? 4 : 0));
            return code;
        }
        put(&t->in, "\n", 1);
    }
}
static int says(struct talk *t, const char *s) { return say(t, s, strlen(s)); }

static int say64(struct talk *t, const char *head, const char *s, size_t n)
{
    struct buf b = { 0 };
    puts_(&b, head);
    base64(&b, s, n, 0);
    puts_(&b, "\r\n");
    int r = b.failed ? -1 : say(t, b.s, b.n);
    if (b.s) memset(b.s, 0, b.n);
    free(b.s);
    return r;
}

static int hello(struct talk *t)
{
    t->plain = t->login = t->tls = 0;
    /* Not this computer's name: that is nobody's business. */
    return says(t, "EHLO [127.0.0.1]\r\n") == 250 ? 0 : -1;
}

static int login(struct talk *t, const MailServer *s)
{
    if (!*s->user)
        return 0;
    if (t->plain) {
        struct buf p = { 0 };
        put(&p, "", 1);
        put(&p, s->user, strlen(s->user) + 1);
        puts_(&p, s->password);
        int r = p.failed ? -1 : say64(t, "AUTH PLAIN ", p.s, p.n);
        if (p.s) memset(p.s, 0, p.n);
        free(p.s);
        return r == 235 ? 0 : -1;
    }
    if (t->login)
        return says(t, "AUTH LOGIN\r\n") == 334 && say64(t, "", s->user, strlen(s->user)) == 334 && say64(t, "", s->password, strlen(s->password)) == 235 ? 0 : -1;
    snprintf(t->why, t->nwhy, "the server takes no password this way");
    return -1;
}

static int message(struct talk *t, const char *raw, size_t n)
{
    struct buf b = { 0 };
    if (says(t, "DATA\r\n") != 354)
        return -1;
    int start = 1;
    for (size_t i = 0; i < n;) {        /* lines that begin with a dot get another; line ends are \r\n */
        const char *e = memchr(raw + i, '\n', n - i);
        size_t len = e ? (size_t)(e - raw) - i : n - i, cut = len && raw[i + len - 1] == '\r' ? len - 1 : len;
        if (start && raw[i] == '.') put(&b, ".", 1);
        put(&b, raw + i, cut);
        put(&b, "\r\n", 2);
        i += len + 1;
        if (b.n > 60000 || i >= n) {
            if (b.failed || net_write(t->net, b.s, b.n) != 0) {
                snprintf(t->why, t->nwhy, "the connection broke");
                free(b.s);
                return -1;
            }
            b.n = 0;
        }
    }
    free(b.s);
    net_patience(t->net, LAST_ANSWER);
    int r = says(t, ".\r\n");
    net_patience(t->net, 10);           /* (only the goodbye follows) */
    if (r < 0) snprintf(t->why, t->nwhy, "the connection broke before the server confirmed it: it may have been sent");
    return r == 250 ? 0 : -1;
}

int smtp_send(const MailServer *s, const MailAddress *from, const char *const *lists, const char *raw, size_t n, char *why, size_t nwhy)
{
    struct talk t = { .why = why, .nwhy = nwhy };
    char line[700];
    int bad = 0, people = 0;
    *why = '\0';
    if (s->security == MAIL_PLAIN && !mail_host_local(s->host)) {
        snprintf(why, nwhy, "without encryption only a server on this computer is used");
        return -1;
    }
    if (!mail_address_ok(from->address)) {
        snprintf(why, nwhy, "not an address: %.150s", from->address);
        return -1;
    }
    MailAddress a;
    const char *p;
    for (int k = 0; lists[k]; k++)
        for (p = lists[k]; mail_address_next(&p, &a) == 0; people++)
            if (!mail_address_ok(a.address)) {
                snprintf(why, nwhy, "not an address: %.150s", a.address);
                return -1;
            }
    if (!people) {
        snprintf(why, nwhy, "nobody to send it to");
        return -1;
    }
    if (!(t.net = net_open(s, s->security == MAIL_TLS, why, nwhy)))
        return -1;
    bad = say(&t, NULL, 0) != 220 || hello(&t) != 0;
    if (!bad && s->security == MAIL_STARTTLS) {
        if (!t.tls) {
            snprintf(why, nwhy, "the server has no encryption (STARTTLS)");
            bad = 1;
        } else {
            bad = says(&t, "STARTTLS\r\n") != 220 || net_tls(t.net, s->host, why, nwhy) != 0 || hello(&t) != 0;
        }
    }
    if (!bad) bad = login(&t, s) != 0;
    if (!bad && t.max && n > t.max) {
        snprintf(why, nwhy, "the message is too big for the server (%lu KB at most)", t.max / 1024);
        bad = 1;
    }
    if (!bad) {
        snprintf(line, sizeof line, "MAIL FROM:<%s>\r\n", from->address);
        bad = says(&t, line) != 250;
    }
    for (int k = 0; lists[k] && !bad; k++)
        for (p = lists[k]; !bad && mail_address_next(&p, &a) == 0;) {
            snprintf(line, sizeof line, "RCPT TO:<%s>\r\n", a.address);
            int r = says(&t, line);
            if (r != 250 && r != 251) { /* one refused: nobody gets it, and it can be corrected */
                char what[260];
                snprintf(what, sizeof what, "%.200s", why);
                if (r > 0) snprintf(why, nwhy, "%.100s: %s", a.address, what);
                bad = 1;
            }
        }
    if (!bad) bad = message(&t, raw, n) != 0;
    if (bad && !*why) snprintf(why, nwhy, "the server's answer was not understood");
    net_write(t.net, "QUIT\r\n", 6);
    net_close(t.net);
    free(t.in.s);
    return bad ? -1 : 0;
}
