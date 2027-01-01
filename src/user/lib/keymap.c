/*
 * keymap.c - the keyboard layouts (see keymap.h).
 *
 * Each layout is written the way the keyboard looks: one UTF-8 string per
 * row of keys and per level, a character for each key from left to right,
 * a space where that level types nothing. The rows and their scancodes:
 *
 *   number row  0x29, 0x02..0x0D        (13 keys: ` 1 2 ... 0 - =)
 *   top row     0x10..0x1B              (12 keys: Q W E ... [ ])
 *   home row    0x1E..0x28, 0x2B        (12 keys: A S D ... ; ' and the key
 *                                        next to Enter: \ on US, # on UK/DE)
 *   bottom row  0x56, 0x2C..0x35        (11 keys: the key left of Z on ISO
 *                                        keyboards, then Z X C ... /)
 *
 * The characters a layout lists in `dead` are dead keys wherever they appear.
 * The tables are built from the strings once, on first use.
 */
#include "keymap.h"
#include "utf8.h"
#include "rat.h"

#define ROWS 4
static const uint8_t row_codes[ROWS][13] = {
    { 0x29, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D },
    { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B },
    { 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x2B },
    { 0x56, 0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35 },
};
static const int row_len[ROWS] = { 13, 12, 12, 11 };

struct layout_src {
    const char *name, *title;
    const char *row[ROWS][4];           /* [row][level]; NULL or "": nothing */
    const char *dead;                   /* the characters that are dead keys */
};

static const struct layout_src sources[] = {
    { "us", "English (US)", {
        { "`1234567890-=", "~!@#$%^&*()_+" },
        { "qwertyuiop[]",  "QWERTYUIOP{}" },
        { "asdfghjkl;'\\", "ASDFGHJKL:\"|" },
        { "\\zxcvbnm,./",  "|ZXCVBNM<>?" },
      }, "" },
    { "uk", "English (UK)", {
        { "`1234567890-=", "¬!\"£$%^&*()_+", "¦   €        " },
        { "qwertyuiop[]",  "QWERTYUIOP{}",   "  é   úíó   ", "  É   ÚÍÓ   " },
        { "asdfghjkl;'#",  "ASDFGHJKL:@~",   "á           ", "Á           " },
        { "\\zxcvbnm,./",  "|ZXCVBNM<>?" },
      }, "" },
    { "de", "German", {
        { "^1234567890ß´", "°!\"§$%&/()=?`", "  ²³   {[]}\\ " },
        { "qwertzuiopü+",  "QWERTZUIOPÜ*",   "@ €        ~" },
        { "asdfghjklöä#",  "ASDFGHJKLÖÄ'" },
        { "<yxcvbnm,.-",   ">YXCVBNM;:_",    "|      µ   " },
      }, "^´`" },
    { "fr", "French", {
        { "²&é\"'(-è_çà)=", " 1234567890°+", "  ~#{[|`\\^@]}" },
        { "azertyuiop^$",   "AZERTYUIOP¨£",  "  €        ¤" },
        { "qsdfghjklmù*",   "QSDFGHJKLM%µ" },
        { "<wxcvbn,;:!",    ">WXCVBN?./§" },
      }, "^¨" },
    { "hu", "Hungarian", {
        { "0123456789öüó", "§'\"+!%/=()ÖÜÓ", " ~ˇ^˘°˛`˙´˝¨¸" },
        { "qwertzuiopőú",  "QWERTZUIOPŐÚ",   "\\|Ä   €Í  ÷×" },
        { "asdfghjkléáű",  "ASDFGHJKLÉÁŰ",   "äđĐ[] íłŁ$ß¤" },
        { "íyxcvbnm,.-",   "ÍYXCVBNM?:_",    "<>#&@{}<;>*" },
      }, "" },
};
#define NLAYOUTS (int)(sizeof sources / sizeof sources[0])

static struct keymap maps[NLAYOUTS];
static int built;

static int is_dead(const char *dead, uint32_t c)
{
    const char *p = dead;
    uint32_t d;
    while ((d = utf8_decode(&p)) != 0)
        if (d == c)
            return 1;
    return 0;
}

static void build(void)
{
    for (int l = 0; l < NLAYOUTS; l++) {
        const struct layout_src *src = &sources[l];
        struct keymap *m = &maps[l];
        m->name = src->name;
        m->title = src->title;
        /* The keys outside the four rows type the same everywhere. */
        static const struct { uint8_t sc; uint32_t c; } common[] = {
            { 0x01, 27 }, { 0x0E, '\b' }, { 0x0F, '\t' }, { 0x1C, '\n' },
            { 0x37, '*' }, { 0x39, ' ' },
        };
        for (unsigned i = 0; i < sizeof common / sizeof common[0]; i++)
            m->key[common[i].sc][0] = m->key[common[i].sc][1] = common[i].c;
        for (int r = 0; r < ROWS; r++)
            for (int lv = 0; lv < 4; lv++) {
                const char *p = src->row[r][lv];
                if (!p)
                    continue;
                for (int k = 0; k < row_len[r] && *p; k++) {
                    uint32_t c = utf8_decode(&p);
                    if (c == ' ')
                        continue;               /* this level types nothing */
                    if (lv >= 2)
                        m->altgr = 1;
                    m->key[row_codes[r][k]][lv] = is_dead(src->dead, c) ? KEYMAP_DEAD | c : c;
                }
            }
    }
    built = 1;
}

