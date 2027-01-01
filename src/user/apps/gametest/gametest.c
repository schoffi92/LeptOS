/*
 * gametest - libgame (lgame.h): a pretend game pack and a pretend home
 * under /tmp, then achievements, progress, stats, saves, translations and
 * the time played, checked through the library and in the files it keeps.
 *
 *   gametest        run at boot (launch.list); prints PASS/FAIL lines
 *
 * The pack is found through LEPT_APP and LEPT_APP_DIR, as applaunch sets
 * them; HOME points at a fresh folder, so nobody's real record is touched.
 * An unlock asks for a notification: at boot there is no session, so
 * gfx_notify only fails (quietly), which is checked too.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "rat.h"
#include "lgame.h"

#define PACK "/tmp/gametest-pack"
#define HOME "/tmp/gametest-home"
#define REC  HOME "/.local/share/games/gtest"

static int failures, checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) failures++;
    printf("gametest: %s %s\n", ok ? "PASS" : "FAIL", what);
}

static void put(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

#define ROOT_POST "/.config/games/post"

static int contains(const char *path, const char *needle)
{
    static char buf[4096];
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    return strstr(buf, needle) != NULL;
}

static void rm_rf(const char *dir)
{
    char cmd[128];
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    system(cmd);
}

int main(void)
{
    rm_rf(PACK);
    rm_rf(HOME);
    mkdir(PACK, 0755);
    mkdir(PACK "/share", 0755);
    mkdir(HOME, 0755);
    put(PACK "/manifest.json",
        "{ \"format\": 1, \"name\": \"gtest\", \"title\": \"Test Game\", \"title[hu]\": \"Tesztjáték\",\n"
        "  \"game\": true, \"achievements\": \"share/achievements.json\" }\n");
    put(PACK "/share/achievements.json",
        "{ \"achievements\": [\n"
        "  { \"id\": \"first\", \"title\": \"First steps\", \"title[hu]\": \"Első lépések\",\n"
        "    \"description\": \"Start a game\", \"icon\": \"share/first.png\" },\n"
        "  { \"id\": \"ten_laps\", \"title\": \"Ten laps\", \"description\": \"Drive ten laps\", \"goal\": 10 },\n"
        "  { \"id\": \"secret\", \"title\": \"Secret\", \"description\": \"Hidden\", \"hidden\": true },\n"
        "  { \"id\": \"bad id!\", \"title\": \"Refused\" }\n"
        "] }\n");
    setenv("HOME", HOME, 1);
    setenv("LEPT_APP", "gtest", 1);
    setenv("LEPT_APP_DIR", PACK, 1);
    setenv("LANG", "hu_HU.UTF-8", 1);

    /* Before init: quiet failures. */
    check(lgame_unlock("first") == -1 && lgame_stat_add("x", 1) == 1 && !*lgame_save_dir(),
          "calls before lgame_init do nothing");
    check(lgame_open("no-such-game") == NULL && lgame_open("../etc") == NULL,
          "lgame_open refuses a game that is not there, and a bad name");

    check(lgame_init(NULL) == 0, "lgame_init(NULL) finds the game through LEPT_APP");
    check(!strcmp(lgame_name(), "gtest"), "lgame_name");
    LGame *g = lgame_current();
    check(lgame_count(g) == 3, "three achievements (a bad id left out)");
    check(!strcmp(lgame_title(g), "Tesztjáték"), "the title in the user's language");
    LGameAchievement a;
    check(lgame_get(g, 0, &a) == 0 && !strcmp(a.title, "Első lépések") &&
          !strcmp(a.description, "Start a game") && !strcmp(a.icon, PACK "/share/first.png"),
          "an achievement: translated title, English description, full icon path");
    check(lgame_get(g, 2, &a) == 0 && a.hidden && lgame_get(g, 3, &a) == -1,
          "hidden; past the end");

    check(lgame_unlocked("first") == 0 && lgame_unlock("first") == 1, "unlock: newly");
    check(lgame_unlock("first") == 0 && lgame_unlocked("first") == 1, "unlock again: already");
    check(lgame_unlock("nope") == -1, "unlock an unknown id");
    check(contains(REC "/achievements", "first "), "the record file has it");

    check(lgame_progress("ten_laps", 4) == 0 && lgame_get(g, 1, &a) == 0 && a.progress == 4 &&
          !a.unlocked, "progress short of the goal");
    check(lgame_progress("ten_laps", 2) == 0 && lgame_get(g, 1, &a) == 0 && a.progress == 4,
          "less progress than before is not kept");
    check(lgame_progress("ten_laps", 10) == 1 && lgame_unlocked("ten_laps") == 1,
          "the goal unlocks it");
    check(lgame_unlocked_count(g) == 2, "two unlocked");

    check(lgame_stat_add("laps", 3) == 3 && lgame_stat_add("laps", 2) == 5, "stat_add");
    check(lgame_stat_max("best", 100) == 1 && lgame_stat_max("best", 50) == 0 &&
          lgame_stat("best") == 100, "stat_max keeps the larger");
    check(lgame_stat_min("lap_ms", 61000) == 1 && lgame_stat_min("lap_ms", 70000) == 0 &&
          lgame_stat_min("lap_ms", 59000) == 1 && lgame_stat("lap_ms") == 59000,
          "stat_min keeps the smaller, the first one counts");
    /* Another copy of the game plays meanwhile: nothing of its is lost. */
    put(REC "/stats", "laps 7\nbest 200\nlap_ms 50000\nother 3\n");
    check(lgame_stat_add("laps", 1) == 8 && lgame_stat_max("best", 150) == 0 &&
          lgame_stat_min("lap_ms", 55000) == 0 && contains(REC "/stats", "other 3") &&
          contains(REC "/stats", "best 200"), "stats: another copy's changes stay");
    put(REC "/stats", "laps 5\nbest 100\nlap_ms 61000\n");
    lgame_stat_set("other", 0);
    check(lgame_stat("laps") == 5 && lgame_stat("best") == 100, "... and count here at the next change");
    check(lgame_stat_set("bad name", 1) == -1 && lgame_stat("never") == 0,
          "a bad stat name; a stat never set is 0");

    const char *save = lgame_save_path("slot1.sav");
    put(save, "saved");
    check(!strcmp(save, REC "/save/slot1.sav") && contains(REC "/save/slot1.sav", "saved"),
          "save_path: a file in the save folder");

    /* What another program (the Games app) sees, read afresh. */
    LGame *h = lgame_open("gtest");
    check(h && lgame_unlocked_count(h) == 2 && lgame_get(h, 1, &a) == 0 && a.unlocked > 0 &&
          a.progress == 10, "lgame_open reads the record back");
    lgame_close(h);

    put(REC "/sessions", "1000 1100\n2000 2050\nnonsense\n3000 2999\n");
    check(lgame_time_played(g) == 150 && lgame_times_played(g) == 2 && lgame_last_played(g) == 2050,
          "time played from sessions (bad lines skipped)");
    char line[64];
    snprintf(line, sizeof line, "1234 %ld\n", (long)sys_getpid());
    put(REC "/running", line);
    long long since = 0;
    check(lgame_running(g, &since) == 1 && since == 1234, "running: a live process");
    put(REC "/running", "1234 999999\n");
    check(lgame_running(g, &since) == 0, "running: a process that is gone");

    /* Post-processing chains: the default, a game's own, back to the default. */
    char chain[256];
    check(lgame_post("gtest", chain, sizeof chain) == 0 && !chain[0] &&
          lgame_post(NULL, chain, sizeof chain) == 0 && !chain[0], "post: none set, none given");
    check(lgame_set_post(NULL, "fxaa,vignette:0.4") == 0 &&
          contains(HOME "/.config/games/post", "fxaa,vignette:0.4\n") &&
          lgame_post("gtest", chain, sizeof chain) == 0 && !strcmp(chain, "fxaa,vignette:0.4"),
          "post: the default, for a game without its own");
    check(lgame_set_post("gtest", "bloom") == 0 && lgame_post("gtest", chain, sizeof chain) == 1 &&
          !strcmp(chain, "bloom") && lgame_post(NULL, chain, sizeof chain) == 0 &&
          !strcmp(chain, "fxaa,vignette:0.4"), "post: a game's own; the default unchanged");
    check(lgame_set_post("gtest", "") == 0 && lgame_post("gtest", chain, sizeof chain) == 1 && !chain[0],
          "post: a game's own, empty: no effects (not the default)");
    check(lgame_set_post("gtest", NULL) == 0 && lgame_post("gtest", chain, sizeof chain) == 0 &&
          !strcmp(chain, "fxaa,vignette:0.4") && lgame_set_post("gtest", NULL) == 0,
          "post: back to the default (twice is fine)");
    check(lgame_set_post("../etc", "x") == -1 && lgame_set_post(NULL, "a\nb") == -1,
          "post: a bad game name, a chain of two lines");

    /* applaunch hands a game its chain as LEPTOS_GL_POST. It takes the home
       from /etc/passwd (root's: "/"), not HOME, so this sets root's own
       default, putting back whatever was there. gears is a game. */
    char *kept = NULL;
    FILE *old = fopen(ROOT_POST, "r");
    if (old) {
        kept = calloc(1, 1024);
        if (kept)
            fread(kept, 1, 1023, old);
        fclose(old);
    }
    mkdir("/.config", 0755);
    mkdir("/.config/games", 0755);
    put(ROOT_POST, "vignette:0.5,dither:8\n");
    /* gears -check-post exits 3 unless the chain is the one in force; a
       program's output goes to the console, not a pipe, so the exit code
       (applaunch -w passes it on) is what tells. */
    int st = system("applaunch -w gears -check-post vignette:0.5,dither:8");
    check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "post: applaunch gives a game the chain as LEPTOS_GL_POST");
    st = system("applaunch -w gears -check-post nothing");
    check(WIFEXITED(st) && WEXITSTATUS(st) == 3, "post: ... and gears -check-post tells a wrong one");
    setenv("LEPTOS_GL_POST", "fxaa", 1);
    st = system("applaunch -w gears -check-post fxaa");
    unsetenv("LEPTOS_GL_POST");
    check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "post: a LEPTOS_GL_POST already set wins");
    if (kept) {
        put(ROOT_POST, kept);
        free(kept);
    } else {
        remove(ROOT_POST);
    }

    /* The machine's ID: /etc/machine-id as a UUID (init made the file). */
    const char *uuid = lgame_machine_id();
    char hexid[40] = "";
    FILE *mf = fopen("/etc/machine-id", "r");
    if (mf) {
        if (!fgets(hexid, sizeof hexid, mf))
            hexid[0] = '\0';
        fclose(mf);
    }
    int shape = strlen(uuid) == 36;
    for (int i = 0, k = 0; shape && i < 36; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23)
            shape = uuid[i] == '-';
        else
            shape = uuid[i] == hexid[k++];      /* the file's digits, in order */
    }
    check(shape && uuid[14] == '4' && strchr("89ab", uuid[19]),
          "machine ID: /etc/machine-id as a version-4 UUID, 8-4-4-4-12");
    check(lgame_machine_id() == uuid && !strcmp(lgame_machine_id(), uuid), "machine ID: the same each time");

    check(lgame_reset("first") == 0 && lgame_unlocked("first") == 0 && lgame_unlocked("ten_laps") == 1,
          "reset one");
    check(lgame_reset(NULL) == 0 && lgame_unlocked_count(g) == 0, "reset all");

    rm_rf(PACK);
    rm_rf(HOME);
    if (failures)
        printf("gametest: %d of %d checks FAILED\n", failures, checks);
    else
        printf("gametest: all passed (%d checks)\n", checks);
    return failures ? 1 : 0;
}
