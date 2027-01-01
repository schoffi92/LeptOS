/* wallclock.h - the time of day for the servers that store it (fs, ext2fs,
   fatfs). Programs on the POSIX layer have time(). */
#ifndef WALLCLOCK_H
#define WALLCLOCK_H

#include <stdint.h>

/* Seconds since 1970, UTC, or 0 when no clock has answered yet. The rtc
   driver is asked again when its answer is over two seconds old, so a
   clock set while the server runs (date -s, timesync) counts. */
int64_t wall_seconds(void);

#endif