int keymap_count(void) { return NLAYOUTS; }

const struct keymap *keymap_at(int i)
{
    if (!built)
        build();
    return i >= 0 && i < NLAYOUTS ? &maps[i] : NULL;
}

const struct keymap *keymap_find(const char *name)
{
    for (int i = 0; i < NLAYOUTS; i++)
        if (name && strcmp(sources[i].name, name) == 0)
            return keymap_at(i);
    return NULL;
}

const struct keymap *keymap_default(void) { return keymap_at(0); }

/* ---- translating ------------------------------------------------------- */

/* The capital of a Latin letter (ASCII, Latin-1, Latin Extended-A), or c. */
static uint32_t upper(uint32_t c)
{
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;
    if (c == 0xFF) return 0x178;
    if (c >= 0x100 && c <= 0x137 && (c & 1)) return c - 1;
    if (c >= 0x139 && c <= 0x148 && !(c & 1)) return c - 1;
    if (c >= 0x14A && c <= 0x177 && (c & 1)) return c - 1;
    if (c >= 0x179 && c <= 0x17E && !(c & 1)) return c - 1;
    return c;
}

/* An accent on a letter: { accent, letter, result }. */
static const uint16_t compose[][3] = {
    { '^', 'a', 0xE2 }, { '^', 'A', 0xC2 }, { '^', 'e', 0xEA }, { '^', 'E', 0xCA },
    { '^', 'i', 0xEE }, { '^', 'I', 0xCE }, { '^', 'o', 0xF4 }, { '^', 'O', 0xD4 },
    { '^', 'u', 0xFB }, { '^', 'U', 0xDB },
    { 0xB4, 'a', 0xE1 }, { 0xB4, 'A', 0xC1 }, { 0xB4, 'e', 0xE9 }, { 0xB4, 'E', 0xC9 },
    { 0xB4, 'i', 0xED }, { 0xB4, 'I', 0xCD }, { 0xB4, 'o', 0xF3 }, { 0xB4, 'O', 0xD3 },
    { 0xB4, 'u', 0xFA }, { 0xB4, 'U', 0xDA }, { 0xB4, 'y', 0xFD }, { 0xB4, 'Y', 0xDD },
    { '`', 'a', 0xE0 }, { '`', 'A', 0xC0 }, { '`', 'e', 0xE8 }, { '`', 'E', 0xC8 },
    { '`', 'i', 0xEC }, { '`', 'I', 0xCC }, { '`', 'o', 0xF2 }, { '`', 'O', 0xD2 },
    { '`', 'u', 0xF9 }, { '`', 'U', 0xD9 },
    { 0xA8, 'a', 0xE4 }, { 0xA8, 'A', 0xC4 }, { 0xA8, 'e', 0xEB }, { 0xA8, 'E', 0xCB },
    { 0xA8, 'i', 0xEF }, { 0xA8, 'I', 0xCF }, { 0xA8, 'o', 0xF6 }, { 0xA8, 'O', 0xD6 },
    { 0xA8, 'u', 0xFC }, { 0xA8, 'U', 0xDC }, { 0xA8, 'y', 0xFF },
    { '~', 'a', 0xE3 }, { '~', 'A', 0xC3 }, { '~', 'o', 0xF5 }, { '~', 'O', 0xD5 },
    { '~', 'n', 0xF1 }, { '~', 'N', 0xD1 },
};

uint32_t keymap_translate(const struct keymap *m, struct keymap_state *st,
                          const struct input_key *k)
{
    if (!k->pressed)
        return 0;
    if (k->extended) {                          /* the keypad's Enter and / */
        if (k->scancode == 0x1C) return '\n';
        if (k->scancode == 0x35) return '/';
        return 0;
    }
    if (k->scancode >= KEYMAP_KEYS)
        return 0;

    const uint32_t *lv = m->key[k->scancode];
    int shift = (k->modifiers & INPUT_MOD_SHIFT) != 0;
    int altgr = m->altgr && (k->modifiers & INPUT_MOD_ALTGR);
    uint32_t plain = lv[0] & ~KEYMAP_DEAD, shifted = lv[1] & ~KEYMAP_DEAD;
    /* Caps Lock: Shift reversed, on letters only (their Shift is their capital). */
    if (!altgr && (k->modifiers & INPUT_MOD_CAPS) && plain != shifted && upper(plain) == shifted)
        shift = !shift;
    uint32_t c = lv[(altgr ? 2 : 0) + shift];

    if (k->modifiers & INPUT_MOD_CTRL)          /* a shortcut: no accents */
        return c & ~KEYMAP_DEAD;

    if (c & KEYMAP_DEAD) {
        uint32_t accent = c & ~KEYMAP_DEAD;
        if (st->dead == accent) {               /* twice: the accent itself */
            st->dead = 0;
            return accent;
        }
        st->dead = accent;
        return 0;
    }
    if (c == 0 || st->dead == 0)                /* Shift on its way to the letter */
        return c;

    uint32_t accent = st->dead;
    st->dead = 0;
    if (c == ' ')
        return accent;                          /* the accent on its own */
    for (unsigned i = 0; i < sizeof compose / sizeof compose[0]; i++)
        if (compose[i][0] == accent && compose[i][1] == c)
            return compose[i][2];
    return c;                                   /* no such letter: just the key */
}
