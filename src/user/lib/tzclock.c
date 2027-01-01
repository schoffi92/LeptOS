/* tzclock.c - the local time for clocks on the screen. See tz.h. */
#include "tz.h"
#include "rat.h"
#include "libintl.h"
#include "userdir.h"
#include <rat/rtc.h>

#define RECHECK_NS (30ull * 1000000000ull)

/* The locale file's LANG and HOURS: read the language or the hours again
   if either changed. (Only then: libintl keeps the catalogs it unloads.) */
static void follow(int first)
{
    static char lang[48], hours[8];
    char l[48] = "", h[8] = "";
    const char *appdata = rat_getenv("LOCALAPPDATA");
    user_locale_get(appdata, "LANG", l, sizeof l);
    user_locale_get(appdata, "HOURS", h, sizeof h);
    if (!first && strcmp(l, lang) != 0)
        intl_set_language(NULL);
    if (!first && strcmp(h, hours) != 0)
        intl_set_hours(0);
    memcpy(lang, l, sizeof lang);
    memcpy(hours, h, sizeof hours);
}

int tz_clock_now(struct intl_time *it, int follow_locale)
{
    static int64_t rtc = -1;
    static struct tz_rule zone;
    static int have_zone;
    static uint64_t checked;
    if (rtc < 0)
        rtc = sys_lookup("rtc");
    struct rtc_time t;
    if (rtc < 0 || sys_call((uint64_t)rtc, "t", 1, &t, sizeof t) != sizeof t ||
        t.month < 1 || t.month > 12)
        return -1;
    uint64_t now = (uint64_t)sys_clock();
    if (!have_zone || now - checked >= RECHECK_NS) {
        char name[TZ_NAME_MAX], rule[TZ_RULE_MAX];
        tz_system(name, sizeof name, rule, sizeof rule);
        if (tz_parse(rule, &zone) < 0)
            tz_parse("UTC0", &zone);
        if (follow_locale)
            follow(!have_zone);
        have_zone = 1;
        checked = now;
    }
    int64_t utc = tz_unix(t.year, t.month, t.day, t.hour, t.minute, t.second);
    intl_time_from_unix((unsigned long long)(utc + tz_offset(&zone, utc, 0)), it);
    return 0;
}
