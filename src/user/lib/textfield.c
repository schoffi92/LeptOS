/*
 * textfield.c - a one-line text field (textfield.h).
 */
#include "textfield.h"
#include "utf8.h"
#include "clip.h"
#include "rat.h"                /* sys_clock; strlen, memcpy, memset (native: no libc) */

#define DOUBLE_PRESS_MS 400

/* Overlapping copies and a character set test: the native library has
   neither (no C library). */
static void move_bytes(char *dst, const char *src, size_t n)
{
    if (dst < src)
        for (size_t i = 0; i < n; i++) dst[i] = src[i];
    else
        for (size_t i = n; i-- > 0;) dst[i] = src[i];
}

static int in_set(const char *set, uint32_t c)
{
    for (; *set; set++)
        if ((unsigned char)*set == c)
            return 1;
    return 0;
}

/* ---- the text --------------------------------------------------------------- */

static size_t sel_lo(const struct textfield *t) { return t->cur < t->anchor ? t->cur : t->anchor; }
static size_t sel_hi(const struct textfield *t) { return t->cur < t->anchor ? t->anchor : t->cur; }

int tf_has_selection(const struct textfield *t)
{
    return t->cur != t->anchor;
}

void tf_select_all(struct textfield *t)
{
    t->anchor = 0;
    t->cur = t->len;
}

static size_t char_start(const char *s, size_t i)
{
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80)
        i--;
    return i;
}

void tf_sync(struct textfield *t)
{
    t->len = strlen(t->buf);
    if (t->cur > t->len) t->cur = t->len;
    if (t->anchor > t->len) t->anchor = t->len;
    t->cur = char_start(t->buf, t->cur);
    t->anchor = char_start(t->buf, t->anchor);
    if (t->first > t->cur) t->first = 0;
}

void tf_init(struct textfield *t, char *buf, size_t cap)
{
    memset(t, 0, sizeof *t);
    t->buf = buf;
    t->cap = cap;
    if (cap)
        buf[cap - 1] = '\0';
    t->len = strlen(buf);
    t->cur = t->anchor = t->len;
}

void tf_set(struct textfield *t, const char *s)
{
    size_t n = strlen(s);
    if (t->cap == 0)
        return;
    if (n > t->cap - 1)
        n = char_start(s, t->cap - 1);
    move_bytes(t->buf, s, n);
    t->buf[n] = '\0';
    t->len = n;
    t->cur = t->anchor = n;
    t->first = 0;
}

/* Remove the selection; the caret goes where it was. */
static void delete_selection(struct textfield *t)
{
    size_t lo = sel_lo(t), hi = sel_hi(t);
    move_bytes(t->buf + lo, t->buf + hi, t->len - hi + 1);     /* the NUL too */
    t->len -= hi - lo;
    t->cur = t->anchor = lo;
}

/* Insert one character at the caret, if the field takes it. */
static int insert_char(struct textfield *t, uint32_t cp)
{
    if (!utf8_printable(cp))
        return 0;
    if (cp < 0x80 && t->reject && in_set(t->reject, cp))
        return 0;
    if (t->maxchars > 0 && (int)utf8_count(t->buf, t->len) >= t->maxchars)
        return 0;
    return utf8_insert(t->buf, t->cap, &t->len, &t->cur, cp) == 0;
}

/* Insert text (a paste): its first line, as much as fits. */
static void insert_text(struct textfield *t, const char *s)
{
    uint32_t cp;
    while ((cp = utf8_decode(&s)) != 0 && cp != '\n' && cp != '\r') {
        if (cp == '\t')
            cp = ' ';
        insert_char(t, cp);
    }
    t->anchor = t->cur;
}

/* 1 when it is on the clipboard now. */
static int copy_selection(const struct textfield *t)
{
    return tf_has_selection(t) && !t->password &&   /* a password stays put */
           clip_set_text(t->buf + sel_lo(t), sel_hi(t) - sel_lo(t)) == 0;
}

/* ---- words (Ctrl-arrows, a double press) ------------------------------------ */

static int word_byte(unsigned char b)
{
    return b >= 0x80 || (b >= '0' && b <= '9') || (b >= 'a' && b <= 'z') ||
           (b >= 'A' && b <= 'Z') || b == '_';
}

static size_t word_left(const struct textfield *t, size_t i)
{
    while (i > 0 && !word_byte((unsigned char)t->buf[i - 1]))
        i--;
    while (i > 0 && word_byte((unsigned char)t->buf[i - 1]))
        i--;
    return char_start(t->buf, i);
}

static size_t word_right(const struct textfield *t, size_t i)
{
    while (i < t->len && !word_byte((unsigned char)t->buf[i]))
        i++;
    while (i < t->len && word_byte((unsigned char)t->buf[i]))
        i++;
    return i;
}

/* ---- keys ------------------------------------------------------------------- */

/* Move the caret to i: with Shift the selection grows, without it goes. */
static int move_to(struct textfield *t, size_t i, int shift)
{
    t->cur = i;
    if (!shift)
        t->anchor = i;
    return TF_MOVED;
}

