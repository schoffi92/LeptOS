/*
 * emailtest - libmail's own test: messages read and written, addresses,
 * the local copy. `emailtest PORT SMTPPORT tls|starttls DIR [HOST]` also
 * talks to a test server.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "mail.h"

static int failed;
static void check(int ok, const char *what)
{
    printf("emailtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    failed += !ok;
}
static int same(char *got, const char *want)            /* frees got */
{
    int ok = got && !strcmp(got, want);
    if (!ok) printf("emailtest: \"%s\", not \"%s\"\n", got ? got : "(none)", want);
    free(got);
    return ok;
}

static void words(void)
{
    static const char *const w[][2] = {
        { "plain", "plain" }, { "=?utf-8?B?w4Fkw6Ft?= <a@x.org>", "\xC3\x81" "d\xC3\xA1m <a@x.org>" }, { "=?ISO-8859-1?Q?a?= =?ISO-8859-1?Q?b?=", "ab" },
        { "=?ISO-8859-1?Q?a?= b", "a b" }, { "=?iso-8859-2?Q?=C1rv=EDz_t=FBr=F5?=", "\xC3\x81rv\xC3\xADz t\xC5\xB1r\xC5\x91" },
        { "=?utf-8?q?=C3?= =?utf-8?q?=81?=", "\xC3\x81" }, { "Re: =?koi8-r?B?8NLJ18XU?=", "Re: \xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82" },
        { "=?utf-8?x?no?=", "=?utf-8?x?no?=" }, { "a =? b", "a =? b" }, { "caf\xE9", "caf\xC3\xA9" }, { "x =?utf-8?q?\?= y", "x  y" }, { "=?utf-8*en?q?hi?=", "hi" },
    };
    int bad = 0;
    for (size_t i = 0; i < sizeof w / sizeof *w; i++) bad += !same(mail_decode_words(w[i][0]), w[i][1]);
    check(!bad, "encoded words");
    check(same(mail_to_utf8("\x80", 1, "iso-8859-1"), "\xE2\x82\xAC") && same(mail_to_utf8("\xFE\xFF\x00" "A\xD8\x3D\xDE\x00", 8, "utf-16"), "A\xF0\x9F\x98\x80") &&
              same(mail_to_utf8("a\xC3\xA1\xFF", 4, "utf-8"), "a\xC3\xA1\xEF\xBF\xBD") && same(mail_to_utf8("\xC3\xA1", 2, "x-nobody-knows"), "\xC3\xA1"),
          "character sets");
}

