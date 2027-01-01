/*
 * machineid.h - the machine's ID, /etc/machine-id (docs/install.md): 128
 * random bits written once, as 32 lowercase hex digits and a newline, the
 * form Linux uses (systemd's machine-id(5)). The bits are those of a
 * version-4 UUID (random), so the ID reads as a UUID with dashes added
 * (libgame's lgame_machine_id).
 *
 * init writes it at the first boot that finds none (the live system: at
 * every boot, its root being in memory); the installer gives the disk it
 * installs a fresh one, never the live system's. Header-only: init and the
 * installer are built without libc.
 */
#ifndef MACHINEID_H
#define MACHINEID_H

#include <stdint.h>
#include "rat.h"

#define MACHINE_ID_PATH "/etc/machine-id"
#define MACHINE_ID_LEN  33                  /* 32 hex digits and '\n' */

/* A new ID into out (MACHINE_ID_LEN bytes and a 0). 0, or -1 if the kernel
   gave no random bytes. */
static inline int machine_id_make(char out[MACHINE_ID_LEN + 1])
{
    static const char hex[] = "0123456789abcdef";
    uint8_t b[16];
    if (sys_getrandom(b, sizeof b) != (int64_t)sizeof b)
        return -1;
    b[6] = (uint8_t)((b[6] & 0x0F) | 0x40);         /* version 4: random */
    b[8] = (uint8_t)((b[8] & 0x3F) | 0x80);         /* variant: RFC 4122 */
    for (int i = 0; i < 16; i++) {
        out[2 * i] = hex[b[i] >> 4];
        out[2 * i + 1] = hex[b[i] & 15];
    }
    out[32] = '\n';
    out[33] = '\0';
    return 0;
}

#endif
