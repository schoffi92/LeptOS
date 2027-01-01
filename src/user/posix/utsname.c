/*
 * uname(): which system this is. The system's name is fixed; the release
 * comes from /etc/os-release, so the version is written in one place only,
 * and the computer's name from /etc/hostname (lib/hostname.h). Programs
 * show it (NetSurf puts sysname and machine in its User-Agent).
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>
#include "hostname.h"

/* The value of KEY=value (quotes taken off) in /etc/os-release, or "". */
static void os_release(const char *key, char *out, size_t cap)
{
    out[0] = 0;
    FILE *f = fopen("/etc/os-release", "r");
    if (!f) return;
    char line[160];
    size_t klen = strlen(key);
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, key, klen) || line[klen] != '=') continue;
        char *v = line + klen + 1;
        v[strcspn(v, "\r\n")] = 0;
        size_t n = strlen(v);
        if (n >= 2 && v[0] == '"' && v[n - 1] == '"') {
            v[n - 1] = 0;
            v++;
        }
        snprintf(out, cap, "%s", v);
        break;
    }
    fclose(f);
}

static void host_name(char *out, size_t cap)
{
    char text[HOSTNAME_FILE], name[HOSTNAME_LEN + 1];
    FILE *f = fopen(HOSTNAME_PATH, "r");
    size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f) fclose(f);
    text[n] = 0;
    hostname_parse(text, name);
    snprintf(out, cap, "%s", name);
}

int uname(struct utsname *u)
{
    if (!u) {
        errno = EFAULT;
        return -1;
    }
    snprintf(u->sysname, sizeof u->sysname, "LeptOS");
    host_name(u->nodename, sizeof u->nodename);
    os_release("VERSION_ID", u->release, sizeof u->release);
    os_release("VERSION", u->version, sizeof u->version);
    snprintf(u->machine, sizeof u->machine, "x86_64");
    return 0;
}
