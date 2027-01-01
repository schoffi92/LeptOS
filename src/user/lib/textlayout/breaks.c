/*
 * breaks.c - where a line may be broken: Unicode's UAX #14.
 *
 * The classes of characters are given here by ranges, for the scripts the
 * library sets: Latin, Greek, Cyrillic and the like, punctuation, symbols,
 * and East Asian text (broken between any two characters, but not before
 * closing punctuation). Not here: Thai and its neighbours, which need a
 * dictionary, and the rules for Korean letters in parts.
 */
#include <stdlib.h>
#include <string.h>

#include "tl_internal.h"

enum cls { AL, BK, SP, ZW, WJ, GL, CM, ZWJ, OP, CL, CP, EX, IS, SY, QU, NS, BA, BB, HY, B2, NU, PR, PO, ID, IN, CB };

static const struct { uint32_t from, to; uint8_t cls; } ranges[] = {
    { 0x00, 0x08, CM }, { 0x09, 0x09, BA }, { 0x0A, 0x0D, BK }, { 0x0E, 0x1F, CM }, { ' ', ' ', SP }, { '!', '!', EX },
    { '"', '"', QU }, { '$', '$', PR }, { '%', '%', PO }, { '\'', '\'', QU }, { '(', '(', OP }, { ')', ')', CP },
    { '+', '+', PR }, { ',', ',', IS }, { '-', '-', HY }, { '.', '.', IS }, { '/', '/', SY }, { '0', '9', NU },
    { ':', ';', IS }, { '?', '?', EX }, { '[', '[', OP }, { '\\', '\\', PR }, { ']', ']', CP }, { '{', '{', OP },
    { '|', '|', BA }, { '}', '}', CL }, { 0x7F, 0x84, CM }, { 0x85, 0x85, BK }, { 0x86, 0x9F, CM }, { 0xA0, 0xA0, GL },
    { 0xA1, 0xA1, OP }, { 0xA2, 0xA2, PO }, { 0xA3, 0xA5, PR }, { 0xAB, 0xAB, QU }, { 0xAD, 0xAD, BA },
    { 0xB0, 0xB0, PO }, { 0xB1, 0xB1, PR }, { 0xB4, 0xB4, BB }, { 0xBB, 0xBB, QU }, { 0xBF, 0xBF, OP },
    { 0x2C8, 0x2C8, BB }, { 0x2CC, 0x2CC, BB }, { 0x300, 0x34E, CM }, { 0x34F, 0x34F, GL }, { 0x350, 0x35B, CM },
    { 0x35C, 0x362, GL }, { 0x363, 0x36F, CM }, { 0x37E, 0x37E, IS }, { 0x483, 0x489, CM }, { 0x589, 0x589, IS },
    { 0x58A, 0x58A, BA }, { 0x591, 0x5BD, CM }, { 0x5BE, 0x5BE, BA }, { 0x60C, 0x60D, IS }, { 0x61B, 0x61B, EX },
    { 0x61F, 0x61F, EX }, { 0x64B, 0x65F, CM }, { 0x660, 0x669, NU }, { 0x1680, 0x1680, BA },
    { 0x1AB0, 0x1AFF, CM }, { 0x1DC0, 0x1DFF, CM }, { 0x2000, 0x2006, BA }, { 0x2007, 0x2007, GL },
    { 0x2008, 0x200A, BA }, { 0x200B, 0x200B, ZW }, { 0x200C, 0x200C, CM }, { 0x200D, 0x200D, ZWJ },
    { 0x200E, 0x200F, CM }, { 0x2010, 0x2010, BA }, { 0x2011, 0x2011, GL }, { 0x2012, 0x2013, BA },
    { 0x2014, 0x2014, B2 }, { 0x2018, 0x2019, QU }, { 0x201A, 0x201A, OP }, { 0x201B, 0x201D, QU },
    { 0x201E, 0x201E, OP }, { 0x201F, 0x201F, QU }, { 0x2024, 0x2026, IN }, { 0x2027, 0x2027, BA },
    { 0x2028, 0x2029, BK }, { 0x202A, 0x202E, CM }, { 0x202F, 0x202F, GL }, { 0x2030, 0x2037, PO },
    { 0x2039, 0x203A, QU }, { 0x203C, 0x203D, NS }, { 0x2044, 0x2044, IS }, { 0x2045, 0x2045, OP },
    { 0x2046, 0x2046, CL }, { 0x2047, 0x2049, NS }, { 0x205F, 0x205F, BA }, { 0x2060, 0x2060, WJ },
    { 0x207D, 0x207D, OP }, { 0x207E, 0x207E, CL }, { 0x208D, 0x208D, OP }, { 0x208E, 0x208E, CL },
    { 0x20A0, 0x20CF, PR }, { 0x20D0, 0x20FF, CM }, { 0x2103, 0x2103, PO }, { 0x2109, 0x2109, PO },
    { 0x2116, 0x2116, PR }, { 0x2212, 0x2213, PR }, { 0x2329, 0x2329, OP }, { 0x232A, 0x232A, CL },
    { 0x2614, 0x2615, ID }, { 0x2768, 0x2768, OP }, { 0x2769, 0x2769, CL }, { 0x27E6, 0x27E6, OP },
    { 0x27E7, 0x27E7, CL }, { 0x27E8, 0x27E8, OP }, { 0x27E9, 0x27E9, CL }, { 0x2E80, 0x2FFF, ID },
    { 0x3000, 0x3000, BA }, { 0x3001, 0x3002, CL }, { 0x3003, 0x3004, ID }, { 0x3005, 0x3005, NS },
    { 0x3006, 0x3007, ID }, { 0x3008, 0x3008, OP }, { 0x3009, 0x3009, CL }, { 0x300A, 0x300A, OP },
    { 0x300B, 0x300B, CL }, { 0x300C, 0x300C, OP }, { 0x300D, 0x300D, CL }, { 0x300E, 0x300E, OP },
    { 0x300F, 0x300F, CL }, { 0x3010, 0x3010, OP }, { 0x3011, 0x3011, CL }, { 0x3012, 0x3013, ID },
    { 0x3014, 0x3014, OP }, { 0x3015, 0x3015, CL }, { 0x3016, 0x3016, OP }, { 0x3017, 0x3017, CL },
    { 0x3018, 0x3018, OP }, { 0x3019, 0x3019, CL }, { 0x301A, 0x301A, OP }, { 0x301B, 0x301B, CL },
    { 0x301C, 0x301C, NS }, { 0x301D, 0x301D, OP }, { 0x301E, 0x301F, CL }, { 0x3020, 0x3029, ID },
    { 0x302A, 0x302F, CM }, { 0x3030, 0x303A, ID }, { 0x303B, 0x303C, NS }, { 0x303D, 0x3098, ID },
    { 0x3099, 0x309A, CM }, { 0x309B, 0x309E, NS }, { 0x309F, 0x309F, ID }, { 0x30A0, 0x30A0, NS },
    { 0x30A1, 0x30FA, ID }, { 0x30FB, 0x30FE, NS }, { 0x30FF, 0xA4CF, ID }, { 0xAC00, 0xD7A3, ID },
    { 0xF900, 0xFAFF, ID }, { 0xFE00, 0xFE0F, CM }, { 0xFE20, 0xFE2F, CM }, { 0xFEFF, 0xFEFF, WJ },
    { 0xFF01, 0xFF01, EX }, { 0xFF04, 0xFF04, PR }, { 0xFF05, 0xFF05, PO }, { 0xFF08, 0xFF08, OP },
    { 0xFF09, 0xFF09, CL }, { 0xFF0C, 0xFF0C, CL }, { 0xFF0E, 0xFF0E, CL }, { 0xFF1A, 0xFF1B, NS },
    { 0xFF1F, 0xFF1F, EX }, { 0xFF3B, 0xFF3B, OP }, { 0xFF3D, 0xFF3D, CL }, { 0xFF5B, 0xFF5B, OP },
    { 0xFF5D, 0xFF5D, CL }, { 0xFF5F, 0xFF5F, OP }, { 0xFF60, 0xFF61, CL }, { 0xFF62, 0xFF62, OP },
    { 0xFF63, 0xFF64, CL }, { 0xFF65, 0xFF65, NS }, { 0xFF66, 0xFFDC, ID }, { 0xFFE0, 0xFFE0, PO },
    { 0xFFE1, 0xFFE1, PR }, { 0xFFE5, 0xFFE6, PR }, { 0xFFFC, 0xFFFC, CB }, { 0x1F000, 0x1FAFF, ID },
    { 0x20000, 0x3FFFD, ID }, { 0xE0001, 0xE01EF, CM },
};