int tf_key(struct textfield *t, const struct input_key *k)
{
    if (!k->pressed)
        return TF_IGNORED;
    int shift = (k->modifiers & INPUT_MOD_SHIFT) != 0;
    int ctrl = (k->modifiers & INPUT_MOD_CTRL) != 0;
    uint32_t ch = k->ch;

    if (ctrl) {
        /* The letter the layout puts on the key, so Ctrl-A is the key
           marked A; failing that, the US key. */
        int c = ch >= 'A' && ch <= 'Z' ? (int)(ch + 32) : ch >= 1 && ch <= 26 ? (int)(ch + 'a' - 1)
              : ch < 0x80 ? (int)ch : 0;
        if (!c && !k->extended)
            c = k->scancode == 0x1E ? 'a' : k->scancode == 0x2E ? 'c' :
                k->scancode == 0x2D ? 'x' : k->scancode == 0x2F ? 'v' : 0;
        switch (c) {
        case 'a':
            tf_select_all(t);
            return TF_MOVED;
        case 'c':
            copy_selection(t);
            return TF_MOVED;
        case 'x':
            if (!copy_selection(t))             /* not copied: not cut either */
                return TF_MOVED;
            delete_selection(t);
            return TF_CHANGED;
        case 'v': {
            struct clip_data d;
            if (clip_open(&d, CLIP_KIND_TEXT) != CLIP_KIND_TEXT)
                return TF_MOVED;
            if (tf_has_selection(t))
                delete_selection(t);
            insert_text(t, d.data);
            clip_close(&d);
            return TF_CHANGED;
        }
        }
    }

    if (!ctrl && utf8_printable(ch)) {          /* typing: over the selection */
        if (ch < 0x80 && t->reject && in_set(t->reject, ch))
            return TF_MOVED;                    /* refused: nothing changes */
        if (tf_has_selection(t))
            delete_selection(t);
        insert_char(t, ch);
        t->anchor = t->cur;
        return TF_CHANGED;
    }

    switch (k->scancode) {
    case 0x4B:                                  /* Left */
        if (ctrl)
            return move_to(t, word_left(t, t->cur), shift);
        if (!shift && tf_has_selection(t))
            return move_to(t, sel_lo(t), 0);    /* to the selection's start */
        return move_to(t, t->cur ? utf8_prev(t->buf, t->cur) : 0, shift);
    case 0x4D:                                  /* Right */
        if (ctrl)
            return move_to(t, word_right(t, t->cur), shift);
        if (!shift && tf_has_selection(t))
            return move_to(t, sel_hi(t), 0);
        return move_to(t, utf8_next(t->buf, t->len, t->cur), shift);
    case 0x47:                                  /* Home */
        return move_to(t, 0, shift);
    case 0x4F:                                  /* End */
        return move_to(t, t->len, shift);
    case 0x0E:                                  /* Backspace */
        if (tf_has_selection(t))
            delete_selection(t);
        else if (ctrl) {                        /* the word before */
            t->anchor = t->cur;
            t->cur = word_left(t, t->cur);
            delete_selection(t);
        } else
            utf8_backspace(t->buf, &t->len, &t->cur);
        t->anchor = t->cur;
        return TF_CHANGED;
    case 0x53:                                  /* Delete */
        if (tf_has_selection(t))
            delete_selection(t);
        else
            utf8_delete(t->buf, &t->len, t->cur);
        return TF_CHANGED;
    }
    return TF_IGNORED;
}

/* ---- measuring -------------------------------------------------------------- */

/* The width of bytes [from, to) as drawn. */
static int seg_width(const struct textfield *t, size_t from, size_t to)
{
    if (to <= from || !t->win)
        return 0;
    if (t->password)
        return (int)utf8_count(t->buf + from, to - from) * gfx_text_width(t->win, "*", t->scale);
    char piece[257];
    int w = 0;
    while (from < to) {                         /* in pieces, whole characters each */
        size_t n = to - from;
        if (n > sizeof piece - 1)
            n = char_start(t->buf + from, sizeof piece - 1);
        memcpy(piece, t->buf + from, n);
        piece[n] = '\0';
        w += gfx_text_width(t->win, piece, t->scale);
        from += n;
    }
    return w;
}

/* The byte nearest to window x on the field's line. */
static size_t pos_at(const struct textfield *t, int x)
{
    int acc = t->x;
    size_t i = t->first;
    while (i < t->len) {
        size_t next = utf8_next(t->buf, t->len, i);
        int cw = seg_width(t, i, next);
        if (x < acc + cw / 2)
            return i;
        acc += cw;
        i = next;
    }
    return t->len;
}

/* ---- the mouse -------------------------------------------------------------- */

int tf_hit(const struct textfield *t, int x, int y)
{
    return t->win && x >= t->x - 4 && x < t->x + t->width + 4 && y >= t->y - 4 && y < t->y + t->h + 4;
}