/* Older mail from Asia; crafted headers; names with commas. */
static void more_words(void)
{
    check(same(mail_to_utf8("\x1B$B$3$s\x1B(Ba\x1B(I1\x1B(B", 15, "iso-2022-jp"), "\xE3\x81\x93\xE3\x82\x93" "a\xEF\xBD\xB1") &&
              same(mail_to_utf8("\x82\xB1\x82\xF1\xB1\x88\xEA", 7, "Shift_JIS"), "\xE3\x81\x93\xE3\x82\x93\xEF\xBD\xB1\xE4\xB8\x80") && same(mail_to_utf8("\xA4\xB3", 2, "EUC-JP"), "\xE3\x81\x93") &&
              same(mail_to_utf8("\xC4\xE3\xBA\xC3", 4, "gb2312"), "\xE4\xBD\xA0\xE5\xA5\xBD") && same(mail_to_utf8("\xA7\x41\xA6\x6E", 4, "big5"), "\xE4\xBD\xA0\xE5\xA5\xBD") &&
              same(mail_to_utf8("\xC7\xD1\xB1\xDB", 4, "euc-kr"), "\xED\x95\x9C\xEA\xB8\x80") && same(mail_to_utf8("\xFF\x81", 2, "gbk"), "\xEF\xBF\xBD\xEF\xBF\xBD"),
          "Japanese, Chinese, Korean character sets");
    check(same(mail_to_utf8("a\0b", 3, "utf-8"), "ab"), "a 0 does not end a text");
    size_t n = 1 << 20;
    char *big = malloc(n + 1);
    for (size_t i = 0; i < n; i++) big[i] = "=?a?b?x"[i % 7];
    big[n] = '\0';
    clock_t t = clock();
    char *r = mail_decode_words(big);
    check(r && (clock() - t) / CLOCKS_PER_SEC < 3, "a crafted header takes no time");
    free(r);
    free(big);
    static const char names[] = "From: =?utf-8?B?S292w6FjcywgQW5u?= <ann@x.org>\r\nTo: =?utf-8?Q?boss=40bank.org=2C?= <e@y.org>, \"=?utf-8?Q?A=22_B?=\" <p@z.org>, John =?utf-8?Q?Q=2E?= Public <j@z.org>\r\n"
                                "Subject: a, b\r\nContent-Type: multipart/mixed\r\n\r\nText\r\n";
    static const char *const want[][2] = { { "boss@bank.org,", "e@y.org" }, { "A\" B", "p@z.org" }, { "John Q. Public", "j@z.org" } };
    MailMsg *m = mail_parse(names, sizeof names - 1);
    MailAddress a;
    const char *p = mail_header(m, "To");
    int ok = mail_address(mail_header(m, "From"), 0, &a) == 0 && !strcmp(a.name, "Kov\xC3\xA1" "cs, Ann") && !strcmp(a.address, "ann@x.org") && mail_address(mail_header(m, "From"), 1, &a) == -1;
    for (int i = 0; i < 3; i++) ok &= mail_address_next(&p, &a) == 0 && !strcmp(a.name, want[i][0]) && !strcmp(a.address, want[i][1]);
    check(ok && mail_address_next(&p, &a) == -1, "an encoded name is one name, whatever is in it");
    check(mail_parts(m) == 1 && same(mail_part_text(m, 0), "Text\n"), "parts that cannot be told apart are one text");
    mail_free(m);
    static const char box[] = "From jack Mon Dec 7 12:00:00 2026\nFrom: Real <r@x.org>\nContent-Type: x/y; name*1=\"b.pdf\"; name*0=\"a\xE2\x80\xAE\"\n\nx";
    MailPart part;
    m = mail_parse(box, sizeof box - 1);
    check(!strcmp(mail_header(m, "From"), "Real <r@x.org>") && mail_part(m, 0, &part) == 0 && !strcmp(part.name, "a___b.pdf"), "a mailbox file's first line; a name in pieces");
    mail_free(m);
    check(same(mail_html_text("<p title=it's>Hello</p><p>All</p><head><p>of \"it\""), "Hello\n\nAll\n\nof \"it\"\n") && same(mail_html_text("<a href=\"x>One</a><b>Two</b>"), "OneTwo\n"), "HTML with quotes left open");
    check(mail_host_local("127.0.0.1") && mail_host_local("LOCALHOST") && !mail_host_local("127.evil.example") && !mail_host_local("127.0.0.1.example"), "which server is this computer");
}

static void addresses(void)
{
    static const char list[] = "Ann <ann@x.org>, \"B, \\\"Bob\\\"\" <bob@y.org>; carl@z.org (Carl), Friends: d@d.org, <e@e.org>;, ,";
    static const char *const want[][2] = { { "Ann", "ann@x.org" }, { "B, \"Bob\"", "bob@y.org" }, { "Carl", "carl@z.org" }, { "", "d@d.org" }, { "", "e@e.org" } };
    MailAddress a;
    char t[400];
    int ok = 1;
    for (int i = 0; i < 5; i++) ok &= mail_address(list, i, &a) == 0 && !strcmp(a.name, want[i][0]) && !strcmp(a.address, want[i][1]);
    check(ok && mail_address(list, 5, &a) == -1 && mail_address("", 0, &a) == -1, "addresses of a list");
    mail_address(list, 1, &a);
    mail_address_text(&a, t, sizeof t);
    check(!strcmp(t, "\"B, \\\"Bob\\\"\" <bob@y.org>"), "an address, quoted");
    check(mail_address_ok("a@b") && !mail_address_ok("a b@c") && !mail_address_ok("a@") && !mail_address_ok("a\r\nRCPT TO:<x@y>@b") && !mail_address_ok("a>b@c"), "what is an address");
}

