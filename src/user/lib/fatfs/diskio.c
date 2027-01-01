/*
 * diskio.c - FatFs's disk layer for LeptOS: one block device, and the
 * clock (fatfs_io.h).
 *
 * FatFs (third_party/fatfs) asks for sectors by number; the block device
 * has 512-byte blocks. A volume made on a device with 4096-byte sectors
 * (a 4Kn disk, or by a tool asked to) records that in its boot sector,
 * and FatFs then wants sectors of that size: disk_initialize reads the
 * boot sector to learn it, and the requests are scaled.
 *
 * FAT times are local times, to 2 seconds. The clock (the rtc driver)
 * runs in UTC; the system's zone (/etc/timezone, lib/tz.h) turns one into
 * the other, both ways.
 */

#include "rat.h"
#include "ff.h"
#include "diskio.h"
#include "fatfs_io.h"
#include "tz.h"
#include "wallclock.h"
#include <rat/block.h>

static int64_t dev = -1;
static uint64_t dev_blocks;
static uint32_t ss = 512;           /* the volume's sector size */
static uint32_t forced;
static int write_protected;         /* the device refused a write: RAT_EROFS */             /* fatfs_sector_size: this one, whatever is there */

int fatfs_dev_open(const char *device, int wait_ms)
{
    dev = -1;
    for (int t = 0; t <= wait_ms / 10 && dev < 0; t++) {
        dev = sys_lookup(device);
        if (dev < 0 && t < wait_ms / 10)
            sys_sleep(10);
    }
    if (dev < 0)
        return RAT_ENOENT;
    struct block_request rq = { .op = BLOCK_INFO };
    struct block_reply rp;
    int64_t n = sys_call((uint64_t)dev, &rq, sizeof rq, &rp, sizeof rp);
    if (n < (int64_t)sizeof rp)
        return n < 0 ? (int)n : RAT_EIO;
    if (rp.status < 0)
        return (int)rp.status;
    dev_blocks = rp.block_count;
    return 0;
}

int fatfs_dev_claim(int release)
{
    struct block_request rq = { .op = release ? BLOCK_RELEASE : BLOCK_CLAIM };
    struct block_reply rp;
    int64_t n = sys_call((uint64_t)dev, &rq, sizeof rq, &rp, sizeof rp);
    if (n < (int64_t)sizeof rp)
        return n < 0 ? (int)n : RAT_EIO;
    return rp.status == RAT_EINVAL ? 0 : (int)rp.status;   /* a driver without claims */
}

int64_t fatfs_dev_pid(void)
{
    return dev;
}

uint64_t fatfs_dev_blocks(void)
{
    return dev_blocks;
}