int tf_mouse(struct textfield *t, const struct gfx_event *ev)
{
    if (ev->type != WIN_EVENT_MOUSE || !t->win)
        return TF_IGNORED;
    if (ev->kind == WIN_MOUSE_PRESS && (ev->buttons & INPUT_BUTTON_LEFT)) {
        if (!tf_hit(t, ev->x, ev->y)) {
            t->dragging = 0;
            return TF_IGNORED;
        }
        uint64_t now = sys_clock() / 1000000;
        size_t p = pos_at(t, ev->x);
        if (t->last_press && now - t->last_press < DOUBLE_PRESS_MS) {
            /* A double press: the word there (or the gap between words). */
            size_t a = p, b = p;
            int in_word = p < t->len && word_byte((unsigned char)t->buf[p]);
            if (!in_word && p > 0 && word_byte((unsigned char)t->buf[p - 1]))
                in_word = 1, a = b = p - 1;
            while (a > 0 && word_byte((unsigned char)t->buf[a - 1]) == in_word)
                a--;
            while (b < t->len && word_byte((unsigned char)t->buf[b]) == in_word)
                b++;
            t->anchor = char_start(t->buf, a);
            t->cur = b;
            t->last_press = 0;
            t->dragging = 0;
            return TF_MOVED;
        }
        t->cur = t->anchor = p;
        t->last_press = now;
        t->dragging = 1;
        return TF_MOVED;
    }
    if (ev->kind == WIN_MOUSE_MOVE && t->dragging) {
        if (!(ev->buttons & INPUT_BUTTON_LEFT)) {
            t->dragging = 0;                    /* let go outside the window */
            return TF_IGNORED;
        }
        size_t p = pos_at(t, ev->x);
        if (ev->x < t->x && t->first > 0)       /* past the left edge: scroll */
            p = utf8_prev(t->buf, t->first);
        if (p == t->cur)
            return TF_IGNORED;
        t->cur = p;
        return TF_MOVED;
    }
    if (ev->kind == WIN_MOUSE_RELEASE && t->dragging) {
        t->dragging = 0;
        return TF_IGNORED;
    }
    return TF_IGNORED;
}

/* ---- drawing ---------------------------------------------------------------- */

static void draw_part(struct gfx_window *w, const struct textfield *t, int x, int y,
                      size_t from, size_t to, uint32_t color)
{
    if (to <= from)
        return;
    char piece[257];
    while (from < to) {
        size_t n;
        if (t->password) {
            n = 0;
            size_t i = from;
            while (i < to && n < sizeof piece - 1) {
                piece[n++] = '*';
                i = utf8_next(t->buf, t->len, i);
            }
            piece[n] = '\0';
            gfx_text(w, x, y, piece, color, t->scale);
            x += gfx_text_width(w, piece, t->scale);
            from = i;
            continue;
        }
        n = to - from;
        if (n > sizeof piece - 1)
            n = char_start(t->buf + from, sizeof piece - 1);
        memcpy(piece, t->buf + from, n);
        piece[n] = '\0';
        gfx_text(w, x, y, piece, color, t->scale);
        x += gfx_text_width(w, piece, t->scale);
        from += n;
    }
}

void tf_draw(struct gfx_window *w, struct textfield *t, int x, int y, int width, int h,
             const struct tf_style *s, int focused)
{
    t->win = w;
    t->x = x;
    t->y = y;
    t->width = width;
    t->h = h;
    t->scale = s->scale;
    int room = width - s->caret_w;

    /* Scroll: the caret in view, and no space wasted on the right. */
    if (t->first > t->cur)
        t->first = t->cur;
    t->first = char_start(t->buf, t->first);
    size_t from = t->cur;                       /* (backwards: the text may be long) */
    for (int used = 0; from > t->first;) {
        size_t before = utf8_prev(t->buf, from);
        used += seg_width(t, before, from);
        if (used > room)
            break;
        from = before;
    }
    if (from > t->first)
        t->first = from;
    while (t->first > 0 && seg_width(t, utf8_prev(t->buf, t->first), t->len) <= room)
        t->first = utf8_prev(t->buf, t->first);

    /* What fits. */
    size_t end = t->first;
    int used = 0;
    while (end < t->len) {
        size_t next = utf8_next(t->buf, t->len, end);
        int cw = seg_width(t, end, next);
        if (used + cw > width)
            break;
        used += cw;
        end = next;
    }

    size_t lo = sel_lo(t), hi = sel_hi(t);
    if (lo < t->first) lo = t->first;
    if (hi > end) hi = end;
    if (hi > lo) {
        int bx = x + seg_width(t, t->first, lo);
        int bw = seg_width(t, lo, hi);
        gfx_fill(w, bx, y, bw, h, s->sel);
        draw_part(w, t, x, y, t->first, lo, s->text);
        draw_part(w, t, bx, y, lo, hi, s->sel_text);
        draw_part(w, t, bx + bw, y, hi, end, s->text);
    } else {
        draw_part(w, t, x, y, t->first, end, s->text);
    }
    if (focused && t->cur >= t->first && t->cur <= end)
        gfx_fill(w, x + seg_width(t, t->first, t->cur), y, s->caret_w, h, s->caret);
}
