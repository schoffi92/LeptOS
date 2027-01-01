/*
 * mgf_keyname.c - reading a shortcut's text ("Ctrl+Shift+S") into the key
 * it names (MgfKeyCombo), for menus and mgf_shortcut (mgf_shortcut.c
 * matches keys against it).
 *
 * Co-op piece (MGF W5): written by Claude at Istvan's request, for him
 * to check.
 */
#include <string.h>
#include "mgf_internal.h"

/* The keys with names, and their scancodes. Several names may mean one
   key ("Del" and "Delete"). */
const struct mgf_key_name mgf_key_names[] = {
    { "F1", 0x3B, 0 }, { "F2", 0x3C, 0 }, { "F3", 0x3D, 0 }, { "F4", 0x3E, 0 },
    { "F5", 0x3F, 0 }, { "F6", 0x40, 0 }, { "F7", 0x41, 0 }, { "F8", 0x42, 0 },
    { "F9", 0x43, 0 }, { "F10", 0x44, 0 }, { "F11", 0x57, 0 }, { "F12", 0x58, 0 },
    { "Esc", 0x01, 0 }, { "Escape", 0x01, 0 },
    { "Enter", 0x1C, 0 }, { "Return", 0x1C, 0 },
    { "Tab", 0x0F, 0 }, { "Space", 0x39, 0 }, { "Backspace", 0x0E, 0 },
    { "Del", 0x53, 1 }, { "Delete", 0x53, 1 }, { "Ins", 0x52, 1 }, { "Insert", 0x52, 1 },
    { "Home", 0x47, 1 }, { "End", 0x4F, 1 },
    { "PgUp", 0x49, 1 }, { "PageUp", 0x49, 1 }, { "PgDn", 0x51, 1 }, { "PageDown", 0x51, 1 },
    { "Up", 0x48, 1 }, { "Down", 0x50, 1 }, { "Left", 0x4B, 1 }, { "Right", 0x4D, 1 },
    { NULL, 0, 0 }
};

/*
 * mgf_parse_shortcut - read text such as "Ctrl+Shift+S" into *out.
 *
 * The text is parts joined by '+': any of the modifiers, then one key.
 *
 *   modifiers  "Ctrl", "Shift", "Alt" (any case: "ctrl", "CTRL"), each at
 *              most once, in any order: out->mods |= MGF_MOD_CTRL,
 *              MGF_MOD_SHIFT, MGF_MOD_ALT.
 *   the key    the last part, exactly one:
 *              - one letter or digit (any case): out->ch = it, in lower
 *                case ('s' for "S"); scancode and extended 0;
 *              - or a name from mgf_key_names above (any case: "del",
 *                "F5", "pgdn"): out->scancode and out->extended from the
 *                table; ch 0.
 *
 * Returns 0, with *out filled in (every field: start from all 0). Returns
 * -1 for anything else, *out then undefined:
 *   NULL or ""; an empty part ("Ctrl++", "+S", "Ctrl+"); no key ("Ctrl",
 *   "Ctrl+Shift": a modifier as the last part); a key before the end
 *   ("S+Ctrl"); a modifier twice ("Ctrl+Ctrl+S"); an unknown name
 *   ("Ctrl+Foo", "F13"); a character that is neither a letter nor a digit
 *   ("Ctrl+!", "Ctrl+é").
 *
 * Examples (mgftest checks these):
 *   "Ctrl+S"        mods CTRL,        ch 's'
 *   "ctrl+shift+z"  mods CTRL|SHIFT,  ch 'z'
 *   "Alt+F4"        mods ALT,         scancode 0x3E, extended 0
 *   "Del"           mods 0,           scancode 0x53, extended 1
 *   "Shift+PgDn"    mods SHIFT,       scancode 0x51, extended 1
 *   "Ctrl+1"        mods CTRL,        ch '1'
 *
 * Done when mgftest's "shortcut:" checks pass (the menus' and windows'
 * shortcut checks use it too).
 */
/* Whether the n bytes at s are word, case aside (ASCII). */
static int same_word(const char *s, size_t n, const char *word)
{
    if (strlen(word) != n) return 0;
    for (size_t i = 0; i < n; i++) {
        int a = (unsigned char)s[i], b = (unsigned char)word[i];
        if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
        if (a != b) return 0;
    }
    return 1;
}

static int modifier(const char *s, size_t n)
{
    if (same_word(s, n, "ctrl")) return MGF_MOD_CTRL;
    if (same_word(s, n, "shift")) return MGF_MOD_SHIFT;
    if (same_word(s, n, "alt")) return MGF_MOD_ALT;
    return 0;
}

int mgf_parse_shortcut(const char *text, MgfKeyCombo *out)
{
    memset(out, 0, sizeof *out);
    if (!text || !*text) return -1;

    const char *part = text;
    for (;;) {
        const char *plus = strchr(part, '+');
        size_t n = plus ? (size_t)(plus - part) : strlen(part);
        if (n == 0) return -1;                      /* "Ctrl++", "+S", "Ctrl+" */
        int mod = modifier(part, n);

        if (plus) {                                 /* not the last part: a modifier */
            if (!mod || (out->mods & mod)) return -1;   /* "S+Ctrl", "Ctrl+Ctrl+S" */
            out->mods |= mod;
            part = plus + 1;
            continue;
        }

        /* The last part: the key. */
        if (mod) return -1;                         /* "Ctrl", "Ctrl+Shift" */
        if (n == 1) {                               /* a letter or a digit */
            int c = (unsigned char)part[0];
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return -1;
            out->ch = (uint32_t)c;
            return 0;
        }
        for (int i = 0; mgf_key_names[i].name; i++)  /* a named key */
            if (same_word(part, n, mgf_key_names[i].name)) {
                out->scancode = mgf_key_names[i].scancode;
                out->extended = mgf_key_names[i].extended;
                return 0;
            }
        return -1;                                  /* "Foo", "F13", "é" */
    }
}
