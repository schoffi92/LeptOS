/* The system dialogs' look, from the user's theme file: see uitheme.h. */
#include "uitheme.h"
#include "textfield.h"
#include "rat.h"
#include "fs.h"
#include "userdir.h"
#include "appearance.h"

/* The theme ui_theme_load opened: it holds the icons ui_file_icon hands out
   (static: a struct theme carries its own icon memory). */
static struct theme current;

void ui_theme_from(struct ui_theme *t, const struct theme *th)
{
#define C(id) theme_color(th, THEME_C_##id)
    int line = theme_metric(th, THEME_M_OUTLINE);
    *t = (struct ui_theme){
        .outlined = line >= 2, .line = line < 1 ? 1 : line,
        .shadow = theme_metric(th, THEME_M_SHADOW),
        .uppercase = theme_metric(th, THEME_M_UPPERCASE),
        .ink = C(OUTLINE), .bg = C(WINDOW), .strip = C(STRIP), .rule = C(RULE),
        .text = C(TEXT), .dim = C(TEXT_DIM), .field = C(FIELD),
        .sel = C(SELECTION), .onsel = C(SELECTION_TEXT), .caret = C(CARET),
        .btn = C(BUTTON), .btn_text = C(BUTTON_TEXT),
        .primary = C(DEFAULT_BUTTON), .primary_text = C(DEFAULT_BUTTON_TEXT),
        .dir = C(FOLDER), .file = C(FILE), .dir_text = C(FOLDER_TEXT),
        .sb_track = C(SCROLL_TRACK), .sb_thumb = C(SCROLL_THUMB),
        .menu = C(MENU), .menu_text = C(MENU_TEXT), .menu_hover = C(MENU_HOVER),
        .info = C(INFO), .warning = C(WARNING), .danger = C(DANGER),
        .mark_text = C(MARK_TEXT), .error = C(ERROR),
    };
#undef C
}

void ui_theme_load(struct ui_theme *t)
{
    struct appearance look;
    appearance_defaults(&look);
    char home[256], cfg[FS_PATH_MAX];
    if (user_home(home, sizeof home)) {
        rat_snprintf(cfg, sizeof cfg, "%s/.config/appearance", home);
        appearance_load(cfg, &look);
    }
    ui_theme_use(t, look.theme_name);
}

void ui_theme_use(struct ui_theme *t, const char *codename)
{
    theme_open(&current, codename);           /* failing: the built-in Light */
    ui_theme_from(t, &current);
}

const struct theme_image *ui_file_icon(const char *name, int dir, int exec, int size)
{
    return theme_file_icon(&current, name, dir, exec, size);
}

void ui_outline(struct gfx_window *w, int x, int y, int wd, int h, int th, uint32_t c)
{
    for (int k = 0; k < th; k++, x++, y++, wd -= 2, h -= 2) {
        gfx_fill(w, x, y, wd, 1, c);
        gfx_fill(w, x, y + h - 1, wd, 1, c);
        gfx_fill(w, x, y, 1, h, c);
        gfx_fill(w, x + wd - 1, y, 1, h, c);
    }
}

void ui_capitals(char *text)
{
    for (uint8_t *s = (uint8_t *)text; *s; s++) {
        if (*s >= 'a' && *s <= 'z') {
            *s -= 32;
        } else if (*s >= 0xC3 && *s <= 0xC5 && (s[1] & 0xC0) == 0x80) {
            uint32_t c = ((*s & 0x1Fu) << 6) | (s[1] & 0x3Fu);
            if (c >= 0xE0 && c <= 0xFE && c != 0xF7)
                c -= 32;                    /* Latin-1 */
            else if (c == 0xFF)
                c = 0x178;                  /* y with two dots */
            else if ((c >= 0x100 && c <= 0x137 && c != 0x131) || (c >= 0x14A && c <= 0x177))
                c &= ~1u;                   /* pairs, the capital even */
            else if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E))
                c -= !(c & 1);              /* pairs, the capital odd */
            *s = (uint8_t)(0xC0 | (c >> 6));
            *++s = (uint8_t)(0x80 | (c & 0x3F));
        }
    }
}

void ui_button(struct gfx_window *w, const struct ui_theme *t, int x, int y, int wd, int h,
               const char *label, int primary, int scale)
{
    char up[64];
    size_t i = 0;
    for (; label[i] && i < sizeof up - 1; i++)
        up[i] = label[i];
    while (i && label[i] && ((uint8_t)label[i] & 0xC0) == 0x80)
        i--;                                /* cut: not inside a letter */
    up[i] = '\0';
    if (t->uppercase)
        ui_capitals(up);
    if (t->shadow > 0)
        gfx_fill(w, x + t->shadow, y + t->shadow, wd, h, t->ink);    /* a hard shadow */
    gfx_fill(w, x, y, wd, h, primary ? t->primary : t->btn);
    if (t->outlined)
        ui_outline(w, x, y, wd, h, t->line, t->ink);
    int tw = gfx_text_width(w, up, scale);
    gfx_text(w, x + (wd - tw) / 2, y + (h - 14) / 2, up,
             primary ? t->primary_text : t->btn_text, scale);
}

void ui_field(struct gfx_window *w, const struct ui_theme *t, int x, int y, int wd, int h)
{
    gfx_fill(w, x, y, wd, h, t->field);
    if (t->outlined) ui_outline(w, x, y, wd, h, t->line, t->ink);
    else gfx_fill(w, x, y, wd, 1, t->rule);
}

void ui_textfield(struct gfx_window *w, const struct ui_theme *t, struct textfield *tf,
                  int x, int y, int wd, int h, int scale, int focused)
{
    ui_field(w, t, x, y, wd, h);
    struct tf_style s = { t->text, t->sel, t->onsel, t->caret, t->outlined ? 2 : 1, scale };
    tf_draw(w, tf, x + 5, y + 4, wd - 10, h - 8, &s, focused);
}

void ui_strip(struct gfx_window *w, const struct ui_theme *t, int x, int y, int wd, int h,
              int rule_on_top)
{
    int rh = t->outlined ? t->line : 1;
    gfx_fill(w, x, y, wd, h, t->strip);
    gfx_fill(w, x, rule_on_top ? y : y + h - rh, wd, rh, t->rule);
}

void ui_badge(struct gfx_window *w, const struct ui_theme *t, int x, int y, int wd, int h,
              uint32_t fill)
{
    gfx_fill(w, x, y, wd, h, fill);
    if (t->outlined) ui_outline(w, x, y, wd, h, wd < 20 ? 1 : t->line, t->ink);
}
