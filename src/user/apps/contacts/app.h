/*
 * app.h - Contacts (docs/pim.md): what its files share.
 *
 *   contacts.c  the window: the list, one's details, files
 *   edit.c      a contact's dialog, and the card it makes
 *   share.c     address books, accounts, synchronising (lib/pimui)
 */
#ifndef CONTACTS_APP_H
#define CONTACTS_APP_H

#include "pimui.h"

struct person {
    char *uid, *name, *sort, *org, *email, *phone;
    struct book *b;
};

/* The card's name; "" none. free(). */
char *card_name(const PimNode *card);
void  card_details(const PimNode *card, char *out, size_t n);

/* What the dialog has. */
enum { ROWS = 6 };
struct entry { PimProp *was; int type; char value[300]; };      /* was: its line in the card; NULL: a new one */
struct fields {
    char first[150], last[150], org[200], role[150], web[300], birthday[60];
    struct entry email[ROWS], phone[ROWS];
    int nemail, nphone;                                         /* rows shown */
    PimProp *addr;
    char street[300], city[150], zip[60], region[150], country[150];
    const char *notes;
};
void fields_from(PimNode *card, struct fields *f);
void fields_to(PimNode *card, const struct fields *f);
/* 1: saved. uid NULL: a new one. */
int  contact_dialog(MgfWidget *owner, struct book *b, const char *uid, const char *email, char saved[100]);
PimNode *contact_copy(struct book *b, const char *uid);         /* NULL */

#endif
