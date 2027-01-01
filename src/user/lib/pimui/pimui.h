/*
 * pimui.h - what Calendar and Contacts share: the user's stores, their
 * accounts' dialogs, synchronising on a thread. Compiled into each (its
 * texts are translated in the program's own catalog).
 */
#ifndef PIMUI_H
#define PIMUI_H

#include "libintl.h"
#include "mgf.h"
#include "pim.h"

#define _(s) gettext(s)
#define N_(s) (s)                       /* marked; translated where shown */

struct book { PimStore *s; char *dir; };
extern struct book *books;
extern int nbooks;

void books_load(int kind);              /* all of the user's; with none, a first one is made */
int  books_reload(void);                /* 1: another program changed one: nodes are others now */
void books_free(void);
struct book *book_of(const char *dir);  /* NULL */
struct book *book_to_write(void);       /* the first that can be written; NULL */
/* The dialog for one's name and colour; it may be deleted there. b NULL: a
   new one, only here. 1: something changed (books_load was done). */
int  book_dialog(MgfWidget *owner, struct book *b);

void accounts_dialog(MgfWidget *owner); /* books_load is done after it */
int  sync_start(void);                  /* everything, on a thread; 0: there is nothing to ask, or it runs */
enum { SYNC_IDLE, SYNC_RUNS, SYNC_DONE, SYNC_BAD };
int  sync_look(char *why, size_t n);    /* DONE and BAD are told once */

/* Days as the language writes them, or 2026-12-30: 0, -1. */
int  parse_day(const char *s, int64_t *day);
void short_day(int64_t day, char *out, size_t n);

int  sure(MgfWidget *w, const char *question);
extern int testing;                     /* nobody is asked */
uint32_t color_of(const char *s);       /* "#3F6FB0" */
#endif
