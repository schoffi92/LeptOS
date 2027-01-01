/*
 * app.h - Mail (docs/mail.md): what its files share.
 *
 *   mail.c      the window: folders, the list of messages, menus
 *   view.c      a message shown: HTML and plain text set by liboffice
 *   compose.c   writing: new messages, replies, drafts, sending
 *   accounts.c  the accounts: their file, their dialog
 *   worker.c    the threads which talk to the servers
 *
 * The window never waits for the net: an account's worker keeps its
 * folders' copies on the disk like the server's, the window reads them
 * from there and is told by an answer when one changed.
 */
#ifndef MAIL_APP_H
#define MAIL_APP_H

#include <stdint.h>
#include <stddef.h>

#include "libintl.h"
#include "mail.h"
#include "mgf.h"

#define _(s) gettext(s)
#define N_(s) (s)                       /* marked; translated where shown */

/* ---- Accounts (accounts.c) ---------------------------------------------------- */

struct account {
    int id;                             /* its directory's name; never used again */
    char name[128], address[256];
    MailServer in, out;
    int copy;                           /* put sent messages into Sent (some servers do it themselves) */
    char signature[1000];
    MailFolder *folders;                /* as last seen */
    int nfolders;
    struct worker *worker;              /* NULL: none runs */
    char trouble[300];                  /* why it is not connected; "" */
    struct account *next;
};
extern struct account *accounts;
extern char data_dir[400], config_dir[400];     /* ~/.local/share/mail, ~/.config/mail */

void accounts_load(void);
int  accounts_save(void);
struct account *account_by_id(int id);
void account_dir(int id, char *out, size_t n);
/* A folder's copy: its directory. */
void folder_dir(const struct account *a, const char *raw, char *out, size_t n);
const MailFolder *folder_of_role(const struct account *a, int role);    /* NULL: none */
void folders_save(const struct account *a);
/* The account a is going: nothing may show or use it any more (mail.c). */
void account_gone(struct account *a);
/* The dialog for one (NULL: a new one). The account, or NULL: cancelled. */
struct account *account_dialog(MgfWidget *owner, struct account *a);
void accounts_dialog(MgfWidget *owner);         /* the list of them */

/* ---- Threads (worker.c) ---------------------------------------------------------- */

enum { J_SYNC, J_GET, J_MARK, J_MOVE, J_DELETE, J_SEARCH, J_CREATE };
struct job {
    int what;
    char folder[256], to[256];          /* the server's names; J_CREATE: to, in UTF-8 */
    uint32_t *uids;
    int n, flags, on;                   /* J_SYNC: on: the user asked for it */
    uint32_t validity;                  /* the numbering the uids are of; 0: not known */
    uint64_t file;                      /* a change is kept on the disk until it is done; 0: not */
    int old;                            /* read from there */
    char *text;
    int serial;                         /* given back in the answer */
    int tries;
    struct job *next;
};
enum { A_STATE, A_FOLDERS, A_SYNCED, A_MESSAGE, A_FOUND, A_FAILED, A_POSTED, A_PICTURES };
struct answer {
    int what, account, serial, job;
    int bad;                            /* why says it */
    char why[300];
    char folder[256];
    MailFolder *folders;                /* A_FOLDERS */
    uint32_t *uids;                     /* A_FOUND */
    int n;                              /* folders, uids */
    char *raw;                          /* A_MESSAGE */
    size_t size;
    int news, unseen;                   /* A_SYNCED */
    char from[200], subject[300];       /* of the newest one */
    struct answer *next;
};
struct worker *worker_start(const struct account *a);
void worker_do(struct worker *w, struct job *j);        /* takes it */
void worker_stop(struct worker *w);     /* it ends by itself; what it did not do is done by the next one */
/* The changes in this folder that the server has not made yet. */
void worker_waiting(struct worker *w, const char *folder, void (*fn)(void *data, const struct job *j), void *data);
int  worker_busy(struct worker *w);     /* it is connected and has such changes to make */
struct job *job_new(int what, const char *folder, const uint32_t *uids, int n);
struct answer *answer_next(void);       /* NULL: none. answer_free */
void answer_free(struct answer *a);
void answer_put(struct answer *a);      /* from any thread; takes it */

