/*
 * rtc - driver for the CMOS real-time clock (MC146818 and compatibles).
 *
 * The clock lives in the CMOS chip, kept running by the mainboard's
 * battery. It is reached through two ports: write a register number to
 * 0x70, then read the register from 0x71. The kernel grants us exactly
 * those two ports.
 *
 * Two things make reading it a little careful:
 *  - The chip updates its registers once a second. While it does (status
 *    register A, bit 7), they may be half old, half new. We wait until no
 *    update is running, read everything, and read again until two reads
 *    agree: then no update came in between.
 *  - The numbers may be BCD (0x59 means 59) or binary, and the hour may be
 *    12-hour with bit 7 for PM. Status register B says which.
 *
 * The chip counts whole seconds only. So at the start we wait for its
 * second to change (at most a second), and that edge gives the epoch, the
 * moment the machine started (rat/rtc.h), to a millisecond or so. From then
 * on the time is the epoch plus the kernel's clock: the chip is not read
 * again. Setting the clock (root) moves the epoch and writes the chip,
 * with updates held off (status B's SET bit) while the registers change.
 * The chip keeps UTC.
 */

#include "rat.h"
#include "io.h"
#include <rat/rtc.h>

#define CMOS_ADDRESS 0x70
#define CMOS_DATA    0x71

#define REG_SECONDS  0x00
#define REG_MINUTES  0x02
#define REG_HOURS    0x04
#define REG_WEEKDAY  0x06
#define REG_DAY      0x07
#define REG_MONTH    0x08
#define REG_YEAR     0x09
#define REG_STATUS_A 0x0A
#define REG_STATUS_B 0x0B

#define STATUS_A_UPDATING 0x80
#define STATUS_B_24_HOUR  0x02
#define STATUS_B_BINARY   0x04
#define STATUS_B_SET      0x80          /* updates held off while we write */

#define NS 1000000000LL

static uint8_t cmos_read(uint8_t reg)
{
    outb(CMOS_ADDRESS, reg);    /* bit 7 stays 0: NMIs stay enabled */
    return inb(CMOS_DATA);
}

struct raw {
    uint8_t second, minute, hour, weekday, day, month, year;
};

static void read_raw(struct raw *r)
{
    while (cmos_read(REG_STATUS_A) & STATUS_A_UPDATING)
        ;
    r->second = cmos_read(REG_SECONDS);
    r->minute = cmos_read(REG_MINUTES);
    r->hour = cmos_read(REG_HOURS);
    r->weekday = cmos_read(REG_WEEKDAY);
    r->day = cmos_read(REG_DAY);
    r->month = cmos_read(REG_MONTH);
    r->year = cmos_read(REG_YEAR);
}

static void cmos_write(uint8_t reg, uint8_t v)
{
    outb(CMOS_ADDRESS, reg);
    outb(CMOS_DATA, v);
}

static uint8_t from_bcd(uint8_t v)
{
    return (uint8_t)((v >> 4) * 10 + (v & 0x0F));
}

static uint8_t to_bcd(uint8_t v)
{
    return (uint8_t)((v / 10) << 4 | v % 10);
}

/* ---- dates and seconds since 1970 (H. Hinnant's algorithms) ---- */

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static int64_t unix_of(const struct rtc_time *t)
{
    return days_from_civil(t->year, t->month, t->day) * 86400 + t->hour * 3600 +
           t->minute * 60 + t->second;
}

static void civil_of(int64_t s, struct rtc_time *t)
{
    int64_t days = s >= 0 ? s / 86400 : -((-s + 86399) / 86400);
    int64_t rem = s - days * 86400;
    t->weekday = (uint8_t)(((days % 7) + 11) % 7);         /* 1970-01-01: Thursday */
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    t->day = (uint8_t)(doy - (153 * mp + 2) / 5 + 1);
    t->month = (uint8_t)(mp < 10 ? mp + 3 : mp - 9);
    t->year = (uint16_t)(yoe + era * 400 + (t->month <= 2));
    t->hour = (uint8_t)(rem / 3600);
    t->minute = (uint8_t)(rem / 60 % 60);
    t->second = (uint8_t)(rem % 60);
}

static void read_time(struct rtc_time *t)
{
    struct raw a, b;
    read_raw(&b);
    do {
        a = b;
        read_raw(&b);
    } while (memcmp(&a, &b, sizeof(a)) != 0);

    uint8_t status_b = cmos_read(REG_STATUS_B);
    int pm = b.hour & 0x80;
    b.hour &= 0x7F;
    if (!(status_b & STATUS_B_BINARY)) {
        b.second = from_bcd(b.second);
        b.minute = from_bcd(b.minute);
        b.hour = from_bcd(b.hour);
        b.day = from_bcd(b.day);
        b.month = from_bcd(b.month);
        b.year = from_bcd(b.year);
    }
    if (!(status_b & STATUS_B_24_HOUR)) {
        if (b.hour == 12)
            b.hour = 0;             /* 12 AM is 0:xx, 12 PM is 12:xx */
        if (pm)
            b.hour += 12;
    }

    /* The chip keeps only two digits of the year. (Some have a century
       register, but where it is depends on the machine.) */
    t->year = (uint16_t)(2000 + b.year);
    t->month = b.month;
    t->day = b.day;
    t->hour = b.hour;
    t->minute = b.minute;
    t->second = b.second;
    t->weekday = b.weekday;
}

