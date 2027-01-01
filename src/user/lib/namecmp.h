/*
 * namecmp.h - names in the order people expect: "Óra" among the o's,
 * "rat" beside "Rat", "file2" before "file10".
 *
 * The desktop's icons, Files, the file dialog and MGF's lists and trees
 * (mgf_compare_natural) all sort with it. Header only, for native and POSIX
 * programs.
 *
 *   - Letters compare case aside and without their accents (Latin letters:
 *     U+00C0 to U+017F, and accents that follow as characters of their own).
 *   - A run of digits in both names at the same place compares by its
 *     value, however long it is.
 *   - A name that runs out first comes first.
 *   - Names that are the same by these rules ("Rat" and "rat", "a07" and
 *     "a7", "ora" and "Óra") compare by their bytes, so the order is always
 *     the same, and 0 means the same name.
 */
#ifndef NAMECMP_H
#define NAMECMP_H

#include <stdint.h>
#include "utf8.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The next letter, for comparing: small, without its accent. 0: the end. */
static inline uint32_t name_letter(const char **s)
{
    /* The plain letters of U+00C0..U+017F ('*': none, it stays as it is). */
    static const char plain[] =
        "aaaaaaaceeeeiiiidnooooo*ouuuuyts" "aaaaaaaceeeeiiiidnooooo*ouuuuyty"
        "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllllllll"
        "nnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    uint32_t c;
    do
        c = utf8_decode(s);
    while (c >= 0x300 && c <= 0x36F);           /* an accent of its own */
    if (c >= 'A' && c <= 'Z')
        return c + ('a' - 'A');
    if (c >= 0xC0 && c < 0xC0 + sizeof plain - 1 && plain[c - 0xC0] != '*')
        return (uint32_t)plain[c - 0xC0];
    return c;
}

static inline int name_digit(char c) { return c >= '0' && c <= '9'; }

/* < 0: a comes first, > 0: b does, 0: the same name. */
static inline int name_compare(const char *a, const char *b)
{
    const char *x = a, *y = b;
    for (;;) {
        if (name_digit(*x) && name_digit(*y)) {
            /* Two numbers: compared by value, without converting them. */
            while (*x == '0') x++;                  /* leading zeros do not count */
            while (*y == '0') y++;
            const char *xs = x, *ys = y;            /* where the digits start */
            while (name_digit(*x)) x++;
            while (name_digit(*y)) y++;
            if (x - xs != y - ys) return x - xs < y - ys ? -1 : 1;  /* more digits: bigger */
            for (; xs < x; xs++, ys++)              /* as long: digit by digit */
                if (*xs != *ys) return *xs < *ys ? -1 : 1;
            continue;                               /* the same value: go on */
        }
        uint32_t cx = name_letter(&x), cy = name_letter(&y);
        if (cx != cy) return cx < cy ? -1 : 1;      /* (the end, 0, is the smallest) */
        if (!cx) break;
    }
    while (*a && *a == *b) a++, b++;                /* a tie: by the bytes */
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

#ifdef __cplusplus
}
#endif

#endif