/* Sending, and keeping: on a thread of its own. */
struct post {
    int account, serial;
    MailServer in, out;
    int send;                           /* 0: a draft, only kept */
    MailAddress from;
    char *lists[4];
    char *raw, *keep;                   /* what is sent; what is kept (with Bcc) */
    size_t n, nkeep;
    char folder[256];                   /* to keep it in; "": nowhere */
    int flags;
    char old_folder[256];               /* the draft it replaces */
    uint32_t old_uid, old_validity;     /* 0: none */
};
int  post_start(struct post *p);        /* takes it; A_POSTED follows. -1: no thread */

/* ---- A message shown (view.c) ------------------------------------------------------- */

MgfWidget *view_new(MgfWidget *parent);
void view_message(MailMsg *m);          /* takes it; NULL: nothing */
void view_say(const char *text);        /* instead of a message */
MailMsg *view_current(void);
int  view_remote(void);                 /* pictures on the net it has, not shown */
void view_fetch_pictures(void);         /* get them; A_PICTURES follows */
void view_pictures_came(void);
void view_set_plain(int on);
void view_zoom(int by);                 /* 1, -1; 0: as it was */
void view_copy(void);
void view_select_all(void);
void view_find(const char *text);
void view_page_down(void);
int  view_at_end(void);
extern void (*view_link)(const char *address);          /* one was clicked */
extern void (*view_hover)(const char *address);         /* the pointer is on one; NULL: on none */
extern void (*view_menu)(int x, int y, const char *link);
extern MgfWidget *view_area, *view_page;

/* ---- Writing (compose.c) ------------------------------------------------------------- */

enum { C_NEW, C_REPLY, C_REPLY_ALL, C_FORWARD, C_DRAFT };
/* m: the message answered (stays the caller's); folder, uid: where it is. */
void compose(int how, const struct account *a, const MailMsg *m, const char *folder, uint32_t uid, uint32_t validity);
void compose_accounts(void);            /* they changed: the senders to choose from anew */
void compose_mailto(const char *address);
void compose_posted(const struct answer *a);
int  compose_unsaved(void);             /* how many windows have something not sent */
int  compose_waiting(void);             /* how many are being sent */
MgfWidget *compose_field(int which);    /* of the window made last: to, cc, subject, text, the addresses offered, files */
char *without_bcc_test(const char *s, size_t *n);
char *quoted(const char *text);         /* each line with "> " */

/* ---- The contacts (people.c) --------------------------------------------------------- */

#define MAIL_LINE 420
/* Offers addresses under these fields while they are typed in; call it when
   the window has everything else. The list it shows. */
MgfWidget *people_offer(MgfWidget *window, MgfWidget *const *edits, int n);
int  people_find(const char *typed, char (*out)[MAIL_LINE], int most);  /* how many */
int  people_add(const char *from);      /* 1: added, 0: was there, -1 */

/* ---- The window (mail.c) ---------------------------------------------------------------- */

extern MgfWidget *win;
extern int testing;                     /* --test: no windows are shown, nobody is asked */
extern struct account *current;         /* the account in use; NULL */
void say(const char *format, ...) __attribute__((format(printf, 1, 2)));        /* in the status bar */
void complain(MgfWidget *w, const char *format, ...) __attribute__((format(printf, 2, 3)));
int  sure(MgfWidget *w, const char *question);
void accounts_changed(void);            /* workers and folders anew */
void mark_messages(const struct account *a, const char *folder, uint32_t validity, const uint32_t *uids, int n, int flags, int on);
const char *base(const char *path);
/* A part of a message into a file of its own in the program's temporary
   directory: its path. -1. */
int  part_to_file(const MailMsg *m, int part, char *out, size_t n);
void safe_name(const char *name, char *out, size_t n);
void date_text(int64_t date, int brief, char *out, size_t n);

#endif
