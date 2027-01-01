/*
 * leptos_text.c - NetSurf's URL bar edits like every other LeptOS text
 * field: selection, the clipboard, UTF-8, the keyboard layout.
 *
 * fbtk's writable text (fbtk/text.c, upstream, unmodified) stores one byte
 * a key and moves and deletes a byte at a time, has no selection and no
 * Delete, and inserts -1 as a byte for a key that types nothing. So the URL
 * bar gets our handlers in front of upstream's (leptos_text_keys, from the
 * fbtk_create_writable_text wrapper in leptos_theme.c):
 *
 *   keys    ours do all the editing -- Left/Right/Home/End (Shift selects,
 *           Ctrl by word), Backspace/Delete, typing over the selection,
 *           Ctrl-A/C/X/V. Enter, the modifiers and focus go on to upstream.
 *   mouse   the first press selects the whole address, so that typing
 *           replaces it; then a press places the caret, a drag selects, a
 *           double press selects a word.
 *   redraw  upstream draws the text and caret; then the selected span is
 *           tinted (multiplied by a blue), so the text stays readable.
 *
 * Positions come from the same font metrics upstream uses (its
 * fb_text_font_style, repeated here for FreeType, which LeptOS builds with).
 *
 * F6 goes to the URL bar, as in other browsers (leptos_text_focus_url, from
 * the surface's key handler): NetSurf gives the focus to the page, and
 * without it the URL bar is reachable only with the mouse.
 *
 * The keyboard layout: fbtk_keycode_to_ucs4 (fbtk/event.c) is wrapped
 * (--wrap, app.mk) to answer with the character the key typed in the
 * session's layout (leptos_key_typed), so a page's form fields get 'ő'
 * through browser_window_key_press, and the URL bar too.
 */
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <libnsfb.h>
#include <libnsfb_event.h>
#include "netsurf/types.h"
#include "utils/errors.h"             /* nserror, which font.h uses */
#include "netsurf/plot_style.h"
#include "framebuffer/gui.h"         /* bbox_t, which fbtk.h uses */
#include "framebuffer/fbtk.h"
#include "framebuffer/font.h"
#include "framebuffer/fbtk/widget.h"
#include "leptos_theme.h"
#include "utf8.h"

/* ---- fbtk_keycode_to_ucs4, in the session's layout ------------------------ */

int __real_fbtk_keycode_to_ucs4(int code, fbtk_modifier_type mods);

int __wrap_fbtk_keycode_to_ucs4(int code, fbtk_modifier_type mods)
{
    if (!(mods & (FBTK_MOD_LCTRL | FBTK_MOD_RCTRL))) {  /* Ctrl: NS_KEY_COPY... */
        int ch = leptos_key_typed(code);
        if (ch != 0)
            return ch;
    }
    return __real_fbtk_keycode_to_ucs4(code, mods);
}

/* ---- the URL bar's state -------------------------------------------------- */

static fbtk_callback up_input, up_click, up_redraw;    /* upstream's handlers */
static fbtk_widget_t *urlbar;           /* the only writable text NetSurf makes */
static bool shift, ctrl;
static size_t anchor;                   /* the selection's other end (the caret: idx) */
static const char *seen_text;           /* the text as we last left it: when */
static int seen_len;                    /* NetSurf sets a new URL, no selection */
static bool dragging;
static long last_press_ms;

#define SELECTION_TINT 0xA8CCF5         /* the selected span, multiplied by this */
#define DOUBLE_PRESS_MS 400

#define TXT(w) ((w)->u.text)

/* fbtk/text.c's fb_text_font_style, for FreeType. */
static void font_style(fbtk_widget_t *w, int *pad, plot_font_style_t *fs)
{
    *pad = (TXT(w).outline ? 1 : 0) + w->height / 6;
    int fh = w->height - 2 * *pad;
    fs->family = PLOT_FONT_FAMILY_SANS_SERIF;
    fs->size = (fh * PLOT_STYLE_SCALE * 72) / FBTK_DPI;
    fs->weight = 400;
    fs->flags = FONTF_NONE;
    fs->background = w->bg;
    fs->foreground = w->fg;
}

