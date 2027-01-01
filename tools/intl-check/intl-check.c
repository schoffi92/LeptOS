/*
 * intl-check - drives lib/intl.c on the build machine (make intl-check).
 *
 *   intl-check <localedir> <domain>
 *
 * Reads queries from stdin, one per line, fields split by tabs, and prints
 * one answer line for each (\\ and \n in a query stand for a backslash
 * and a newline; a newline in an answer is printed as \n):
 *
 *   L <code>                       use this language from now on
 *   g <msgid>                      gettext
 *   n <msgid> <plural> <count>     ngettext
 *   p <context> <msgid>            pgettext
 *   q <context> <msgid> <plural> <count>   npgettext
 *
 * and, of lib/intlfmt.c only (not with -DGLIBC_REF):
 *
 *   N <value>                      intl_number
 *   X <value> <decimals>           intl_fixed
 *   Z <bytes>                      intl_size
 *   T <format> "<Y> <m> <d> <H> <M> <S>"   intl_strftime (one field)
 *   U <seconds since 1970> <format>      intl_time_from_unix, then intl_strftime
 *   W                              intl_first_weekday
 *
 * intl-check.py asks the same of Python's gettext module, another reader
 * of the same .mo files, and of this driver built with -DGLIBC_REF: then it
 * answers with the build machine's C library (glibc's gettext, GNU's own),
 * and the answers are compared.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef GLIBC_REF
#include <libintl.h>
#include <locale.h>

extern int _nl_msg_cat_cntr;            /* glibc: raise it when LANGUAGE changes */
static char lang_code[64];

/* glibc's LANGUAGE: "hu_HU" (it tries hu_HU, then hu by itself). */
static void intl_set_language(const char *code)
{
    size_t n = strcspn(code, ".:@");
    snprintf(lang_code, sizeof lang_code, "%.*s", (int)n, code);
    setenv("LANGUAGE", lang_code, 1);
    ++_nl_msg_cat_cntr;
}

static const char *intl_language(void)
{
    return lang_code;
}

/* As GNU's gettext.h does it: the key back means no translation. */
static const char *intl_pgettext(const char *domain, const char *key, const char *msgid)
{
    const char *t = dcgettext(domain, key, LC_MESSAGES);
    return t == key ? msgid : t;
}

static const char *intl_npgettext(const char *domain, const char *key, const char *msgid,
                                  const char *msgid_plural, unsigned long n)
{
    const char *t = dcngettext(domain, key, msgid_plural, n, LC_MESSAGES);
    return t == key || t == msgid_plural ? (n == 1 ? msgid : msgid_plural) : t;
}
#else
#include "libintl.h"
#endif

static void put(const char *s)
{
    for (; *s; s++)
        if (*s == '\n')
            fputs("\\n", stdout);
        else
            putchar(*s);
    putchar('\n');
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: intl-check <localedir> <domain>\n");
        return 2;
    }
#ifdef GLIBC_REF
    /* glibc translates nothing in the "C" locale, whatever LANGUAGE says;
       newer ones (Ubuntu 24.04's) nothing in C.UTF-8 either. */
    if (!setlocale(LC_ALL, "en_US.UTF-8") && !setlocale(LC_ALL, "C.UTF-8")) {
        fprintf(stderr, "intl-check: no en_US.UTF-8 locale\n");
        return 2;
    }
#endif
    bindtextdomain(argv[2], argv[1]);
    textdomain(argv[2]);

    char line[4096], key[4096];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\n")] = '\0';
        /* \\ and \n in a field stand for a backslash and a newline. */
        char *w = line;
        for (char *r = line; *r; r++)
            if (r[0] == '\\' && (r[1] == '\\' || r[1] == 'n'))
                *w++ = *++r == 'n' ? '\n' : '\\';
            else
                *w++ = *r;
        *w = '\0';
        char *f[5] = { 0 };
        int nf = 0;
        for (char *p = line; nf < 5; nf++) {
            f[nf] = p;
            p = strchr(p, '\t');
            if (!p) {
                nf++;
                break;
            }
            *p++ = '\0';
        }
        switch (line[0]) {
        case 'L':
            intl_set_language(f[1]);
            put(intl_language());
            break;
        case 'g':
            put(gettext(f[1]));
            break;
        case 'n':
            put(ngettext(f[1], f[2], strtoul(f[3], NULL, 10)));
            break;
        case 'p':
            snprintf(key, sizeof key, "%s\004%s", f[1], f[2]);
            put(intl_pgettext(NULL, key, f[2]));
            break;
        case 'q':
            snprintf(key, sizeof key, "%s\004%s", f[1], f[2]);
            put(intl_npgettext(NULL, key, f[2], f[3], strtoul(f[4], NULL, 10)));
            break;
#ifndef GLIBC_REF
        case 'N':
            put(intl_number(key, sizeof key, strtoll(f[1], NULL, 10)));
            break;
        case 'X':
            put(intl_fixed(key, sizeof key, strtoll(f[1], NULL, 10), atoi(f[2])));
            break;
        case 'Z':
            put(intl_size(key, sizeof key, strtoull(f[1], NULL, 10)));
            break;
        case 'T': {
            struct intl_time t;
            char *p = f[2];             /* "2026 12 15 15 4 5" in one field */
            t.year = (int)strtol(p, &p, 10);
            t.month = (int)strtol(p, &p, 10);
            t.day = (int)strtol(p, &p, 10);
            t.hour = (int)strtol(p, &p, 10);
            t.minute = (int)strtol(p, &p, 10);
            t.second = (int)strtol(p, &p, 10);
            put(intl_strftime(key, sizeof key, f[1], &t));
            break;
        }
        case 'U': {
            struct intl_time t;
            intl_time_from_unix(strtoull(f[1], NULL, 10), &t);
            put(intl_strftime(key, sizeof key, f[2], &t));
            break;
        }
        case 'W': {
            char w[2] = { (char)('0' + intl_first_weekday()), 0 };
            put(w);
            break;
        }
#endif
        default:
            fprintf(stderr, "intl-check: bad query: %s\n", line);
            return 2;
        }
    }
    return 0;
}
