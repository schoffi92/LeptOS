/*
 * Doom's achievements (libgame: docs/games.md).
 *
 * The engine is doomgeneric, unmodified: nothing in it knows about
 * achievements. This file watches its state from outside, once a frame
 * (achieve_tick, from DG_DrawFrame), through the globals doomstat.h
 * declares: the game state, the map, the player's kills and secrets, the
 * level's totals. What changed since the last frame is what happened:
 *
 *   GS_LEVEL -> GS_INTERMISSION   a level finished (wminfo has its tally)
 *   GS_LEVEL -> GS_FINALE         the episode's last level finished
 *   killcount grew                monsters killed (the stat "kills")
 *   playerstate became PST_DEAD   the player died
 *
 * Only real play counts: not a demo (the title screen plays them), not a
 * network game, and not a level where a cheat was used: god mode or no
 * clipping on, or "id" typed during the level (every cheat code starts
 * with it; achieve_key sees the keys).
 *
 * The achievements themselves (titles in four languages, badges) are in
 * the pack's share/doom/achievements.json.
 */

#include <string.h>
#include "doomdef.h"
#include "doomstat.h"
#include "d_player.h"
#include "lgame.h"
#include "achieve.h"

static int ready;                       /* libgame found the game */
static gamestate_t last_state = GS_DEMOSCREEN;
static int last_map, last_episode;
static int last_kills, last_time;
static int last_dead;
static int cheated;                     /* this level: no achievements */
static unsigned char typed[2];          /* the last two letters typed */

void achieve_init(void)
{
    ready = lgame_init(NULL) == 0;      /* LEPT_APP from applaunch */
}

/* A key went down. Cheat codes all start with "id". */
void achieve_key(unsigned char key)
{
    typed[0] = typed[1];
    typed[1] = key;
    if (gamestate == GS_LEVEL && !menuactive && typed[0] == 'i' && typed[1] == 'd')
        cheated = 1;
}

static int counts(void)
{
    return ready && !demoplayback && !netgame && !cheated;
}

/* The level just finished, by the exit (intermission) or the episode's
   last level (finale, which has no intermission: no par time). */
static void finished(const player_t *p, int to_finale)
{
    lgame_stat_add("levels", 1);
    if (!counts())
        return;
    int episode_one = gamemode != commercial && last_episode == 1;   /* not Doom II */
    if (episode_one && last_map == 1)
        lgame_unlock("hangar");
    if (episode_one && to_finale)
        lgame_unlock("episode_one");
    if (totalkills > 0 && p->killcount >= totalkills)
        lgame_unlock("all_kills");
    if (totalsecret > 0 && p->secretcount >= totalsecret)
        lgame_unlock("all_secrets");
    if (gameskill >= sk_hard)
        lgame_unlock("ultra");
    if (!to_finale && wminfo.partime > 0
        && wminfo.plyr[consoleplayer].stime < wminfo.partime)
        lgame_unlock("under_par");
}

void achieve_tick(void)
{
    if (!ready)
        return;
    const player_t *p = &players[consoleplayer];

    if (gamestate == GS_LEVEL && (last_state != GS_LEVEL || gamemap != last_map
                                  || gameepisode != last_episode)) {
        /* A level began (or a saved game came in): count from here. */
        if (gamemap != last_map || gameepisode != last_episode)
            cheated = 0;
        last_kills = p->killcount;
        last_time = leveltime;
        last_dead = p->playerstate == PST_DEAD;
        if (counts() && gamemode != commercial && gamemap == 9)
            lgame_unlock("secret_level");
    }

    if (gamestate == GS_LEVEL) {
        if (p->cheats & (CF_GODMODE | CF_NOCLIP))
            cheated = 1;
        /* Time went back or jumped ahead: a saved game was loaded. Take
           its kills as the start, not as kills. */
        if (leveltime < last_time || leveltime > last_time + 2 * TICRATE)
            last_kills = p->killcount;
        last_time = leveltime;

        if (p->killcount > last_kills) {
            int kills = lgame_stat_add("kills", p->killcount - last_kills);
            if (counts()) {
                lgame_unlock("first_blood");
                lgame_progress("hundred_kills", kills);
            }
        }
        last_kills = p->killcount;

        int dead = p->playerstate == PST_DEAD;
        if (dead && !last_dead && !demoplayback) {
            lgame_stat_add("deaths", 1);
            if (counts())
                lgame_unlock("died");
        }
        last_dead = dead;

        if (counts() && p->weaponowned[wp_chainsaw])
            lgame_unlock("chainsaw");
    } else if (last_state == GS_LEVEL && !demoplayback && !netgame
               && (gamestate == GS_INTERMISSION || gamestate == GS_FINALE)) {
        finished(p, gamestate == GS_FINALE);
    }

    last_state = gamestate;
    last_map = gamemap;
    last_episode = gameepisode;
}