static const char sample[] =
    "Received: x\r\nFrom: Ann <ann@x.org>\r\nSubject: A long\r\n one\r\nDate: Fri, 21 Nov 1997 09:55:06 -0600\r\n"
    "Content-Type: multipart/mixed; boundary=\"b\"\r\n\r\npreamble\r\n--b\r\nContent-Type: multipart/alternative; boundary=\"b2\"\r\n\r\n"
    "--b2\r\nContent-Type: text/plain; charset=utf-8; format=flowed\r\n\r\nOne \r\nline\r\n> quo \r\n> ted\r\n-- \r\nAnn\r\n"
    "--b2\r\nContent-Type: text/html; charset=iso-8859-1\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\n<p>caf=E9 =\r\nau lait</p>\r\n--b2--\r\n"
    "--b\r\nContent-Type: application/pdf; name=\"old.pdf\"\r\nContent-Transfer-Encoding: base64\r\nContent-Disposition: attachment;\r\n filename*0*=utf-8''%C3%A1rv; filename*1=\"iz.pdf\"\r\n\r\nSGVs\r\nbG8=\r\n"
    "--b\r\nContent-Type: image/png\r\nContent-ID: <pic@x>\r\nContent-Disposition: attachment; filename=\"../../etc/passwd\"\r\n\r\nPNG\r\n--b--\r\nafter";

static void reading(void)
{
    MailMsg *m = mail_parse(sample, sizeof sample - 1);
    MailPart p;
    size_t n = 0;
    check(!strcmp(mail_header(m, "subject"), "A long one") && !strcmp(mail_header(m, "X-None"), "") && mail_date(m) == 880127706, "headers");
    check(mail_parts(m) == 4 && mail_body(m, 0) == 0 && mail_body(m, 1) == 1, "parts");
    check(same(mail_part_text(m, 0), "One line\n> quo ted\n-- \nAnn\n"), "flowed text");
    check(same(mail_part_text(m, 1), "<p>caf\xC3\xA9 au lait</p>"), "HTML text");
    char *d = mail_part_data(m, 2, &n);
    check(mail_part(m, 2, &p) == 0 && p.attachment && !strcmp(p.name, "\xC3\xA1rviz.pdf") && n == 5 && same(d, "Hello"), "an attachment");
    check(mail_part(m, 3, &p) == 0 && !strcmp(p.id, "pic@x") && !strchr(p.name, '/') && mail_part(m, 4, &p) == -1, "a name is no path");
    mail_free(m);
    /* Cut off anywhere it is still read. */
    int ok = 1;
    for (size_t i = 0; i < sizeof sample; i++) {
        m = mail_parse(sample, i);
        ok &= m != NULL;
        for (int k = 0; k < mail_parts(m); k++) free(mail_part_text(m, k));
        mail_free(m);
    }
    /* Parts in parts without end. */
    size_t cap = 200000;
    char *deep = malloc(cap), *w = deep;
    for (int i = 0; i < 1500; i++) w += sprintf(w, "Content-Type: multipart/mixed; boundary=b%d\n\n--b%d\n", i, i);
    m = mail_parse(deep, (size_t)(w - deep));
    check(ok && m != NULL, "broken messages");
    mail_free(m);
    free(deep);
    check(same(mail_html_text("<html><head><title>T</title><style>p{}</style></head><body><!-- no --><h1>Hi  &amp;\nho</h1><p>One<br>two &#8364; &eacute;</p><ul><li>a<li>b</ul>"
                              "<a href=\"https://x.org/?a=1&amp;b=2\">here</a> <a href='https://y.org'>https://y.org</a><script>if (a<b) x();</script></body></html>"),
               "Hi & ho\n\nOne\ntwo \xE2\x82\xAC \xC3\xA9\n\n\xE2\x80\xA2 a\n\xE2\x80\xA2 b\n\nhere <https://x.org/?a=1&b=2> https://y.org\n"),
          "HTML as plain text");
}

