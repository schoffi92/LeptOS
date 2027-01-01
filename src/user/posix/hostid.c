/*
 * gethostid: this machine's 32-bit identifier (POSIX, XSI), from
 * /etc/machine-id (machineid.h, docs/install.md): its first 8 hex digits.
 * glibc reads /etc/hostid instead, or makes one up from the host's IP
 * address; LeptOS has the one file, written once per installation, so the
 * number stays the same across boots and network changes. There is no
 * sethostid: the ID belongs to the installation.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

long gethostid(void)
{
    char hex[9] = "";
    FILE *f = fopen("/etc/machine-id", "r");
    if (!f)
        return 0;
    size_t n = fread(hex, 1, 8, f);
    fclose(f);
    if (n != 8)
        return 0;
    char *end;
    unsigned long id = strtoul(hex, &end, 16);
    if (*end)
        return 0;
    return (long)(int32_t)id;       /* 32 bits, as everywhere: negative above 0x7fffffff */
}
