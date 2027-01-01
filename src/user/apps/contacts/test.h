/* test.h - contacts --test: cards read, changed and found, in a home of its
   own; no server is asked (pimtest does that). A part of contacts.c. */

static int failures;
static void check(int ok, const char *what)
{
    printf("contacts: %s %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

static int test(void)
{
    static const char vcf[] =
        "BEGIN:VCARD\r\nVERSION:3.0\r\nUID:1\r\nN:Lee;Ann;Maria;Dr.;\r\nFN:Dr. Ann Lee\r\nORG:Lept\\, Inc.;Lab\r\nitem1.EMAIL;TYPE=INTERNET,WORK,pref:ann@example.org\r\nitem1.X-ABLABEL:main\r\nEMAIL;TYPE=HOME:ann@home.example\r\n"
        "TEL;TYPE=CELL:+36 30 123 4567\r\nADR;TYPE=HOME:;;Main st. 1;Budapest;;1011;Hungary\r\nBDAY:19850412\r\nX-SKYPE:annlee\r\nEND:VCARD\r\n"
        "BEGIN:VCARD\r\nVERSION:2.1\r\nN;CHARSET=UTF-8;ENCODING=QUOTED-PRINTABLE:M=C3=BCller;Zo=C3=AB\r\nTEL;HOME:123\r\nEND:VCARD\r\n"
        "BEGIN:VCARD\r\nVERSION:3.0\r\nUID:3\r\nFN:Friends\r\nN:Friends\r\nX-ADDRESSBOOKSERVER-KIND:group\r\nEND:VCARD\r\n";
    static struct fields f;
    char dir[100], t[6000];
    testing = 1;
    snprintf(dir, sizeof dir, "/tmp/conapp-%d", (int)getpid());
    mkdir(dir, 0700);
    setenv("HOME", dir, 1);
    intl_set_language("en_US");
    win = mgf_window_offscreen(900, 560);
    books_load(PIM_CONTACTS);
    check(nbooks == 1, "a first address book is made");
    build();
    show_books();
    look_again(NULL);
    check(nshown == 0 && strstr(mgf_text(details), "nobody"), "nobody yet");

    PimNode *file = pim_parse(vcf, sizeof vcf - 1);
    check(pim_import(books[0].s, file) == 3, "a file read");
    pim_free(file);
    look_again(NULL);
    check(nshown == 2 && !strcmp(cell(list, 0, 0, NULL), "Dr. Ann Lee") && !strcmp(cell(list, 1, 0, NULL), "Zoë Müller"), "by last name, without groups");
    mgf_list_set_current(list, 0);
    show_one();
    check(strstr(mgf_text(details), "Main st. 1, 1011 Budapest, Hungary") && strstr(mgf_text(details), "04/12/1985") && strstr(mgf_text(details), "Lept, Inc., Lab"), "the details");
    mgf_set_text(search, "budapest lee");
    show_all(NULL);
    check(nshown == 1, "search in everything");
    mgf_set_text(search, "skype nobody");
    show_all(NULL);
    check(nshown == 0, "every word must be there");
    mgf_set_text(search, "");
    show_all("1");
    check(current() && !strcmp(current()->uid, "1"), "one chosen");

    /* Changed as the dialog does: the rest of the card stays. */
    PimNode *c = contact_copy(&books[0], "1");
    fields_from(c, &f);
    check(!strcmp(f.first, "Ann") && !strcmp(f.last, "Lee") && f.nemail == 2 && f.email[0].type == 1 && f.nphone == 1 && f.phone[0].type == 0 && !strcmp(f.zip, "1011"), "the dialog's fields");
    char *before = pim_write(c, NULL);
    fields_to(c, &f);
    char *after = pim_write(c, NULL);
    check(before && after && !strcmp(before, after), "nothing changed, nothing written");
    free(before);
    free(after);
    snprintf(f.last, sizeof f.last, "Smith");
    *f.email[0].value = 0;
    f.email[1].type = 1;
    f.nphone = 2;
    f.phone[1] = (struct entry){ .type = 2 };
    snprintf(f.phone[1].value, sizeof f.phone[1].value, "555;1");
    snprintf(f.birthday, sizeof f.birthday, "5/6/1986");
    snprintf(f.city, sizeof f.city, "Wien, West");
    f.notes = "a\nb";
    fields_to(c, &f);
    after = pim_write(c, NULL);
    check(after && strstr(after, "N:Smith;Ann;Maria;Dr.") && strstr(after, "FN:Ann Smith"), "a new last name; the middle one stays");
    check(after && !strstr(after, "ann@example.org") && !strstr(after, "X-ABLABEL") && strstr(after, "EMAIL;TYPE=WORK:ann@home.example"), "an address removed, with its label");
    check(after && strstr(after, "TEL;TYPE=WORK:555\\;1") && strstr(after, "TEL;TYPE=CELL:+36 30 123 4567"), "a number more");
    check(after && strstr(after, "BDAY:1986-05-06") && strstr(after, "ADR;TYPE=HOME:;;Main st. 1;Wien\\, West;;1011;Hungary") && strstr(after, "NOTE:a\\nb") && strstr(after, "X-SKYPE:annlee"), "the others; what we do not know stays");
    free(after);
    check(pim_store_put(books[0].s, "1", c) == 0, "saved");
    pim_free(c);
    look_again(NULL);
    check(nshown == 2 && !strcmp(cell(list, 1, 0, NULL), "Ann Smith") && current() && !strcmp(current()->uid, "1"), "in its new place, still chosen");
    intl_set_language("hu_HU");
    c = pim_new(NULL, "VCARD");
    memset(&f, 0, sizeof f);
    snprintf(f.first, sizeof f.first, "Anna");
    snprintf(f.last, sizeof f.last, "Kovács");
    fields_to(c, &f);
    check(!strcmp(pim_value(c, "FN"), "Kovács Anna") && !strcmp(pim_value(c, "N"), "Kovács;Anna"), "a Hungarian name");
    pim_free(c);
    intl_set_language("en_US");

    mgf_layout(win);
    mgf_repaint(win);
    int w, h, dark = 0;
    const uint32_t *p = mgf_window_pixels(win, &w, &h);
    for (int i = 0; i < w * h; i++) dark += (p[i] & 0xFFFFFF) < 0x404040;
    check(dark > 500, "drawn");
    do_delete();
    check(nshown == 1 && !strcmp(cell(list, 0, 0, NULL), "Zoë Müller"), "one deleted");
    all_free();
    nshown = 0;
    books_free();
    books_load(PIM_CONTACTS);
    look_again(NULL);
    check(nbooks == 1 && nshown == 1, "all of it is on the disk");
    snprintf(t, sizeof t, "rm -rf %s", dir);
    if (system(t) != 0) printf("contacts: %s stays\n", dir);
    if (failures) printf("contacts: %d FAILED\n", failures);
    else printf("contacts: all passed\n");
    return failures != 0;
}