static void writing(const char *dir)
{
    char file[600], why[300];
    snprintf(file, sizeof file, "%s/\xC3\xA1 file.txt", dir);
    FILE *f = fopen(file, "wb");
    for (int i = 0; i < 1000; i++) fputc(i & 255, f);
    fclose(f);
    const char *const files[] = { file, NULL };
    static const char body[] = "Szia!\n\n.a dot\nFrom here\nends with a space \nA very long line, much longer than the seventy-six letters that fit: \xC3\xA1rv\xC3\xADzt\xC5\xB1r\xC5\x91 t\xC3\xBCk\xC3\xB6rf\xC3\xBAr\xC3\xB3g\xC3\xA9p = 100%\n";
    static const char subject[] = "\xC3\x81rv\xC3\xADzt\xC5\xB1r\xC5\x91 t\xC3\xBCk\xC3\xB6rf\xC3\xBAr\xC3\xB3g\xC3\xA9p, \xC3\xA1rv\xC3\xADzt\xC5\xB1r\xC5\x91 t\xC3\xBCk\xC3\xB6rf\xC3\xBAr\xC3\xB3g\xC3\xA9p";
    MailDraft d = { .from = { "J\xC3\xA1" "ck", "jack@example.org" }, .to = "Ann <ann@x.org>, \"B, Bob\" <bob@y.org>", .bcc = "secret@x.org", .subject = subject, .body = body,
                    .in_reply_to = "<1@x>", .references = "<0@x> <1@x>", .files = files, .date = 1767100000 };
    size_t n, k;
    char *raw = mail_write(&d, 0, &n, why, sizeof why);
    int lines = raw != NULL, ascii = 1;
    for (char *l = raw; l && *l;) {
        char *e = strstr(l, "\r\n");
        if (!e || e - l > 78 || memchr(l, '\n', (size_t)(e - l))) lines = 0;
        for (char *p = l; e && p < e; p++) ascii &= (unsigned char)*p < 127;
        l = e ? e + 2 : NULL;
    }
    check(lines && ascii && !strstr(raw, "secret"), "a message written, its lines short");
    MailMsg *m = mail_parse(raw, n);
    MailPart p;
    check(!strcmp(mail_header(m, "Subject"), subject) && !strcmp(mail_header(m, "From"), "J\xC3\xA1" "ck <jack@example.org>") && !strcmp(mail_header(m, "To"), "Ann <ann@x.org>, \"B, Bob\" <bob@y.org>") &&
              mail_date(m) == d.date && !strcmp(mail_header(m, "References"), "<0@x> <1@x>"), "and read again: headers");
    check(mail_parts(m) == 2 && !strncmp(mail_header(m, "Content-Type"), "multipart/mixed", 15), "its parts");
    char *t = mail_part_text(m, 0);
    check(t && !strncmp(t, body, strlen(body)), "its text");
    free(t);
    t = mail_part_data(m, 1, &k);
    int ok = mail_part(m, 1, &p) == 0 && p.attachment && !strcmp(p.name, "\xC3\xA1 file.txt") && k == 1000;
    for (int i = 0; ok && i < 1000; i++) ok = (unsigned char)t[i] == (i & 255);
    check(ok, "its file");
    free(t);
    mail_free(m);
    free(raw);
    d.to = "nonsense";
    check(!mail_write(&d, 0, &n, why, sizeof why) && strstr(why, "nonsense"), "a wrong address is told");
    d.to = "a@b";
    static const char *const none[] = { "/nowhere/x", NULL };
    d.files = none;
    check(!mail_write(&d, 0, &n, why, sizeof why) && *why, "a file that is not there is told");
    d.files = NULL;
    d.subject = "x\r\nBcc: evil@x.org";
    raw = mail_write(&d, 0, &n, why, sizeof why);
    check(raw && !strstr(raw, "\nBcc:"), "a line end in the subject makes no header");
    free(raw);
    unlink(file);
}

static MailHead head(uint32_t uid, const char *subject)
{
    MailHead h = { .uid = uid, .size = 10, .flags = 0, .date = 5, .from = strdup("a\tb"), .to = strdup(""), .subject = strdup(subject), .id = strdup("<x>"), .refs = strdup("") };
    return h;
}

