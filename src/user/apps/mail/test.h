/* test.h - mail --test: folders made on the disk, read, answered and put
   away on a window never shown; no server is asked (emailtest does that). A
   part of mail.c. */

static int failures;
static void check(int ok, const char *what)
{
    printf("mail: %s %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

static void put_message(MailStore *s, uint32_t uid, const char *raw)
{
    MailMsg *m = mail_parse(raw, strlen(raw));
    char refs[400];
    MailPart p;
    MailHead h = { .uid = uid, .size = (uint32_t)strlen(raw), .date = mail_date(m) };
    snprintf(refs, sizeof refs, "%s %s", mail_header(m, "References"), mail_header(m, "In-Reply-To"));
    h.from = strdup(mail_header(m, "From"));
    h.to = strdup(mail_header(m, "To"));
    h.subject = strdup(mail_header(m, "Subject"));
    h.id = strdup(mail_header(m, "Message-ID"));
    h.refs = strdup(refs);
    for (int i = 0; mail_part(m, i, &p) == 0; i++) h.flags |= p.attachment ? MAIL_FILES : 0;
    mail_free(m);
    store_add(s, &h);
    store_put(s, uid, raw, strlen(raw));
}

static long ink(MgfWidget *of)          /* pixels not white in a widget */
{
    int w, h;
    long n = 0;
    MgfRect r = mgf_window_rect(of);
    mgf_repaint(win);
    const uint32_t *p = mgf_window_pixels(win, &w, &h);
    for (int y = r.y; y < r.y + r.h && y < h; y++)
        for (int x = r.x; x < r.x + r.w && x < w; x++) n += (p[y * w + x] & 0xFFFFFF) != 0xFFFFFF;
    return n;
}

static int test(void)
{
    static const char *const raws[] = {
        "From: Ann Lee <ann@example.org>\r\nTo: jack@example.org, Bob <bob@example.org>\r\nCc: carol@example.org\r\nSubject: Lunch\r\nMessage-ID: <1@x>\r\nDate: Mon, 7 Dec 2026 10:00:00 +0000\r\n\r\n"
        "Shall we have lunch? See http://example.org/menu.\r\n\r\nAnn\r\n",
        "From: News <news@shop.example>\r\nTo: jack@example.org\r\nSubject: Offers\r\nMessage-ID: <2@x>\r\nDate: Mon, 7 Dec 2026 11:00:00 +0000\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n"
        "--b\r\nContent-Type: text/html\r\n\r\n<h1>Offers</h1><p>Much <b>cheaper</b></p><img src=\"https://shop.example/p.png\" width=200><p><a href=\"https://shop.example/\">Shop</a></p>\r\n"
        "--b\r\nContent-Type: application/pdf; name=\"../list.pdf\"\r\nContent-Disposition: attachment\r\nContent-Transfer-Encoding: base64\r\n\r\nSGVsbG8=\r\n--b--\r\n",
        "From: Bob <bob@example.org>\r\nTo: Ann Lee <ann@example.org>\r\nSubject: Re: Lunch\r\nMessage-ID: <3@x>\r\nIn-Reply-To: <1@x>\r\nDate: Mon, 7 Dec 2026 12:00:00 +0000\r\n\r\nYes!\r\n",
    };
    char dir[512];
    testing = 1;
    snprintf(data_dir, sizeof data_dir, "/tmp/mailapp-%d", (int)getpid());
    mkdir(data_dir, 0700);
    snprintf(config_dir, sizeof config_dir, "%.300s/config", data_dir);
    setenv("HOME", data_dir, 1);        /* the contacts */

    /* The accounts' file. */
    struct account *a = calloc(1, sizeof *a), *back;
    if (!a)
        return 1;
    a->id = 7;
    strcpy(a->name, "Jack");
    strcpy(a->address, "jack@example.org");
    strcpy(a->signature, "Jack\nC:\\new = 1");
    a->in = (MailServer){ "imap.example.org", 993, MAIL_TLS, "jack", "p=w [1] #" };
    a->out = (MailServer){ "smtp.example.org", 587, MAIL_STARTTLS, "jack", "p=w [1] #" };
    accounts = a;
    check(accounts_save() == 0, "the accounts are saved");
    snprintf(dir, sizeof dir, "%s/accounts", config_dir);
    struct stat st;
    check(stat(dir, &st) == 0 && (st.st_mode & 077) == 0, "for their owner's eyes only");
    accounts = NULL;
    accounts_load();
    back = accounts;
    check(back && back->id == 7 && !strcmp(back->signature, a->signature) && !strcmp(back->in.password, a->in.password) && back->out.port == 587 && back->out.security == MAIL_STARTTLS && !back->copy, "and read again");
    free(a);
    if (!back)
        return 1;

    folder_dir(back, "INBOX", dir, sizeof dir);
    MailStore *s = store_open(dir);
    if (!s) {
        check(0, "a folder's copy");
        return 1;
    }
    for (int i = 0; i < 3; i++) put_message(s, (uint32_t)i + 1, raws[i]);
    store_close(s);

    win = mgf_window_offscreen(1000, 680);
    build();
    accounts_changed();
    mgf_layout(win);
    check(nrows == 3, "the folder is listed");
    /* The conversation about lunch is newer, its first message above. */
    check(nrows == 3 && head(0)->uid == 1 && head(1)->uid == 3 && head(2)->uid == 2 && rows[1].depth && !rows[2].depth, "conversations together, the newest first");
    check(!strcmp(cell(list, 0, 1, NULL), "Ann Lee") && strong(list, 0, NULL), "a name; unread: bold");
    check(mgf_tree_first_child(tree, NULL) != NULL, "the folders' tree");

    mgf_list_set_current(list, 0);
    read_now(NULL);
    check(view_current() && !strcmp(mail_header(view_current(), "Subject"), "Lunch") && !strcmp(mgf_text(h_subject), "Lunch"), "a message is shown");
    check(!strong(list, 0, NULL), "and read from then on");
    check(ink(view_area) > 300, "its text is drawn");
    MgfRect r = mgf_window_rect(view_page);
    *told = '\0';
    test_answer = 0;                    /* (do not open the browser) */
    for (int y = 4; y < 60 && !*told; y += 6)
        for (int x = 10; x < 500 && !*told; x += 12) {
            mgf_feed_mouse(win, 0, r.x + x, r.y + y, 0, 0);
            mgf_feed_mouse(win, 1, r.x + x, r.y + y, 1, 0);
            mgf_feed_mouse(win, 2, r.x + x, r.y + y, 0, 0);
        }
    check(strstr(told, "http://example.org/menu") && !strstr(told, "menu."), "a link in plain text asks before it opens");

    compose(C_REPLY_ALL, current, view_current(), folder, reading, 0);
    check(!strcmp(mgf_text(compose_field(0)), "Ann Lee <ann@example.org>, Bob <bob@example.org>") || strstr(mgf_text(compose_field(0)), "bob@example.org"), "reply to all: the writer and the others");
    check(!strstr(mgf_text(compose_field(0)), "jack@") && strstr(mgf_text(compose_field(1)), "carol@example.org"), "but not oneself; copies stay copies");
    check(!strcmp(mgf_text(compose_field(2)), "Re: Lunch"), "the subject");
    const char *t = mgf_text(compose_field(3));
    check(strstr(t, "\n-- \nJack\n") && strstr(t, "\n> Shall we have lunch?") && strstr(t, "\n>\n> Ann"), "the signature, and what was written, quoted");
    check(compose_unsaved() == 0, "nothing of one's own in it yet");
    mgf_set_text(compose_field(0), "");
    compose_mailto("mailto:x@example.org?subject=Hi%20there%0D%0ABcc:%20y@example.org&body=One%0ATwo&attach=/etc/passwd");
    check(!strcmp(mgf_text(compose_field(0)), "x@example.org") && !strcmp(mgf_text(compose_field(2)), "Hi there Bcc: y@example.org") && !strncmp(mgf_text(compose_field(3)), "One\nTwo", 7),
          "a mailto address; no headers or files of its own");

    /* Many people, a name with a comma, files; a name that would lead astray. */
    char *many = malloc(80000), *mw = many;
    mw += sprintf(mw, "From: =?utf-8?B?S292w6FjcywgQW5u?= <kovacs@example.org>\r\nTo: =?utf-8?Q?boss=40bank.org=2C?= <p0@example.org>");
    for (int i = 1; i < 300; i++) mw += sprintf(mw, ",\r\n Person %d <p%d@example.org>", i, i);
    mw += sprintf(mw, "\r\nSubject: All\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\n\r\nHello\r\n");
    for (int i = 0; i < 50; i++) mw += sprintf(mw, "--b\r\nContent-Type: text/csv; name=\"%d.csv\"\r\nContent-Disposition: attachment\r\n\r\n%d\r\n", i, i);
    mw += sprintf(mw, "--b--\r\n");
    MailMsg *mm = mail_parse(many, (size_t)(mw - many));
    compose(C_REPLY_ALL, current, mm, folder, 0, 0);
    int people = 0, wrong = 0;
    MailAddress who;
    for (const char *p = mgf_text(compose_field(0)); mail_address_next(&p, &who) == 0; people++) wrong += !strstr(who.address, "@example.org");
    check(people == 301 && !wrong && !strncmp(mgf_text(compose_field(0)), "\"Kov\xC3\xA1" "cs, Ann\" <kovacs@example.org>, ", 37), "reply to all: 301 people, a comma in a name");
    *told = '\0';
    compose(C_FORWARD, current, mm, folder, 0, 0);
    check(mgf_combo_count(compose_field(5)) == 50 && !*told, "forwarded with its 50 files");
    mail_free(mm);
    free(many);
    size_t sent = 0;
    char *bare = without_bcc_test("To: a@b\r\nBcc: x@y,\r\n z@y\r\nSubject: s\r\n\r\nBcc: text\r\n", &sent);
    check(bare && !strcmp(bare, "To: a@b\r\nSubject: s\r\n\r\nBcc: text\r\n") && sent == strlen(bare), "what is sent names no secret copies");
    free(bare);

    /* What the server does not know yet is written down. */
    char far[300] = "", d1[512], d2[512];
    for (int i = 0; i < 60; i++) strcat(far, "&AOE");
    folder_dir(back, far, d1, sizeof d1);
    strcat(far, "x");
    folder_dir(back, far, d2, sizeof d2);
    check(strcmp(d1, d2) && strlen(base(d1)) <= 123 && strlen(base(d2)) <= 123, "long folder names: short enough, each its own");

    /* A file opened stays, though a message was chosen before. */
    snprintf(dir, sizeof dir, "%s/one.eml", data_dir);
    write_file(dir, raws[2], strlen(raws[2]));
    mgf_list_set_current(list, 1);
    open_eml(dir);
    check(view_current() && !wait_timer && !strcmp(mail_header(view_current(), "Subject"), "Re: Lunch"), "a message from a file");
    mgf_list_set_current(list, 0);
    read_now(NULL);

    /* The contacts: Ann is put among them, then offered as she is typed. */
    MgfWidget *to = compose_field(0), *offer = compose_field(4);
    act(A_PERSON);
    check(people_add("Ann Lee <ann@example.org>") == 0 && people_add("\"Dr. Bob, B.\" <bob@example.org>") == 1, "the writer among the contacts, once");
    MgfWidget *cw = mgf_window_of(to);
    mgf_layout(cw);
    mgf_set_text(to, "");
    mgf_set_focus(to);
    mgf_feed_key(cw, 0x26, 0, 1, 0, "l");
    check(mgf_visible(offer) && mgf_list_count(offer) == 1 && !strcmp(mgf_list_cell(offer, 0, 0), "Ann Lee <ann@example.org>"), "an address offered");
    mgf_feed_key(cw, 0x1C, 0, 1, 0, "");
    check(!mgf_visible(offer) && !strcmp(mgf_text(to), "Ann Lee <ann@example.org>, "), "and taken with Enter");
    mgf_feed_key(cw, 0x17, 0, 1, 0, "e");
    check(mgf_visible(offer) && mgf_list_count(offer) == 2, "both of them at example.org");
    mgf_feed_key(cw, 0x50, 1, 1, 0, "");
    mgf_feed_key(cw, 0x1C, 0, 1, 0, "");
    check(!strcmp(mgf_text(to), "Ann Lee <ann@example.org>, \"Dr. Bob, B.\" <bob@example.org>, "), "the second, after the first");
    mgf_feed_key(cw, 0x17, 0, 1, 0, "q");
    check(!mgf_visible(offer), "nobody like that");

    mgf_list_set_current(list, 2);
    read_now(NULL);
    check(view_remote() == 1 && mgf_visible(picbar), "HTML: its picture on the net is not fetched");
    check(mgf_visible(filebar) && mgf_combo_count(files) == 1, "its file");
    char path[300], name[120];
    check(part_to_file(view_current(), file_part(0), path, sizeof path) == 0 && !strncmp(path, temp_dir, strlen(temp_dir)) && !strstr(path, "..") && stat(path, &st) == 0 && st.st_size == 5, "it is written where it should be");
    safe_name("../../etc/passwd", name, sizeof name);
    check(!strchr(name, '/') && *name != '.', "a name cannot lead elsewhere");
    act(A_PLAIN);
    check(view_remote() == 0 && ink(view_area) > 200, "as plain text");
    act(A_PLAIN);

    mgf_set_text(search, "lunch");
    on_search(NULL, NULL);
    check(nrows == 2, "searching");
    on_search_end(NULL, NULL);
    check(nrows == 3, "and its end");
    act(A_THREADS);
    check(head(0)->uid == 3 && head(1)->uid == 2 && head(2)->uid == 1, "without conversations: by date");

    /* The server's folders come; a message is moved away. */
    struct answer *an = calloc(1, sizeof *an);
    if (an) {
        an->what = A_FOLDERS;
        an->account = 7;
        an->n = 3;
        an->folders = calloc(3, sizeof *an->folders);
        an->folders[0] = (MailFolder){ "Work/A", "Work/A", '/', 0, 0 };
        an->folders[1] = (MailFolder){ "Bin", "Bin", '/', MAIL_TRASH, 0 };
        an->folders[2] = (MailFolder){ "INBOX", "INBOX", '/', MAIL_INBOX, 0 };
        answer_put(an);
        look(NULL);
    }
    check(back->nfolders == 3 && back->folders[0].role == MAIL_INBOX && folder_of_role(back, MAIL_TRASH), "the server's folders");
    mgf_list_set_current(list, 1);
    delete();
    check(nrows == 2 && head(0)->uid == 3 && head(1)->uid == 1, "a deleted message leaves the list at once");
    check(reading == 1, "and the next one is shown");

    store_close(store);
    store = NULL;
    pid_t pid;
    char *argv[] = { "rm", "-r", "-f", data_dir, NULL };
    posix_spawn(&pid, "/bin/rm", NULL, NULL, argv, environ);
    temp_clean();
    printf(failures ? "mail: %d FAILED\n" : "mail: all passed\n", failures);
    return failures != 0;
}