/* The chip to `t` (UTC, 2000-2099), in its own format. */
static void write_time(const struct rtc_time *t)
{
    uint8_t status_b = cmos_read(REG_STATUS_B);
    int binary = status_b & STATUS_B_BINARY, h24 = status_b & STATUS_B_24_HOUR;
    uint8_t hour = t->hour, pm = 0;
    if (!h24) {
        pm = hour >= 12 ? 0x80 : 0;
        hour = hour % 12 ? hour % 12 : 12;
    }
    uint8_t v[7] = { t->second, t->minute, hour, (uint8_t)(t->weekday + 1), t->day, t->month,
                     (uint8_t)(t->year - 2000) };
    if (!binary)
        for (int i = 0; i < 7; i++)
            v[i] = to_bcd(v[i]);
    v[2] |= pm;
    cmos_write(REG_STATUS_B, status_b | STATUS_B_SET);
    cmos_write(REG_SECONDS, v[0]);
    cmos_write(REG_MINUTES, v[1]);
    cmos_write(REG_HOURS, v[2]);
    cmos_write(REG_WEEKDAY, v[3]);
    cmos_write(REG_DAY, v[4]);
    cmos_write(REG_MONTH, v[5]);
    cmos_write(REG_YEAR, v[6]);
    cmos_write(REG_STATUS_B, status_b & ~STATUS_B_SET);
}

/* ---- the epoch ---- */

static int64_t epoch_ns;        /* the time now = epoch_ns + sys_clock() */

/* Wait (at most 1.2 s) for the chip's second to change: that edge is the
   whole second, to within the polling's millisecond. */
static void calibrate(void)
{
    struct rtc_time t;
    read_time(&t);
    epoch_ns = unix_of(&t) * NS - (int64_t)sys_clock();     /* to the second, for now */
    uint8_t first = cmos_read(REG_SECONDS);
    uint64_t until = sys_clock() + 1200000000ull;
    while ((uint64_t)sys_clock() < until) {
        while (cmos_read(REG_STATUS_A) & STATUS_A_UPDATING)
            ;
        if (cmos_read(REG_SECONDS) != first) {
            uint64_t edge = sys_clock();
            read_time(&t);
            epoch_ns = unix_of(&t) * NS - (int64_t)edge;
            return;
        }
        sys_sleep(1);
    }
}

static int64_t now_ns(void)
{
    return epoch_ns + (int64_t)sys_clock();
}

/* Set the clock to wall_ns: at once in the epoch, in the chip at the next
   whole second. */
static int64_t set_clock(int64_t wall_ns)
{
    if (wall_ns < 946684800LL * NS || wall_ns >= 4102444800LL * NS)    /* 2000 .. 2099 */
        return RAT_EINVAL;
    epoch_ns = wall_ns - (int64_t)sys_clock();
    int64_t frac = now_ns() % NS;
    if (frac)
        sys_sleep((uint64_t)((NS - frac) / 1000000));
    struct rtc_time t;
    civil_of((now_ns() + NS / 2) / NS, &t);     /* rounded: the sleep is to the millisecond */
    write_time(&t);
    return 0;
}

int main(void)
{
    if (sys_register("rtc") < 0) {
        print("cannot register as 'rtc'\n");
        return 1;
    }
    calibrate();
    struct rtc_time t;
    civil_of(now_ns() / NS, &t);
    rat_printf("RTC driver ready: %u-%02u-%02u %02u:%02u:%02u UTC\n", t.year, t.month, t.day,
               t.hour, t.minute, t.second);

    for (;;) {
        union {
            uint8_t op;
            struct rtc_set set;
        } req;
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(&req, sizeof req, &len, 0, &uid, &gid);
        if (client < 0)
            continue;
        if (len >= 1 && req.op == RTC_EPOCH) {
            sys_reply((uint64_t)client, &epoch_ns, sizeof epoch_ns);
        } else if (len >= 1 && req.op == RTC_SET) {
            int64_t r;
            if (len < sizeof req.set)
                r = RAT_EINVAL;
            else if (uid != RAT_ROOT_UID)
                r = RAT_EPERM;
            else {
                r = set_clock(req.set.wall_ns);
                if (r == 0) {
                    civil_of(now_ns() / NS, &t);
                    rat_printf("rtc: set to %u-%02u-%02u %02u:%02u:%02u UTC\n", t.year, t.month,
                               t.day, t.hour, t.minute, t.second);
                }
            }
            sys_reply((uint64_t)client, &r, sizeof r);
        } else {
            civil_of(now_ns() / NS, &t);
            sys_reply((uint64_t)client, &t, sizeof(t));
        }
    }
}