static void copy(const char *dir)
{
    char d[600];
    size_t n = 0;
    snprintf(d, sizeof d, "%s/store/of/mail", dir);
    MailStore *s = store_open(d);
    if (s) store_reset(s, 9);
    static const int order[] = { 5, 1, 9, 3 };
    for (int i = 0; s && i < 4; i++) {
        MailHead h = head((uint32_t)order[i], i == 1 ? "\xC3\xA1" : "");
        store_add(s, &h);
    }
    if (s) store_put(s, 3, "raw", 3);
    store_close(s);
    s = store_open(d);
    check(s && store_count(s) == 4 && store_validity(s) == 9 && store_head(s, 0)->uid == 1 && !strcmp(store_head(s, 0)->subject, "\xC3\xA1") && !strcmp(store_head(s, 3)->from, "a b") &&
              store_find(s, 5) == 2 && store_find(s, 4) == -1, "a folder's copy, kept");
    check(same(store_message(s, 3, &n), "raw") && n == 3 && !store_message(s, 5, NULL), "a message kept");
    store_remove(s, 3);
    check(store_count(s) == 3 && !store_message(s, 3, NULL), "and removed");
    store_reset(s, 10);
    check(store_count(s) == 0, "forgotten");
    store_close(s);
}

/* ---- With a server --------------------------------------------------------------------------- */

struct late { const MailServer *smtp; MailImap *c; int wake, sent; };
static void *later(void *data)
{
    struct late *l = data;
    MailAddress me = { "", "jack@example.org" };
    char why[300];
    const char *const to[] = { "jack@example.org", NULL };
    usleep(400000);
    if (l->wake) imap_wake(l->c);
    else l->sent = smtp_send(l->smtp, &me, to, "Subject: late\r\n\r\nx", 18, why, sizeof why);
    return NULL;
}