static enum cls class_of(uint32_t c)
{
    size_t a = 0, b = sizeof ranges / sizeof *ranges;
    while (a < b) {
        size_t m = (a + b) / 2;
        if (c < ranges[m].from)
            b = m;
        else if (c > ranges[m].to)
            a = m + 1;
        else
            return ranges[m].cls;
    }
    return AL;
}

int tl_is_mark(uint32_t ch)
{
    enum cls c = class_of(ch);
    return (c == CM && ch >= 0x300) || c == ZWJ;
}

uint32_t tl_decode(const char *s, const char *end, int *len)
{
    const uint8_t *p = (const uint8_t *)s;
    uint32_t c = p[0];
    int n = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : -1;
    *len = 1;
    if (n == 0)
        return c;
    if (n < 0 || end - s <= n)
        return 0xFFFD;
    c &= 0x3Fu >> n;
    for (int i = 1; i <= n; i++) {
        if ((p[i] & 0xC0) != 0x80)
            return 0xFFFD;
        c = c << 6 | (p[i] & 0x3F);
    }
    if ((n == 2 && c < 0x800) || (n == 3 && (c < 0x10000 || c > 0x10FFFF)) || (c >= 0xD800 && c < 0xE000))
        return 0xFFFD;
    *len = n + 1;
    return c;
}