static int width_of(fbtk_widget_t *w, size_t n)
{
    int pad, width = 0;
    plot_font_style_t fs;
    font_style(w, &pad, &fs);
    if (n && TXT(w).text)
        fb_font_width(&fs, TXT(w).text, n, &width);
    return width;
}

/* How far upstream's redraw shifts the text left to show the caret. */
static int scroll_of(fbtk_widget_t *w)
{
    int pad, cx, cy, ch;
    plot_font_style_t fs;
    font_style(w, &pad, &fs);
    if (fbtk_get_caret(w, &cx, &cy, &ch) && w->width - 2 * pad < cx)
        return (w->width - 2 * pad) - cx;
    return 0;
}

static void caret_gone(fbtk_widget_t *w)
{
    int x, y, h;
    if (fbtk_get_caret(w, &x, &y, &h))
        fbtk_request_redraw(w);
}

/* After an edit or a move: the caret where idx is, and a redraw. */
static void changed(fbtk_widget_t *w)
{
    int pad;
    plot_font_style_t fs;
    font_style(w, &pad, &fs);
    TXT(w).idx_offset = width_of(w, (size_t)TXT(w).idx);
    TXT(w).width = width_of(w, (size_t)TXT(w).len);
    fbtk_set_caret(w, true, TXT(w).idx_offset + pad, pad, w->height - 2 * pad, caret_gone);
    seen_text = TXT(w).text;
    seen_len = TXT(w).len;
    fbtk_request_redraw(w);
}

/* NetSurf replaced the text (a new page's URL): forget the selection. */
static void check_text(fbtk_widget_t *w)
{
    if (TXT(w).text != seen_text || TXT(w).len != seen_len) {
        anchor = (size_t)TXT(w).idx;
        seen_text = TXT(w).text;
        seen_len = TXT(w).len;
    }
    if (anchor > (size_t)TXT(w).len)
        anchor = (size_t)TXT(w).len;
}

static size_t sel_lo(fbtk_widget_t *w) { size_t i = (size_t)TXT(w).idx; return i < anchor ? i : anchor; }
static size_t sel_hi(fbtk_widget_t *w) { size_t i = (size_t)TXT(w).idx; return i < anchor ? anchor : i; }
static bool has_sel(fbtk_widget_t *w) { return (size_t)TXT(w).idx != anchor; }

/* ---- editing -------------------------------------------------------------- */

static void delete_range(fbtk_widget_t *w, size_t lo, size_t hi)
{
    char *s = TXT(w).text;
    size_t len = (size_t)TXT(w).len;
    memmove(s + lo, s + hi, len - hi + 1);              /* the NUL too */
    TXT(w).len = (int)(len - (hi - lo));
    TXT(w).idx = (int)lo;
    anchor = lo;
}

static void delete_selection(fbtk_widget_t *w)
{
    if (has_sel(w))
        delete_range(w, sel_lo(w), sel_hi(w));
}

static void insert_bytes(fbtk_widget_t *w, const char *b, size_t n)
{
    size_t len = (size_t)TXT(w).len, idx = (size_t)TXT(w).idx;
    char *s = realloc(TXT(w).text, len + n + 1);
    if (s == NULL)
        return;
    memmove(s + idx + n, s + idx, len - idx + 1);
    memcpy(s + idx, b, n);
    TXT(w).text = s;
    TXT(w).len = (int)(len + n);
    TXT(w).idx = (int)(idx + n);
    anchor = idx + n;
}

/* A paste: the first line of s, without control characters. */
static void insert_text(fbtk_widget_t *w, const char *s)
{
    uint32_t cp;
    while ((cp = utf8_decode(&s)) != 0 && cp != '\n' && cp != '\r') {
        if (!utf8_printable(cp))
            continue;
        char enc[UTF8_MAX];
        insert_bytes(w, enc, (size_t)utf8_encode(cp, enc));
    }
}