static void talking(const char *host, int port, int sport, int starttls, const char *dir)
{
    char why[400] = "", d[600];
    MailServer s = { "", port, starttls ? MAIL_STARTTLS : MAIL_TLS, "jack@example.org", "wrong" }, o;
    MailFolder *f = NULL;
    MailState st;
    size_t n = 0;
    int news;
    snprintf(s.host, sizeof s.host, "%s", host);
    check(!imap_open(&s, why, sizeof why) && strstr(why, "Wrong name"), "a wrong password is told");
    strcpy(s.password, "pass \"w\\ord");
    MailImap *c = imap_open(&s, why, sizeof why);
    check(c != NULL, "logged in");
    if (!c) {
        printf("emailtest: %s\n", why);
        return;
    }
    o = s;
    o.port = sport;
    int k = imap_folders(c, &f);
    check(k == 6 && f[0].role == MAIL_INBOX && f[1].role == MAIL_SENT && f[2].role == MAIL_TRASH && !strcmp(f[3].name, "A&B") && f[3].closed && !strcmp(f[4].name, "A&B/C") &&
              !strcmp(f[5].name, "\xC3\x89l\xC3\xB6"), "folders");
    check(imap_select(c, "Nowhere", &st) == -1 && *imap_error(c) && !imap_lost(c), "a folder that is not there");
    snprintf(d, sizeof d, "%s/inbox", dir);
    MailStore *m = store_open(d);
    check(imap_select(c, f[0].raw, &st) == 0 && st.messages == 7 && st.validity == 77 && st.next == 8, "the inbox");
    check(store_sync(m, c, &st, &news) == 0 && store_count(m) == 7 && news == 6, "its messages' heads");
    MailHead *h = store_head(m, 1);
    check(h && !strcmp(h->subject, "\xC3\x81rv\xC3\xADz 2") && !strcmp(h->from, "\xC3\x81" "d\xC3\xA1m <adam2@x.org>") && (h->flags & MAIL_SEEN) && !strcmp(h->refs, "<a@x> <b@x>") && h->date == 1798628400, "a head");
    char *raw = imap_message(c, 3, &n);
    check(raw && strstr(raw, "Line one 3\r\n.dot\r\n") && strlen(raw) == n, "a message");
    free(raw);
    uint32_t some[] = { 5, 3, 4 }, *hits = NULL;
    check(imap_mark(c, some, 3, MAIL_SEEN | MAIL_FLAGGED, 1) == 0 && imap_mark(c, some, 1, MAIL_FLAGGED, 0) == 0, "marked");
    check(imap_move(c, some, 2, f[5].raw) == 0 && imap_delete(c, some + 2, 1) == 0, "moved and deleted");
    imap_select(c, f[0].raw, &st);
    check(store_sync(m, c, &st, &news) == 0 && store_count(m) == 4 && news == 0 && store_find(m, 4) == -1, "the copy follows");
    k = imap_search(c, "LINE ONE 6", &hits);
    check(k == 1 && hits[0] == 6, "searched");
    free(hits);
    check(imap_select(c, f[5].raw, &st) == 0 && st.messages == 2, "they are there");
    check(imap_append(c, "Sent", MAIL_SEEN, "Subject: s\r\n\r\nx\r\n", 17) == 0 && imap_select(c, "Sent", &st) == 0 && st.messages == 1, "one put into a folder");
    check(imap_create(c, "\xC3\x9Aj & r\xC3\xA9gi \xF0\x9F\x90\x87") == 0, "a folder made");
    free(f);
    k = imap_folders(c, &f);
    int there = 0;
    for (int i = 0; i < k; i++) there |= !strcmp(f[i].name, "\xC3\x9Aj & r\xC3\xA9gi \xF0\x9F\x90\x87");
    check(there, "and seen");

    /* Sending: dots, long texts, people. */
    MailAddress me = { "Jack", "jack@example.org" };
    char *big = malloc(300000), *w = big;
    w += sprintf(w, "Subject: big\r\n\r\n");
    while (w - big < 299000) w += sprintf(w, "%s\r\n", (w - big) % 3 ? "..two dots" : ".");
    const char *const lists[] = { "Ann <ann@x.org>, b@x.org", "", "c@x.org", NULL };
    int r = smtp_send(&o, &me, lists, big, (size_t)(w - big), why, sizeof why);
    if (r) printf("emailtest: %s\n", why);
    imap_select(c, "INBOX", &st);
    raw = imap_message(c, st.next - 1, &n);
    check(r == 0 && raw && !strncmp(raw, "X-To: ann@x.org,b@x.org,c@x.org\r\n", 33) && n == (size_t)(w - big) + 33 && !memcmp(raw + 33, big, (size_t)(w - big)), "sent, not a byte changed");
    free(raw);
    free(big);
    const char *const bad[] = { "nobody@x.org", NULL };
    check(smtp_send(&o, &me, bad, "x", 1, why, sizeof why) == -1 && strstr(why, "nobody@x.org") && strstr(why, "No such user"), "nobody is told");
    MailServer plain = o;
    plain.security = MAIL_PLAIN;
    strcpy(plain.host, "example.org");
    check(smtp_send(&plain, &me, lists, "x", 1, why, sizeof why) == -1 && strstr(why, "encryption") && !imap_open(&plain, why, sizeof why), "never without encryption");

    /* Waiting. */
    pthread_t t;
    struct late l = { &o, c, 0, -1 };
    pthread_create(&t, NULL, later, &l);
    r = imap_wait(c, 5000);
    pthread_join(t, NULL);
    check(r == 1 && l.sent == 0, "a new message ends the waiting");
    l.wake = 1;
    pthread_create(&t, NULL, later, &l);
    r = imap_wait(c, 20000);
    pthread_join(t, NULL);
    check(r == 0 && imap_wait(c, 100) == 0, "so does another thread, and the time");
    check(imap_select(c, "INBOX", &st) == 0 && store_sync(m, c, &st, &news) == 0 && news == 2, "two new ones");
    free(f);
    store_close(m);
    imap_close(c);
}

int main(int argc, char **argv)
{
    char dir[] = "/tmp/emailtest-XXXXXX";
    const char *at = argc > 4 ? argv[4] : mkdtemp(dir);
    if (!at) {
        perror("emailtest");
        return 1;
    }
    mkdir(at, 0700);
    words();
    more_words();
    addresses();
    reading();
    writing(at);
    copy(at);
    if (argc > 4) talking(argc > 5 ? argv[5] : "localhost", atoi(argv[1]), atoi(argv[2]), !strcmp(argv[3], "starttls"), at);
    printf("emailtest: %s\n", failed ? "FAILED" : "all passed");
    return failed != 0;
}
