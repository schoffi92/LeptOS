/* wallclock.c - see wallclock.h. */
#include "wallclock.h"
#include "rat.h"
#include <rat/rtc.h>

#define NS      1000000000LL
#define RECHECK (2 * NS)

int64_t wall_seconds(void)
{
    static int64_t epoch, checked;
    static int known, asked;
    int64_t now = sys_clock();
    if (!asked || now - checked > RECHECK) {
        int64_t rtc = sys_lookup("rtc"), e;
        char op = RTC_EPOCH;
        if (rtc >= 0 && sys_call((uint64_t)rtc, &op, 1, &e, sizeof e) == (int64_t)sizeof e) {
            epoch = e;
            known = 1;
        }
        asked = 1;
        now = checked = sys_clock();        /* the driver may have kept us waiting */
    }
    int64_t s = known ? (epoch + now) / NS : 0;
    return s > 0 ? s : 0;
}