static int word_byte(unsigned char b)
{
    return b >= 0x80 || (b >= '0' && b <= '9') || (b >= 'a' && b <= 'z') ||
           (b >= 'A' && b <= 'Z') || b == '_';
}

static size_t word_left(fbtk_widget_t *w, size_t i)
{
    const char *s = TXT(w).text;
    while (i > 0 && !word_byte((unsigned char)s[i - 1])) i--;
    while (i > 0 && word_byte((unsigned char)s[i - 1])) i--;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
    return i;
}

static size_t word_right(fbtk_widget_t *w, size_t i)
{
    const char *s = TXT(w).text;
    size_t len = (size_t)TXT(w).len;
    while (i < len && !word_byte((unsigned char)s[i])) i++;
    while (i < len && word_byte((unsigned char)s[i])) i++;
    return i;
}

static void move_to(fbtk_widget_t *w, size_t i)
{
    TXT(w).idx = (int)i;
    if (!shift)
        anchor = i;
}

/* ---- keys ----------------------------------------------------------------- */

static int text_keys(fbtk_widget_t *w, fbtk_callback_info *cbi)
{
    nsfb_event_t *ev = cbi->event;
    if (ev == NULL || TXT(w).text == NULL) {    /* gaining the focus */
        if (TXT(w).text)
            anchor = (size_t)TXT(w).idx;
        return up_input(w, cbi);
    }
    int k = ev->value.keycode;
    bool down = ev->type == NSFB_EVENT_KEY_DOWN;
    if (k == NSFB_KEY_LSHIFT || k == NSFB_KEY_RSHIFT)
        shift = down;
    if (k == NSFB_KEY_LCTRL || k == NSFB_KEY_RCTRL)
        ctrl = down;
    if (!down || k == NSFB_KEY_RETURN || k == NSFB_KEY_LSHIFT || k == NSFB_KEY_RSHIFT ||
        k == NSFB_KEY_LCTRL || k == NSFB_KEY_RCTRL)
        return up_input(w, cbi);                /* it keeps its modifiers, and Enter */

    check_text(w);
    char *s = TXT(w).text;
    size_t idx = (size_t)TXT(w).idx, len = (size_t)TXT(w).len;

    if (ctrl) {
        switch (k) {
        case NSFB_KEY_a: anchor = 0; TXT(w).idx = (int)len; break;
        case NSFB_KEY_c:
            if (has_sel(w)) leptos_clip_set(s + sel_lo(w), sel_hi(w) - sel_lo(w));
            return 0;
        case NSFB_KEY_x:
            if (!has_sel(w)) return 0;
            leptos_clip_set(s + sel_lo(w), sel_hi(w) - sel_lo(w));
            delete_selection(w);
            break;
        case NSFB_KEY_v: {
            static char text[4097];     /* all the clipboard holds */
            if (leptos_clip_get(text, sizeof text) < 0) return 0;
            delete_selection(w);
            insert_text(w, text);
            break;
        }
        case NSFB_KEY_u: anchor = 0; TXT(w).idx = (int)len; delete_selection(w); break;
        case NSFB_KEY_LEFT: move_to(w, word_left(w, idx)); break;
        case NSFB_KEY_RIGHT: move_to(w, word_right(w, idx)); break;
        case NSFB_KEY_BACKSPACE:
            if (has_sel(w)) delete_selection(w);
            else delete_range(w, word_left(w, idx), idx);
            break;
        default:
            return 0;
        }
        changed(w);
        return 0;
    }

    switch (k) {
    case NSFB_KEY_LEFT:
        if (!shift && has_sel(w)) move_to(w, sel_lo(w));
        else move_to(w, idx ? utf8_prev(s, idx) : 0);
        break;
    case NSFB_KEY_RIGHT:
        if (!shift && has_sel(w)) move_to(w, sel_hi(w));
        else move_to(w, utf8_next(s, len, idx));
        break;
    case NSFB_KEY_HOME: move_to(w, 0); break;
    case NSFB_KEY_END: move_to(w, len); break;
    case NSFB_KEY_BACKSPACE:
        if (has_sel(w)) delete_selection(w);
        else if (idx) delete_range(w, utf8_prev(s, idx), idx);
        break;
    case NSFB_KEY_DELETE:
        if (has_sel(w)) delete_selection(w);
        else if (idx < len) delete_range(w, idx, utf8_next(s, len, idx));
        break;
    case NSFB_KEY_UP: case NSFB_KEY_DOWN: case NSFB_KEY_PAGEUP: case NSFB_KEY_PAGEDOWN:
        return 0;
    default: {
        int ch = fbtk_keycode_to_ucs4(k, shift ? FBTK_MOD_LSHIFT : FBTK_MOD_CLEAR);
        if (ch < ' ' || !utf8_printable((uint32_t)ch))
            return 0;                           /* types nothing (or Tab, Escape) */
        char enc[UTF8_MAX];
        int n = utf8_encode((uint32_t)ch, enc);
        if (n == 0)
            return 0;
        delete_selection(w);
        insert_bytes(w, enc, (size_t)n);
        break;
    }
    }
    changed(w);
    return 0;
}

