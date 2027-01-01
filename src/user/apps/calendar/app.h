/*
 * app.h - Calendar (docs/pim.md): what its files share.
 *
 *   calendar.c  the window: what is shown, menus, files
 *   views.c     a month, a week, a day, drawn; the small month
 *   edit.c      an event's dialog, changing one of a series
 *   share.c     the calendars, accounts, synchronising (lib/pimui)
 */
#ifndef CALENDAR_APP_H
#define CALENDAR_APP_H

#include "pimui.h"

#define DAY 86400

/* Something that happens, in the time shown. */
struct happening {
    int64_t start, end;                 /* by the clock here */
    PimOccur o;                         /* o.event: not to be used later */
    struct book *b;
    char *uid, *title, *place;
    uint32_t color;
};
extern struct happening *haps;          /* by their start; whole days first */
extern int nhaps, chosen;               /* chosen: an index, -1 */

enum { V_MONTH, V_WEEK, V_DAY, V_AGENDA };
extern int view;
extern int64_t cursor;                  /* the day chosen (its 0:00 by the clock) */
extern MgfWidget *win;

int64_t today(void);
int64_t now_clock(void);
int64_t week_start(int64_t day);        /* as the language begins its weeks */
int64_t month_start(int64_t day);       /* the 1st */
void shown_range(int64_t *from, int64_t *to);
void go_to(int64_t day);
void look_again(void);                  /* what happens, anew; everything drawn */
void changed(void);                     /* we wrote something: look_again, and to the servers soon */
void say(const char *text);

/* views.c */
MgfWidget *month_new(MgfWidget *parent);
MgfWidget *days_new(MgfWidget *parent); /* a week or a day: its head and its hours */
MgfWidget *small_new(MgfWidget *parent, int64_t *day, void (*picked)(int64_t day));
void views_changed(void);
void days_show_hour(int hour);
void hour_text(int64_t clock, char *out, size_t n);
void day_text(int64_t clock, char *out, size_t n);
void fit(const char *s, int width, char *out, size_t n);

/* edit.c */
void event_new(int64_t start, int minutes);     /* minutes 0: the whole day */
void event_open(const struct happening *h);
void event_delete(const struct happening *h);
int  import_node(MgfWidget *owner, const PimNode *file, const char *name);     /* how many */
int  parse_clock(const char *s, int *minutes);
void rule_text(int which, int64_t day, char *out, size_t n);    /* RRULE for a choice of the dialog */
enum { SCOPE_ONE, SCOPE_LATER, SCOPE_ALL };
/* Change an event: what the dialog has, applied. b, uid: where it is; to: where it goes. */
struct wanted { const char *title, *place, *notes;     /* NULL: as it is */
                int64_t start, end; int all_day, alarm, rule, scope; int64_t until; struct book *to; };
int  event_apply(const struct happening *h, const struct wanted *w);    /* h NULL: a new one. 0, -1 */
int  event_remove(const struct happening *h, int scope);
extern MgfWidget *asking;               /* "Only this one?", while it is open */

#endif