static int dev_read(uint64_t first, uint32_t count, void *buf)
{
    static uint8_t rep[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    struct block_request rq = { .op = BLOCK_READ, .count = count, .first = first };
    int64_t n = sys_call((uint64_t)dev, &rq, sizeof rq, rep, sizeof rep);
    struct block_reply *rp = (struct block_reply *)rep;
    if (n < (int64_t)(sizeof *rp + (uint64_t)count * BLOCK_SIZE) || rp->status < 0)
        return -1;
    memcpy(buf, rp + 1, (size_t)count * BLOCK_SIZE);
    return 0;
}

static int dev_write(uint64_t first, uint32_t count, const void *buf)
{
    static uint8_t req[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    struct block_request *rq = (struct block_request *)req;
    *rq = (struct block_request){ .op = BLOCK_WRITE, .count = count, .first = first };
    memcpy(rq + 1, buf, (size_t)count * BLOCK_SIZE);
    struct block_reply rp;
    int64_t n = sys_call((uint64_t)dev, req, sizeof *rq + (size_t)count * BLOCK_SIZE, &rp, sizeof rp);
    if (n < (int64_t)sizeof rp)
        return RAT_EIO;
    return rp.status < 0 ? (int)rp.status : 0;
}

/* The sector size a boot sector in `b` declares: FAT's BPB_BytsPerSec,
   exFAT's BytesPerSectorShift; 512 for anything else. */
static uint32_t declared_size(const uint8_t *b)
{
    if (b[510] != 0x55 || b[511] != 0xAA)
        return 512;
    if (!memcmp(b + 3, "EXFAT   ", 8))
        return b[108] >= 9 && b[108] <= 12 ? 1u << b[108] : 512;
    if (b[0] == 0xEB || b[0] == 0xE9) {
        uint32_t s = b[11] | (uint32_t)b[12] << 8;
        if (s == 512 || s == 1024 || s == 2048 || s == 4096)
            return s;
    }
    return 512;
}

DSTATUS disk_initialize(BYTE pdrv)
{
    static uint8_t b[BLOCK_SIZE];
    if (pdrv != 0 || dev < 0)
        return STA_NOINIT;
    ss = forced ? forced : dev_read(0, 1, b) == 0 ? declared_size(b) : 512;
    return 0;
}

void fatfs_sector_size(uint32_t size)
{
    forced = ss = size;
}

DSTATUS disk_status(BYTE pdrv)
{
    if (pdrv != 0 || dev < 0)
        return STA_NOINIT;
    return write_protected ? STA_PROTECT : 0;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv != 0)
        return RES_PARERR;
    uint64_t per = ss / BLOCK_SIZE, first = (uint64_t)sector * per, n = (uint64_t)count * per;
    if (first + n > dev_blocks)
        return RES_PARERR;
    while (n) {
        uint32_t k = n < BLOCK_MAX_PER_REQUEST ? (uint32_t)n : BLOCK_MAX_PER_REQUEST;
        if (dev_read(first, k, buff) < 0)
            return RES_ERROR;
        first += k;
        n -= k;
        buff += (size_t)k * BLOCK_SIZE;
    }
    return RES_OK;
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv != 0)
        return RES_PARERR;
    uint64_t per = ss / BLOCK_SIZE, first = (uint64_t)sector * per, n = (uint64_t)count * per;
    if (first + n > dev_blocks)
        return RES_PARERR;
    while (n) {
        uint32_t k = n < BLOCK_MAX_PER_REQUEST ? (uint32_t)n : BLOCK_MAX_PER_REQUEST;
        int r = dev_write(first, k, buff);
        if (r == RAT_EROFS) {
            write_protected = 1;            /* from now on: STA_PROTECT */
            return RES_WRPRT;
        }
        if (r < 0)
            return RES_ERROR;
        first += k;
        n -= k;
        buff += (size_t)k * BLOCK_SIZE;
    }
    return RES_OK;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    if (pdrv != 0)
        return RES_PARERR;
    switch (cmd) {
    case CTRL_SYNC:
        return RES_OK;                  /* every write is done when it returns */
    case GET_SECTOR_COUNT:
        *(LBA_t *)buff = (LBA_t)(dev_blocks / (ss / BLOCK_SIZE));
        return RES_OK;
    case GET_SECTOR_SIZE:
        *(WORD *)buff = (WORD)ss;
        return RES_OK;
    case GET_BLOCK_SIZE:
        *(DWORD *)buff = 1;             /* the erase block is not known */
        return RES_OK;
    }
    return RES_PARERR;
}

/* ---- time ---- */

static struct tz_rule zone;
static int zone_known;

static int32_t zone_offset(int64_t utc)
{
    if (!zone_known) {
        char name[TZ_NAME_MAX], rule[TZ_RULE_MAX];
        tz_system(name, sizeof name, rule, sizeof rule);
        if (tz_parse(rule, &zone) < 0)
            tz_parse("UTC0", &zone);
        zone_known = 1;
    }
    return tz_offset(&zone, utc, NULL);
}

int64_t fatfs_now(void)
{
    return wall_seconds();
}

/* Days since 1970 to a date (Howard Hinnant's civil_from_days). */
static void civil(int64_t z, int *y, int *m, int *d)
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + era * 400 + (*m <= 2));
}

uint32_t fatfs_time_pack(int64_t utc)
{
    int64_t t = utc + zone_offset(utc);
    int64_t days = t >= 0 ? t / 86400 : (t - 86399) / 86400;
    int64_t sec = t - days * 86400;
    int y, m, d;
    civil(days, &y, &m, &d);
    if (y < 1980)
        return 1u << 21 | 1u << 16;     /* 1980-01-01, FAT's first day */
    if (y > 2107)
        y = 2107;
    return (uint32_t)(y - 1980) << 25 | (uint32_t)m << 21 | (uint32_t)d << 16 |
           (uint32_t)(sec / 3600) << 11 | (uint32_t)(sec / 60 % 60) << 5 | (uint32_t)(sec % 60 / 2);
}

int64_t fatfs_time_unix(uint16_t date, uint16_t time)
{
    if (!date)
        return 0;
    int64_t local = tz_unix(1980 + (date >> 9), date >> 5 & 15, date & 31, time >> 11,
                            time >> 5 & 63, (time & 31) * 2);
    return local - zone_offset(local);      /* near enough at a change of summer time */
}

DWORD get_fattime(void)
{
    return fatfs_time_pack(fatfs_now());
}