/* ---- the mouse ------------------------------------------------------------ */

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* The byte nearest to x (relative to the widget). */
static size_t pos_at(fbtk_widget_t *w, int x)
{
    int pad, actual;
    size_t idx = 0;
    plot_font_style_t fs;
    font_style(w, &pad, &fs);
    if (TXT(w).text && TXT(w).len)
        fb_font_position(&fs, TXT(w).text, (size_t)TXT(w).len, x - pad - scroll_of(w), &idx, &actual);
    return idx;
}

static int text_move(fbtk_widget_t *w, fbtk_callback_info *cbi)
{
    if (!dragging || !(leptos_mouse_buttons() & 1)) {
        dragging = false;                       /* let go (anywhere) */
        fbtk_set_handler(w, FBTK_CBT_POINTERMOVE, NULL, NULL);
        fbtk_tgrab_pointer(w);                  /* the grab ends */
        return 0;
    }
    size_t p = pos_at(w, cbi->x);
    if (p != (size_t)TXT(w).idx) {
        TXT(w).idx = (int)p;                    /* the anchor stays: a selection */
        changed(w);
    }
    return 0;
}

static int text_click(fbtk_widget_t *w, fbtk_callback_info *cbi)
{
    if (cbi->event == NULL || cbi->event->value.keycode != NSFB_KEY_MOUSE_1 ||
        TXT(w).text == NULL)
        return up_click(w, cbi);
    if (cbi->event->type != NSFB_EVENT_KEY_DOWN)
        return 0;                               /* a release: the drag's end, in text_move */
    check_text(w);
    int cx, cy, ch;
    if (!fbtk_get_caret(w, &cx, &cy, &ch)) {    /* not typed in until now: all of it */
        anchor = 0;
        TXT(w).idx = TXT(w).len;
        last_press_ms = now_ms();
        changed(w);
        return 0;
    }
    size_t p = pos_at(w, cbi->x);
    long now = now_ms();
    if (last_press_ms && now - last_press_ms < DOUBLE_PRESS_MS) {
        /* A double press: the word there (or the gap between words). */
        const char *s = TXT(w).text;
        size_t len = (size_t)TXT(w).len, a = p, b = p;
        int in = p < len && word_byte((unsigned char)s[p]);
        if (!in && p > 0 && word_byte((unsigned char)s[p - 1]))
            in = 1, a = b = p - 1;
        while (a > 0 && word_byte((unsigned char)s[a - 1]) == in) a--;
        while (b < len && word_byte((unsigned char)s[b]) == in) b++;
        while (a > 0 && ((unsigned char)s[a] & 0xC0) == 0x80) a--;
        anchor = a;
        TXT(w).idx = (int)b;
        last_press_ms = 0;
        changed(w);
        return 0;
    }
    last_press_ms = now;
    anchor = p;
    TXT(w).idx = (int)p;
    changed(w);
    if (!dragging && (leptos_mouse_buttons() & 1)) {   /* a drag may follow */
        dragging = true;
        fbtk_set_handler(w, FBTK_CBT_POINTERMOVE, text_move, NULL);
        fbtk_tgrab_pointer(w);
    }
    return 0;
}