/* May a line be broken between a and b? `spaces` were between them; first:
   a begins a word. The numbers are the rules' (LB...). */
static int may_break(enum cls a, enum cls b, int spaces, int first)
{
    if (b == ZW)                                        /* 7 */
        return 0;
    if (a == ZW)                                        /* 8 */
        return 1;
    if (!spaces && (a == ZWJ || a == WJ || b == WJ || a == GL))         /* 8a, 11, 12 */
        return 0;
    if (b == WJ)
        return 0;
    if (b == GL && !spaces && a != BA && a != HY)       /* 12a */
        return 0;
    if (b == CL || b == CP || b == EX || b == IS || b == SY)            /* 13 */
        return 0;
    if (a == OP || (a == QU && b == OP) || ((a == CL || a == CP) && b == NS) || (a == B2 && b == B2))   /* 14-17 */
        return 0;
    if (spaces)                                         /* 18 */
        return 1;
    if (a == QU || b == QU)                             /* 19 */
        return 0;
    if (a == CB || b == CB)                             /* 20 */
        return 1;
    if (a == HY && first && b == AL)                    /* 20a: -x */
        return 0;
    if (b == BA || b == HY || b == NS || a == BB || b == IN)            /* 21, 22 */
        return 0;
    int la = a == AL || a == CM, lb = b == AL || b == CM;
    if ((la && b == NU) || (a == NU && lb))             /* 23 */
        return 0;
    if ((a == PR && b == ID) || (a == ID && b == PO))   /* 23a */
        return 0;
    if (((a == PR || a == PO) && lb) || (la && (b == PR || b == PO)))   /* 24 */
        return 0;
    if (((a == CL || a == CP || a == NU) && (b == PO || b == PR)) ||
        ((a == PO || a == PR) && (b == OP || b == NU)) ||
        ((a == HY || a == IS || a == NU || a == SY) && b == NU))        /* 25 */
        return 0;
    if ((la || a == IS) && lb)                          /* 28, 29 */
        return 0;
    if (((la || a == NU) && b == OP) || (a == CP && (lb || b == NU)))   /* 30 */
        return 0;
    return 1;                                           /* 31 */
}

void tl_break_classes(const uint32_t *ch, size_t n, uint8_t *out)
{
    enum cls last = BK;                 /* of the last character that was no space or mark */
    int spaces = 0, first = 0, begun = 0;
    for (size_t i = 0; i < n; i++) {
        enum cls c = class_of(ch[i]);
        out[i] = 0;
        if (i && class_of(ch[i - 1]) == BK && !(ch[i - 1] == '\r' && ch[i] == '\n')) {         /* 4, 5 */
            out[i] = 2;
            begun = 0;
        }
        if (c == BK || c == SP) {                       /* 6, 7 */
            if (c == SP)
                spaces++;
            else
                begun = spaces = 0;
            if (!begun)
                last = c;
            continue;
        }
        if ((c == CM || c == ZWJ) && begun && !spaces && last != ZW) {  /* 9 */
            if (c == ZWJ)
                last = ZWJ;
            continue;
        }
        if (c == CM || c == ZWJ)                        /* 10 */
            c = AL;
        if (begun)
            out[i] = (uint8_t)may_break(last, c, spaces, first);
        else if (spaces && out[i] != 2)
            out[i] = 1;                                 /* after the spaces a line begins with */
        first = !begun || spaces || out[i];
        last = c;
        begun = 1;
        spaces = 0;
    }
}

void tl_breaks(const char *s, size_t length, uint8_t *out)
{
    uint32_t *ch = calloc(length + 1, sizeof *ch);
    uint8_t *at = malloc(length + 1);
    size_t n = 0;
    memset(out, 0, length);
    if (ch && at) {
        int k;
        for (size_t i = 0; i < length; i += (size_t)k)
            ch[n++] = tl_decode(s + i, s + length, &k);
        tl_break_classes(ch, n, at);
        n = 0;
        for (size_t i = 0; i < length; i += (size_t)k) {
            tl_decode(s + i, s + length, &k);
            out[i] = at[n++];
        }
    }
    free(ch);
    free(at);
}
