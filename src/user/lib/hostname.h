/*
 * hostname.h - /etc/hostname: this computer's name (docs/networking.md).
 *
 * One line with the name; lines starting with # are comments. A name is
 * what a network takes (RFC 1123, one label): 1 to 63 letters, digits and
 * hyphens, no hyphen at either end. No file, or no such name in it: the
 * computer is "leptos".
 *
 * The hostname command and the installer write it, as root. uname and
 * gethostname read it, the greeter ($HOSTNAME at login) and netd, which
 * tells the DHCP server. Text in, text out here, so native programs and
 * the C library share it; hostname_read (hostname.c) is for native ones.
 */
#ifndef HOSTNAME_H
#define HOSTNAME_H

#include <stddef.h>

#define HOSTNAME_PATH    "/etc/hostname"
#define HOSTNAME_DEFAULT "leptos"
#define HOSTNAME_LEN     63                 /* the longest name */
#define HOSTNAME_FILE    1024               /* no more of the file is read */

/* May s[0..n) be a name? */
static inline int hostname_ok_n(const char *s, size_t n)
{
    if (n < 1 || n > HOSTNAME_LEN || s[0] == '-' || s[n - 1] == '-')
        return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'))
            return 0;
    }
    return 1;
}

static inline int hostname_ok(const char *s)
{
    size_t n = 0;
    while (s[n] && n <= HOSTNAME_LEN)
        n++;
    return hostname_ok_n(s, n);
}

/* The name in the file's text (0-terminated), or the default. */
static inline void hostname_parse(const char *text, char out[HOSTNAME_LEN + 1])
{
    const char *name = HOSTNAME_DEFAULT;
    size_t len = sizeof HOSTNAME_DEFAULT - 1;
    for (const char *p = text; *p; ) {
        const char *s = p;
        while (*p && *p != '\n')
            p++;
        size_t n = (size_t)(p - s);
        if (*p)
            p++;
        while (n && (*s == ' ' || *s == '\t')) {
            s++;
            n--;
        }
        while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r'))
            n--;
        if (!n || *s == '#')
            continue;
        if (hostname_ok_n(s, n)) {
            name = s;
            len = n;
        }
        break;                              /* the first line that says something */
    }
    for (size_t i = 0; i < len; i++)
        out[i] = name[i];
    out[len] = '\0';
}

/* Native programs: the computer's name, from the file. */
void hostname_read(char out[HOSTNAME_LEN + 1]);

#endif