/* ---- drawing the selection ------------------------------------------------ */

static int text_redraw(fbtk_widget_t *w, fbtk_callback_info *cbi)
{
    int r = up_redraw(w, cbi);
    if (TXT(w).text == NULL)
        return r;
    check_text(w);
    if (!has_sel(w))
        return r;
    int pad;
    plot_font_style_t fs;
    font_style(w, &pad, &fs);
    nsfb_bbox_t box;
    fbtk_get_bbox(w, &box);
    int base = box.x0 + pad + scroll_of(w);
    nsfb_bbox_t band = { base + width_of(w, sel_lo(w)), box.y0 + pad,
                         base + width_of(w, sel_hi(w)), box.y1 - pad };
    if (band.x0 < box.x0 + pad) band.x0 = box.x0 + pad;
    if (band.x1 > box.x1 - pad) band.x1 = box.x1 - pad;
    if (band.x1 <= band.x0 || band.y1 <= band.y0)
        return r;

    nsfb_t *fb = fbtk_get_nsfb(w);
    uint8_t *px;
    int linelen;
    if (nsfb_get_buffer(fb, &px, &linelen) != 0)
        return r;
    nsfb_claim(fb, &band);
    for (int y = band.y0; y < band.y1; y++) {   /* XRGB8888: multiply each channel */
        uint32_t *row = (uint32_t *)(px + y * linelen);
        for (int x = band.x0; x < band.x1; x++) {
            uint32_t c = row[x], out = 0;
            for (int sh = 0; sh < 24; sh += 8)
                out |= ((((c >> sh) & 0xFF) * ((SELECTION_TINT >> sh) & 0xFF)) / 255) << sh;
            row[x] = out;
        }
    }
    nsfb_update(fb, &band);
    return r;
}

/* ---- hooking it up -------------------------------------------------------- */

void leptos_text_keys(fbtk_widget_t *w)
{
    if (w == NULL)
        return;
    fbtk_callback prev = fbtk_set_handler(w, FBTK_CBT_INPUT, text_keys, w);
    if (prev != text_keys)
        up_input = prev;
    prev = fbtk_set_handler(w, FBTK_CBT_CLICK, text_click, NULL);
    if (prev != text_click)
        up_click = prev;
    prev = fbtk_set_handler(w, FBTK_CBT_REDRAW, text_redraw, NULL);
    if (prev != text_redraw)
        up_redraw = prev;
    urlbar = w;
}

/* Without the linker's --wrap options (app.mk) NetSurf would work, but with
   none of our wrappers, and nobody would notice. This keeps one of them in
   the program: its __real_ is then undefined, and the link fails. */
static int (*const volatile wrapped)(int, fbtk_modifier_type) = __wrap_fbtk_keycode_to_ucs4;

/* What a first click on it does: take the focus, all of the address
   selected. */
void leptos_text_focus_url(void)
{
    (void)wrapped;
    if (urlbar == NULL)
        return;
    fbtk_set_focus(urlbar);
    fbtk_post_callback(urlbar, FBTK_CBT_INPUT, NULL);   /* gaining the focus */
    if (TXT(urlbar).text) {
        check_text(urlbar);
        TXT(urlbar).idx = TXT(urlbar).len;
        anchor = 0;
        changed(urlbar);
    }
}
