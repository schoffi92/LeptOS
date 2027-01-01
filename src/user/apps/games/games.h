/* The Games app's parts: the window (games.c), the couch view and the
   Super+G overlay (couch.c). */
#ifndef GAMES_H
#define GAMES_H

#include <stddef.h>
#include <stdint.h>
#include <libintl.h>

#define _(s)  gettext(s)

#define MAX_GAMES 64

struct game {
    char name[32];
    char title[96];
    uint8_t *icon;                      /* the icon at the size find_games was asked, or NULL */
};

extern struct game games[MAX_GAMES];
extern int ngames;

/* The installed games (regd's list, "game": true), by title; their icons
   size x size. */
void find_games(int icon_size);
/* An image file as size x size RGBA (grey: a locked badge), or NULL. */
uint8_t *small_icon(const char *path, int size, int grey);
/* "2 h 05 min", "not yet"... */
void duration(char *out, size_t size, long long seconds);
/* applaunch <name>: 0, or an errno. */
int play_game(const char *name);

/* The post-processing settings (postdlg.c): every game's (game NULL) or
   one game's own. 1 if changed and saved. */
struct MgfWidget;
int post_dialog(struct MgfWidget *owner, const char *game, const char *title);

int couch_main(void);                   /* games --couch */
int overlay_main(void);                 /* games --overlay (Super+G) */

#endif
