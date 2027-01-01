/*
 * mgf_ui.c - Qt Designer forms, live: a .ui file made into MGF widgets
 * (mgf_ui_load), its values read and written as text by field name, the
 * program's handlers connected by name, and a dialog made of a form.
 *
 * The .ui file is read by lib/uiform.c, the same reader /bin/formdlg and
 * mkpack's check use (one implementation: docs/form_dialog.md lists what
 * it takes). It gives a model: fields (what the user edits, each with its
 * name as its value's key), items (labels, group boxes, tabs, previews...)
 * and layouts. This file builds the widgets from it: a layout becomes a
 * box or a grid, a field its control. LeptOS's own widgets (a colour or
 * font field, a palette, a preview, a picture, live labels and search
 * boxes) are small classes here, kept in step with the fields they name.
 *
 * Values are text, as formdlg saves and returns them: a number, 1/0, a
 * combo box's item (its English text), "rrggbb", a path. The MgfUi goes
 * when the form's top widget is destroyed.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>                    /* strcasecmp */
#include <libintl.h>
#include "mgf_internal.h"
#include "uiform.h"
#include "theme.h"
#include "userdir.h"
#include "fs.h"
#include "ttf.h"

/* The words MGF adds to a form (its buttons, a theme's name...): formdlg's
   catalog, which has them already. */
#define _(s) dgettext("formdlg", s)
#define N_(s) (s)

#define UI_ARENA   (256 * 1024)         /* the parsed XML: a time zone list is big */
#define UI_FILE_MAX (192 * 1024)
#define MAX_THEMES 32
#define MAX_LANGS  64

#define SC_BACKSPACE 0x0E
#define SC_ENTER     0x1C
#define SC_SPACE     0x39
#define SC_UP        0x48
#define SC_DOWN      0x50
#define SC_LEFT      0x4B
#define SC_RIGHT     0x4D
#define SC_PGUP      0x49
#define SC_PGDN      0x51
#define SC_DELETE    0x53

struct uiref { MgfUi *ui; int i; };     /* a field's handlers' data */

struct uilist {                         /* a QListWidget's items */
    char **names; int nnames;           /* a folder list's files (else the form's items) */
    int *map; int nshown;               /* the rows shown: raw item numbers (a search filters) */
};

struct MgfUi {
    struct uf_form F;
    char *buf;                          /* the .ui text: F points into it */
    unsigned char *arena;
    MgfWidget *root;                    /* the form's top layout */
    MgfWidget *dialog;                  /* mgf_ui_dialog's, or NULL */
    MgfWidget *fw[UF_MAX_FIELDS];       /* each field's control (named as the field) */
    MgfWidget *num[UF_MAX_FIELDS];      /* a slider's number */
    MgfWidget *iw[UF_MAX_ITEMS];        /* each item's widget */
    char *imgpath[UF_MAX_ITEMS];        /* an image's file, as last shown */
    struct uiref ref[UF_MAX_FIELDS];
    struct uilist list[UF_MAX_FIELDS];
    const char *opt_en[UF_MAX_OPTS];    /* items as written: a choice's value stays English */
    char theme_names[MAX_THEMES][THEME_NAME_MAX], theme_codes[MAX_THEMES][THEME_CODENAME_MAX];
    int ntheme;
    char lang_names[MAX_LANGS][LANG_NAME_MAX], lang_codes[MAX_LANGS][LANG_CODE_MAX];
    int nlang;
    char filters[1024]; size_t nfilters;  /* <field>.filter values from a values file */
    int pressed;                        /* the QPushButton that ended the dialog, or -1 */
    int refreshing;
};

static char ui_err[200];
static int ui_err_line;

static void set_error(const char *msg, int line)
{
    snprintf(ui_err, sizeof ui_err, "%s", msg);
    ui_err_line = line;
}

const char *mgf_ui_error(int *line)
{
    if (line) *line = ui_err_line;
    return ui_err;
}

/* ---- Small helpers ------------------------------------------------------- */

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
         : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static uint32_t hex6(const char *s)
{
    uint32_t v = 0;
    for (int k = 0; k < 6 && s[k]; k++) v = v * 16 + (uint32_t)(hexval(s[k]) < 0 ? 0 : hexval(s[k]));
    return v;
}

static int to_int(const char *s, int *out)
{
    char *end;
    long v = strtol(s, &end, 10);
    if (end == s) return 0;
    while (*end == ' ' || *end == '\r') end++;
    if (*end) return 0;
    *out = (int)v;
    return 1;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static int ends_with(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    if (b > a) return 0;
    for (size_t i = 0; i < b; i++) {
        char x = s[a - b + i], y = suf[i];
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
    }
    return 1;
}

static const char *base_name(const char *p)
{
    const char *b = p;
    for (; *p; p++) if (*p == '/') b = p + 1;
    return b;
}

static int contains_ci(const char *hay, const char *needle)
{
    for (; ; hay++) {
        size_t k = 0;
        while (needle[k] && hay[k] &&
               (hay[k] | (hay[k] >= 'A' && hay[k] <= 'Z' ? 32 : 0)) ==
               (needle[k] | (needle[k] >= 'A' && needle[k] <= 'Z' ? 32 : 0)))
            k++;
        if (!needle[k]) return 1;
        if (!*hay) return 0;
    }
}

/* Does a file name pass a filter like ".rfn,.ttf" ("*": everything)? */
static int name_passes(const char *name, const char *filter)
{
    if (!filter || !*filter || !strcmp(filter, "*")) return 1;
    char suf[32];
    for (const char *p = filter; *p; ) {
        while (*p == ',' || *p == ' ') p++;
        size_t n = 0;
        while (p[n] && p[n] != ',' && p[n] != ' ') n++;
        if (n && n < sizeof suf) {
            memcpy(suf, p, n);
            suf[n] = '\0';
            if (!strcmp(suf, "*") || ends_with(name, suf)) return 1;
        }
        p += n;
    }
    return 0;
}

static int field_named(const MgfUi *ui, const char *name, size_t n)
{
    for (int i = 0; i < ui->F.nf; i++)
        if (strlen(ui->F.f[i].name) == n && !memcmp(ui->F.f[i].name, name, n))
            return i;
    return -1;
}

static void ui_refresh(MgfUi *ui);

/* ---- Lists ---------------------------------------------------------------- */

static int raw_count(MgfUi *ui, int fi)
{
    return ui->F.f[fi].dir ? ui->list[fi].nnames : ui->F.f[fi].nopt;
}

static const char *raw_name(MgfUi *ui, int fi, int r)    /* as shown */
{
    return ui->F.f[fi].dir ? ui->list[fi].names[r] : ui->F.opt[ui->F.f[fi].opt0 + r];
}

/* The raw item the list's current row shows, or -1. */
static int list_raw(MgfUi *ui, int fi)
{
    int cur = mgf_list_current(ui->fw[fi]);
    return cur >= 0 && cur < ui->list[fi].nshown ? ui->list[fi].map[cur] : -1;
}

static int by_name(const void *a, const void *b)
{
    return mgf_compare_natural(*(char *const *)a, *(char *const *)b);
}

static void load_dir(MgfUi *ui, int fi)
{
    struct uilist *L = &ui->list[fi];
    for (int k = 0; k < L->nnames; k++) free(L->names[k]);
    free(L->names);
    L->names = NULL;
    L->nnames = 0;
    struct fs_stat st;
    int64_t h = fs_open(ui->F.f[fi].dir, FS_READ_ACCESS, 0, &st);
    if (h < 0) return;
    int cap = 0;
    uint64_t idx = 0;
    for (;;) {
        char nm[FS_NAME_MAX];
        struct fs_stat es;
        int64_t r = fs_list((uint32_t)h, idx, nm, &es);
        if (r < 0) break;
        idx = (uint64_t)r + 1;
        if (es.type != FS_TYPE_FILE || !name_passes(nm, ui->F.f[fi].filter)) continue;
        if (L->nnames == cap) {
            int nc = cap ? cap * 2 : 32;
            char **nn = realloc(L->names, (size_t)nc * sizeof *nn);
            if (!nn) break;
            L->names = nn;
            cap = nc;
        }
        if (!(L->names[L->nnames] = strdup(nm))) break;
        L->nnames++;
    }
    fs_close((uint32_t)h);
    if (L->nnames > 1) qsort(L->names, (size_t)L->nnames, sizeof *L->names, by_name);
}

/* Show the items whose text contains `filter` (NULL: all); keep the item
   that was current if it still shows, else the first. */
static void list_fill(MgfUi *ui, int fi, const char *filter, int keep)
{
    struct uilist *L = &ui->list[fi];
    MgfWidget *w = ui->fw[fi];
    int n = raw_count(ui, fi);
    free(L->map);
    L->map = malloc((size_t)(n ? n : 1) * sizeof *L->map);
    L->nshown = 0;
    mgf_list_clear(w);
    int cur = -1;
    for (int r = 0; L->map && r < n; r++)
        if (!filter || contains_ci(raw_name(ui, fi, r), filter)) {
            if (r == keep) cur = L->nshown;
            L->map[L->nshown++] = r;
            mgf_list_add(w, raw_name(ui, fi, r));
        }
    if (L->nshown) mgf_list_set_current(w, cur >= 0 ? cur : 0);
}

/* A search box's text changed: filter its list. */
static void apply_filter(MgfUi *ui, int s)
{
    int l = ui->F.f[s].filters;
    if (l < 0) return;
    list_fill(ui, l, mgf_text(ui->fw[s]), list_raw(ui, l));
}

/* ---- Values --------------------------------------------------------------- */

/* Field i's value as text (a text field's as it is: newlines and all). */
static const char *get_raw(MgfUi *ui, int i, char *buf, size_t sz)
{
    struct uf_field *f = &ui->F.f[i];
    MgfWidget *w = ui->fw[i];
    buf[0] = '\0';
    switch (f->kind) {
    case UF_INT: case UF_SLIDER: case UF_PROGRESS:
        snprintf(buf, sz, "%d", mgf_value(w));
        return buf;
    case UF_BOOL: case UF_RADIO:
        return mgf_checked(w) ? "1" : "0";
    case UF_BUTTON:
        return ui->pressed == i ? "1" : "0";
    case UF_CHOICE: {
        int c = mgf_combo_current(w);
        if (c < 0 || c >= f->nopt) return "";
        if (f->themes && ui->ntheme > 0) return ui->theme_codes[c];
        if (f->langs && ui->nlang > 0) return ui->lang_codes[c];
        return ui->opt_en[f->opt0 + c];
    }
    case UF_LIST: {
        int r = list_raw(ui, i);
        if (r < 0) return "";
        if (f->dir) { snprintf(buf, sz, "%s/%s", f->dir, ui->list[i].names[r]); return buf; }
        return ui->opt_en[f->opt0 + r];
    }
    case UF_PALETTE:
        return "";
    default:                    /* text, colour, font, paths, many lines */
        return mgf_text(w);
    }
}

static void set_text_max(MgfWidget *w, const char *s, int maxchars)
{
    if (maxchars <= 0) { mgf_set_text(w, s); return; }
    size_t b = 0;
    for (int c = 0; s[b] && c < maxchars; c++) {
        b++;
        while (s[b] && ((unsigned char)s[b] & 0xC0) == 0x80) b++;
    }
    char *t = malloc(b + 1);
    if (!t) return;
    memcpy(t, s, b);
    t[b] = '\0';
    mgf_set_text(w, t);
    free(t);
}

/* Set field i from text (a default, a line of a values file, the program). */
static void set_value(MgfUi *ui, int i, const char *s)
{
    struct uf_field *f = &ui->F.f[i];
    MgfWidget *w = ui->fw[i];
    int v;
    switch (f->kind) {
    case UF_INT: case UF_SLIDER: case UF_PROGRESS:
        if (to_int(s, &v)) mgf_set_value(w, v);
        break;
    case UF_BOOL: case UF_RADIO:
        mgf_set_checked(w, !strcmp(s, "1") || !strcmp(s, "true") || !strcmp(s, "yes"));
        break;
    case UF_BUTTON:
        if (!strcmp(s, "1")) ui->pressed = i;
        else if (ui->pressed == i) ui->pressed = -1;
        break;
    case UF_CHOICE:
        for (int o = 0; o < f->nopt; o++)
            if (!strcmp(ui->opt_en[f->opt0 + o], s) || !strcmp(ui->F.opt[f->opt0 + o], s) ||
                (f->themes && ui->ntheme > 0 && !strcmp(ui->theme_codes[o], s)) ||
                (f->langs && ui->nlang > 0 && !strcmp(ui->lang_codes[o], s))) {
                mgf_combo_set_current(w, o);
                break;
            }
        break;
    case UF_LIST: {
        struct uilist *L = &ui->list[i];
        char full[FS_PATH_MAX];
        for (int k = 0; k < L->nshown; k++) {
            int r = L->map[k];
            if (f->dir) snprintf(full, sizeof full, "%s/%s", f->dir, L->names[r]);
            else snprintf(full, sizeof full, "%s", ui->opt_en[f->opt0 + r]);
            if (!strcmp(full, s)) { mgf_list_set_current(w, k); break; }
        }
        break;
    }
    case UF_PALETTE:
        break;
    case UF_COLOR: {
        if (s[0] == '#') s++;
        else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
        int ok = strlen(s) == 6;
        for (int k = 0; ok && k < 6; k++) if (hexval(s[k]) < 0) ok = 0;
        if (!ok) return;
        mgf_set_text(w, s);
        mgf_emit(w, MGF_CHANGED);
        break;
    }
    case UF_MULTILINE: case UF_FONT:
        mgf_set_text(w, s);
        mgf_emit(w, MGF_CHANGED);
        break;
    default:
        set_text_max(w, s, f->maxlen);
        mgf_emit(w, MGF_CHANGED);
    }
    ui_refresh(ui);
}

/* A values file holds one line a value: a field of many lines is written
   with \n for its newlines and \\ for a backslash. */
static size_t put(char *out, size_t o, size_t cap, const char *s, size_t n)
{
    if (o + n < cap) memcpy(out + o, s, n);
    return o + n;
}

static size_t put_value(MgfUi *ui, int i, char *out, size_t o, size_t cap)
{
    char num[FS_PATH_MAX];
    const char *v = get_raw(ui, i, num, sizeof num);
    const char *nm = ui->F.f[i].name;
    o = put(out, o, cap, nm, strlen(nm));
    o = put(out, o, cap, "=", 1);
    if (ui->F.f[i].kind == UF_MULTILINE) {
        for (; *v; v++)
            o = *v == '\n' ? put(out, o, cap, "\\n", 2) : *v == '\\' ? put(out, o, cap, "\\\\", 2)
              : *v == '\r' ? o : put(out, o, cap, v, 1);
    } else {
        o = put(out, o, cap, v, strlen(v));
    }
    return put(out, o, cap, "\n", 1);
}

static int saved(const MgfUi *ui, int i)        /* kept in a values file */
{
    return i >= 0 && !ui->F.f[i].novalue && ui->F.f[i].kind != UF_BUTTON &&
           ui->F.f[i].kind != UF_PROGRESS;
}

int mgf_ui_values(MgfUi *ui, char *out, size_t size)
{
    if (!ui || !out || !size) return -1;
    size_t o = 0;
    for (int i = 0; i < ui->F.nf; i++)
        if (!ui->F.f[i].novalue) o = put_value(ui, i, out, o, size);
    if (o >= size) { out[size - 1] = '\0'; return -1; }
    out[o] = '\0';
    return (int)o;
}

int mgf_ui_get(MgfUi *ui, const char *name, char *out, size_t size)
{
    if (!ui || !name || !out || !size) return -1;
    int i = field_named(ui, name, strlen(name));
    if (i < 0) return -1;
    char num[FS_PATH_MAX];
    snprintf(out, size, "%s", get_raw(ui, i, num, sizeof num));
    return 0;
}

int mgf_ui_set(MgfUi *ui, const char *name, const char *value)
{
    if (!ui || !name || !value) return -1;
    int i = field_named(ui, name, strlen(name));
    if (i < 0) return -1;
    set_value(ui, i, value);
    return 0;
}

static char *read_all(const char *path, size_t max, size_t *len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    char *b = malloc(max + 1);
    size_t n = b ? fread(b, 1, max, fp) : 0;
    int more = b && n == max && fgetc(fp) != EOF;
    fclose(fp);
    if (!b || more) { free(b); return NULL; }
    b[n] = '\0';
    if (len) *len = n;
    return b;
}

/* Each `key=value` line of text, as (key, its length, value): the value's
   \r cut off. */
typedef void (*line_fn)(MgfUi *ui, const char *key, size_t kl, char *value);

static void each_line(MgfUi *ui, char *text, line_fn fn)
{
    for (char *p = text; *p; ) {
        char *eol = p;
        while (*eol && *eol != '\n') eol++;
        char *eq = p;
        while (eq < eol && *eq != '=') eq++;
        char keep = *eol;
        if (eq < eol) {
            char *end = eol;
            if (end > eq + 1 && end[-1] == '\r') end--;
            char c = *end;
            *end = '\0';
            fn(ui, p, (size_t)(eq - p), eq + 1);
            *end = c;
        }
        *eol = keep;
        p = *eol ? eol + 1 : eol;
    }
}

/* <field>.filter=... : that folder list's or font field's filter, this time. */
static void filter_line(MgfUi *ui, const char *key, size_t kl, char *value)
{
    if (kl <= 7 || memcmp(key + kl - 7, ".filter", 7)) return;
    int i = field_named(ui, key, kl - 7);
    size_t n = strlen(value);
    if (i < 0 || ui->nfilters + n + 1 > sizeof ui->filters) return;
    memcpy(ui->filters + ui->nfilters, value, n + 1);
    ui->F.f[i].filter = ui->filters + ui->nfilters;
    ui->nfilters += n + 1;
    if (ui->F.f[i].kind == UF_LIST && ui->F.f[i].dir) {
        load_dir(ui, i);
        list_fill(ui, i, NULL, -1);
    }
}

static void value_line(MgfUi *ui, const char *key, size_t kl, char *value)
{
    int i = field_named(ui, key, kl);
    if (!saved(ui, i)) return;
    if (ui->F.f[i].kind == UF_MULTILINE) {          /* \n and \\ back */
        char *o = value;
        for (char *s = value; *s; s++) {
            if (*s == '\\' && s[1] == 'n') { *o++ = '\n'; s++; }
            else if (*s == '\\' && s[1] == '\\') { *o++ = '\\'; s++; }
            else *o++ = *s;
        }
        *o = '\0';
    }
    set_value(ui, i, value);
}

int mgf_ui_load_values(MgfUi *ui, const char *path)
{
    if (!ui || !path) return -1;
    char *text = read_all(path, 64 * 1024, NULL);
    if (!text) return -1;
    each_line(ui, text, filter_line);
    each_line(ui, text, value_line);
    for (int i = 0; i < ui->F.nf; i++)          /* a search box's text filters at once */
        if (ui->F.f[i].filters >= 0) apply_filter(ui, i);
    free(text);
    return 0;
}

/* Rewrite the values file: the form's keys get their values now, every
   other line stays. Written aside and renamed over, never half-written. */
int mgf_ui_save_values(MgfUi *ui, const char *path)
{
    if (!ui || !path) return -1;
    size_t cap = 64 * 1024, o = 0;
    char *out = malloc(cap);
    if (!out) return -1;
    char *old = read_all(path, 64 * 1024, NULL);
    int done[UF_MAX_FIELDS] = { 0 };
    for (char *p = old; p && *p; ) {
        char *eol = p;
        while (*eol && *eol != '\n') eol++;
        char *eq = p;
        while (eq < eol && *eq != '=') eq++;
        int i = eq < eol ? field_named(ui, p, (size_t)(eq - p)) : -1;
        if (saved(ui, i)) {
            if (!done[i]) o = put_value(ui, i, out, o, cap);
            done[i] = 1;
        } else if (eol > p) {
            o = put(out, o, cap, p, (size_t)(eol - p));
            o = put(out, o, cap, "\n", 1);
        }
        p = *eol ? eol + 1 : eol;
    }
    free(old);
    for (int i = 0; i < ui->F.nf; i++)
        if (saved(ui, i) && !done[i]) o = put_value(ui, i, out, o, cap);
    int r = -1;
    if (o < cap) {
        char tmp[FS_PATH_MAX];
        snprintf(tmp, sizeof tmp, "%s.tmp", path);
        FILE *fp = fopen(tmp, "wb");
        if (fp) {
            int ok = fwrite(out, 1, o, fp) == o;
            ok = fclose(fp) == 0 && ok;
            if (ok && rename(tmp, path) == 0) r = 0;
            else remove(tmp);
        }
    }
    free(out);
    return r;
}

/* ---- Live labels, images, previews ---------------------------------------- */

/* A label's or image's text, its {key}s filled from its list's current
   item: {text} is the item's text, another key one of its properties. */
static const char *expand(MgfUi *ui, const struct uf_item *it, char *out, size_t cap)
{
    if (it->lsrc < 0) return it->text;
    int l = it->lsrc, r = list_raw(ui, l);
    const struct xml_node *node = r >= 0 && !ui->F.f[l].dir ? ui->F.optnode[ui->F.f[l].opt0 + r] : NULL;
    size_t o = 0;
    for (const char *s = it->text; *s && o + 1 < cap; ) {
        size_t n = 0;
        if (*s == '{')
            while (n < 31 && (s[1 + n] == '_' || s[1 + n] == '-' || s[1 + n] == '.' ||
                              (s[1 + n] >= '0' && s[1 + n] <= '9') ||
                              ((s[1 + n] | 32) >= 'a' && (s[1 + n] | 32) <= 'z')))
                n++;
        if (n && s[1 + n] == '}') {
            char key[32];
            memcpy(key, s + 1, n);
            key[n] = '\0';
            const char *v = r < 0 ? "" : !strcmp(key, "text") ? raw_name(ui, l, r)
                          : node ? uf_prop(node, key) : NULL;
            for (v = v ? v : ""; *v && o + 1 < cap; v++) out[o++] = *v;
            s += n + 2;
        } else {
            out[o++] = *s++;
        }
    }
    out[o] = '\0';
    return out;
}

/* Something changed: what follows other fields catches up. */
static void ui_refresh(MgfUi *ui)
{
    if (ui->refreshing) return;
    ui->refreshing = 1;
    char buf[1024];
    for (int i = 0; i < ui->F.nit; i++) {
        struct uf_item *it = &ui->F.it[i];
        MgfWidget *w = ui->iw[i];
        if (!w) continue;
        if (it->type == UF_I_PREVIEW) {
            mgf_update(w);
        } else if (it->type == UF_I_LABEL && it->lsrc >= 0) {
            const char *t = expand(ui, it, buf, sizeof buf);
            if (strcmp(t, mgf_text(w))) mgf_set_text(w, t);
        } else if (it->type == UF_I_IMAGE) {
            const char *p = expand(ui, it, buf, sizeof buf);
            if (!ui->imgpath[i] || strcmp(p, ui->imgpath[i])) {
                free(ui->imgpath[i]);
                ui->imgpath[i] = strdup(p);
                mgf_image_set(w, p);
            }
        }
    }
    for (int i = 0; i < ui->F.nf; i++)
        if (ui->num[i]) {
            snprintf(buf, sizeof buf, "%d", mgf_value(ui->fw[i]));
            if (strcmp(buf, mgf_text(ui->num[i]))) mgf_set_text(ui->num[i], buf);
        }
    ui->refreshing = 0;
}

static void field_changed(MgfWidget *w, void *data)
{
    (void)w;
    struct uiref *r = data;
    if (r->ui->F.f[r->i].filters >= 0) apply_filter(r->ui, r->i);
    ui_refresh(r->ui);
}

/* ---- LeptOS's own widgets ------------------------------------------------- */

static int field_h(void) { return mgf_text_height() + 10; }

static void field_box(MgfWidget *w, MgfPainter *p, int wd, int ht)
{
    int t = mgf_theme.outlined ? mgf_theme.line : 1;
    mgf_paint_fill(p, 0, 0, wd, ht, mgf_theme.field);
    mgf_paint_frame(p, 0, 0, wd, ht, t, mgf_theme.outlined ? mgf_theme.ink : mgf_theme.rule);
    if (mgf_focused(w) && mgf_enabled(w)) mgf_paint_frame(p, t, t, wd - 2 * t, ht - 2 * t, 1, mgf_theme.caret);
}

static int activates(const MgfEvent *ev)        /* a click, Enter or Space */
{
    if (ev->type == MGF_EV_RELEASE) return ev->button == 1;
    return ev->type == MGF_EV_KEY && ev->pressed && !ev->extended &&
           (ev->scancode == SC_ENTER || ev->scancode == SC_SPACE);
}

/* A colour field: a swatch and its rrggbb (the text); opens the colour dialog. */
static void color_paint(MgfWidget *w, MgfPainter *p)
{
    int wd = mgf_paint_width(p), ht = mgf_paint_height(p), th = mgf_text_height();
    field_box(w, p, wd, ht);
    mgf_paint_fill(p, 4, 4, 40, ht - 8, hex6(mgf_text(w)));
    mgf_paint_frame(p, 4, 4, 40, ht - 8, 1, mgf_theme.rule);
    mgf_paint_text(p, 52, (ht - th) / 2, mgf_text(w), mgf_theme.text);
    if (!mgf_enabled(w)) mgf_paint_fade(p, 0, 0, wd, ht);
}

static int color_event(MgfWidget *w, const MgfEvent *ev)
{
    if (ev->type == MGF_EV_PRESS || ev->type == MGF_EV_FOCUS_IN || ev->type == MGF_EV_FOCUS_OUT) {
        mgf_update(w);
        return 1;
    }
    if (!activates(ev)) return 0;
    if (ev->type == MGF_EV_RELEASE && (ev->x < 0 || ev->y < 0 || ev->x >= w->r.w || ev->y >= w->r.h))
        return 1;
    uint32_t c;
    if (mgf_pick_color(w, hex6(mgf_text(w)), &c) == 0) {
        char hx[8];
        snprintf(hx, sizeof hx, "%06x", (unsigned)c);
        mgf_set_text(w, hx);
        mgf_emit(w, MGF_CHANGED);
    }
    return 1;
}

static void pick_hint(MgfWidget *w, int *width, int *height)
{
    (void)w;
    *width = 10 * mgf_text_height();
    *height = field_h();
}

static void focusable_init(MgfWidget *w) { w->flags |= MGF_FOCUSABLE; }

static const MgfClass color_class = { "uicolor", 0, focusable_init, NULL, color_paint, color_event,
                                      pick_hint, NULL, NULL };

/* A font field: the font file's name (the text is its path); opens the
   font dialog; Backspace or Delete: the default font (""). */
struct fontfield { const char *filter; };

static void font_paint(MgfWidget *w, MgfPainter *p)
{
    int wd = mgf_paint_width(p), ht = mgf_paint_height(p), th = mgf_text_height();
    field_box(w, p, wd, ht);
    const char *t = mgf_text(w);
    MgfPainter in = mgf_paint_sub(p, 6, 0, wd - 12 - mgf_text_width("..."), ht);  /* clips only */
    mgf_paint_text(&in, 6,(ht - th) / 2, t[0] ? base_name(t) : _("(default)"),
                   t[0] ? mgf_theme.text : mgf_theme.dim);
    mgf_paint_text(p, wd - 6 - mgf_text_width("..."), (ht - th) / 2, "...", mgf_theme.dim);
    if (!mgf_enabled(w)) mgf_paint_fade(p, 0, 0, wd, ht);
}

static int font_event(MgfWidget *w, const MgfEvent *ev)
{
    struct fontfield *ff = w->priv;
    if (ev->type == MGF_EV_PRESS || ev->type == MGF_EV_FOCUS_IN || ev->type == MGF_EV_FOCUS_OUT) {
        mgf_update(w);
        return 1;
    }
    if (ev->type == MGF_EV_KEY && ev->pressed &&
        (ev->scancode == SC_BACKSPACE || (ev->extended && ev->scancode == SC_DELETE))) {
        if (mgf_text(w)[0]) { mgf_set_text(w, ""); mgf_emit(w, MGF_CHANGED); }
        return 1;
    }
    if (!activates(ev)) return 0;
    if (ev->type == MGF_EV_RELEASE && (ev->x < 0 || ev->y < 0 || ev->x >= w->r.w || ev->y >= w->r.h))
        return 1;
    char out[FS_PATH_MAX];
    if (mgf_pick_font(w, ff->filter, out, sizeof out) == 0 && out[0]) {
        mgf_set_text(w, out);
        mgf_emit(w, MGF_CHANGED);
    }
    return 1;
}

static const MgfClass font_class = { "uifont", sizeof(struct fontfield), focusable_init, NULL,
                                     font_paint, font_event, pick_hint, NULL, NULL };

/* A palette: colour swatches; a click, or the arrows, put one into the
   fields it names. */
struct palette { MgfUi *ui; int fi; int sel; };

static int cell_w(void) { return 2 * mgf_text_height() + 12; }
static int cell_h(void) { return mgf_text_height() + 8; }

static uint32_t pal_color(const struct uf_field *f, int k)
{
    const char *s = f->colors;
    for (int n = 0; *s; n++) {
        while (*s == ' ' || *s == ',' || *s == '\n' || *s == '\t' || *s == '\r') s++;
        if (!*s) break;
        if (n == k) return hex6(s);
        s += 6;
    }
    return 0;
}

static void palette_apply(struct palette *pl, int k)
{
    MgfUi *ui = pl->ui;
    struct uf_field *f = &ui->F.f[pl->fi];
    if (k < 0 || k >= f->ncolors) return;
    pl->sel = k;
    uint32_t c = pal_color(f, k);
    if (f->ntarget == 1) {
        char hx[8];
        snprintf(hx, sizeof hx, "%06x", (unsigned)c);
        set_value(ui, f->target[0], hx);
    } else {
        for (int t = 0; t < 3; t++)
            mgf_set_value(ui->fw[f->target[t]], (int)((c >> (16 - 8 * t)) & 0xFF));
    }
    ui_refresh(ui);
}

static void palette_paint(MgfWidget *w, MgfPainter *p)
{
    struct palette *pl = w->priv;
    const struct uf_field *f = &pl->ui->F.f[pl->fi];
    int cw = cell_w(), ch = cell_h(), foc = mgf_focused(w);
    mgf_paint_fill(p, 0, 0, mgf_paint_width(p), mgf_paint_height(p), mgf_theme.bg);
    for (int k = 0; k < f->ncolors; k++) {
        int x = 2 + (k % f->columns) * cw, y = 2 + (k / f->columns) * ch;
        mgf_paint_fill(p, x, y, cw - 4, ch - 4, pal_color(f, k));
        mgf_paint_frame(p, x, y, cw - 4, ch - 4, 1, mgf_theme.rule);
        if (foc && k == pl->sel) {
            mgf_paint_frame(p, x - 2, y - 2, cw, ch, 1, mgf_theme.text);
            mgf_paint_frame(p, x - 1, y - 1, cw - 2, ch - 2, 1, 0xFFFFFF);
        }
    }
    if (foc && pl->sel < 0)
        mgf_paint_frame(p, 0, 0, mgf_paint_width(p), mgf_paint_height(p), 1, mgf_theme.caret);
}

static int palette_event(MgfWidget *w, const MgfEvent *ev)
{
    struct palette *pl = w->priv;
    const struct uf_field *f = &pl->ui->F.f[pl->fi];
    if (ev->type == MGF_EV_FOCUS_IN || ev->type == MGF_EV_FOCUS_OUT) { mgf_update(w); return 1; }
    if (ev->type == MGF_EV_PRESS && ev->button == 1) {
        int c = (ev->x - 2) / cell_w(), r = (ev->y - 2) / cell_h();
        if (ev->x >= 2 && ev->y >= 2 && c < f->columns && r * f->columns + c < f->ncolors)
            palette_apply(pl, r * f->columns + c);
        mgf_update(w);
        return 1;
    }
    if (ev->type != MGF_EV_KEY || !ev->pressed || !ev->extended) return ev->type == MGF_EV_RELEASE;
    int k = pl->sel < 0 ? 0 : pl->sel;
    switch (ev->scancode) {
    case SC_LEFT:  k = pl->sel < 0 ? 0 : k - 1; break;
    case SC_RIGHT: k = pl->sel < 0 ? 0 : k + 1; break;
    case SC_UP:    k = pl->sel < 0 ? 0 : k - f->columns; break;
    case SC_DOWN:  k = pl->sel < 0 ? 0 : k + f->columns; break;
    default: return 0;
    }
    if (k >= 0 && k < f->ncolors) palette_apply(pl, k);
    mgf_update(w);
    return 1;
}

static void palette_hint(MgfWidget *w, int *width, int *height)
{
    struct palette *pl = w->priv;
    const struct uf_field *f = &pl->ui->F.f[pl->fi];
    int cols = f->ncolors < f->columns ? f->ncolors : f->columns;
    *width = cols * cell_w() + 4;
    *height = (f->ncolors + f->columns - 1) / f->columns * cell_h() + 4;
}

static const MgfClass palette_class = { "uipalette", sizeof(struct palette), focusable_init, NULL,
                                        palette_paint, palette_event, palette_hint, NULL, NULL };

/* A preview: a colour swatch and its #rrggbb, or sample text in a font. */
struct preview {
    MgfUi *ui; int ii;
    struct gfx_font *font;              /* malloc'd, loaded for `path` at `size` */
    char path[FS_PATH_MAX];
    int size, ok, tried;
};

static struct gfx_font *preview_font(struct preview *pv, const char *path, int size)
{
    if (!path[0]) return NULL;
    if (!pv->font && !(pv->font = malloc(sizeof *pv->font))) return NULL;
    if (!pv->tried || strcmp(path, pv->path) || size != pv->size) {
        snprintf(pv->path, sizeof pv->path, "%s", path);
        pv->size = size;
        pv->tried = 1;
        pv->ok = ends_with(path, ".ttf") ? ttf_load(path, size, 0, pv->font) == 0
                                         : gfx_load_font(path, pv->font) == 0;
    }
    return pv->ok ? pv->font : NULL;
}

static uint32_t preview_color(MgfUi *ui, const struct uf_item *it, uint32_t dflt)
{
    if (it->ncsrc == 1) return hex6(mgf_text(ui->fw[it->csrc[0]]));
    if (it->ncsrc != 3) return dflt;
    uint32_t c = 0;
    for (int k = 0; k < 3; k++)
        c = (c << 8) | (uint32_t)clampi(mgf_value(ui->fw[it->csrc[k]]), 0, 255);
    return c;
}

static void preview_paint(MgfWidget *w, MgfPainter *p)
{
    struct preview *pv = w->priv;
    MgfUi *ui = pv->ui;
    const struct uf_item *it = &ui->F.it[pv->ii];
    int wd = mgf_paint_width(p), ht = mgf_paint_height(p), th = mgf_text_height();
    mgf_paint_fill(p, 0, 0, wd, ht, mgf_theme.bg);
    if (it->fsrc < 0) {                         /* a swatch and its hex */
        uint32_t c = preview_color(ui, it, 0);
        int sw = wd < 80 ? wd : 80;
        mgf_paint_fill(p, 0, 0, sw, ht, c);
        mgf_paint_frame(p, 0, 0, sw, ht, 1, mgf_theme.rule);
        char hx[10];
        snprintf(hx, sizeof hx, "#%06x", (unsigned)c);
        mgf_paint_text(p, sw + 12, (ht - th) / 2, hx, mgf_theme.text);
        return;
    }
    mgf_paint_fill(p, 0, 0, wd, ht, mgf_theme.field);
    mgf_paint_frame(p, 0, 0, wd, ht, 1, mgf_theme.rule);
    char src[FS_PATH_MAX];
    const char *path = get_raw(ui, it->fsrc, src, sizeof src);
    struct gfx_font *f = preview_font(pv, path, it->fsize);
    if (!f && path[0]) {
        mgf_paint_text(p, 8, 10, _("(cannot load this font)"), mgf_theme.dim);
        return;
    }
    uint32_t col = preview_color(ui, it, 0x101418);
    int gray = f && f->mode == GFX_FONT_GRAY, ps = gray ? 1 : 2;
    int lh = (gray ? f->height : 8 * ps) + 6;
    struct gfx_window sw;
    int dx, dy;
    if (!mgf_paint_gfx_begin(p, &sw, &dx, &dy)) return;
    gfx_set_font(&sw, f);
    const char *t = it->text[0] ? it->text : _("The quick brown fox");
    for (int y = 10; *t && y + lh <= ht + 6; y += lh) {
        char line[128];
        size_t n = 0;
        while (t[n] && t[n] != '\n') n++;
        size_t c = n < sizeof line - 1 ? n : sizeof line - 1;
        memcpy(line, t, c);
        line[c] = '\0';
        gfx_text(&sw, 8 + dx, y + dy, line, col, ps);
        t += n;
        if (*t == '\n') t++;
    }
    gfx_set_font(&sw, mgf_font);
    mgf_paint_gfx_end(p);
}

static void preview_destroy(MgfWidget *w) { free(((struct preview *)w->priv)->font); }

static void preview_hint(MgfWidget *w, int *width, int *height)
{
    struct preview *pv = w->priv;
    const struct uf_item *it = &pv->ui->F.it[pv->ii];
    *width = it->w > 0 ? it->w : it->fsrc >= 0 ? 300 : 180;
    *height = it->h > 0 ? it->h : it->fsrc >= 0 ? 80 : field_h();
}

static const MgfClass preview_class = { "uipreview", sizeof(struct preview), NULL, preview_destroy,
                                        preview_paint, NULL, preview_hint, NULL, NULL };

/* A search box: a line edit whose Up, Down, Page Up and Page Down move in
   the list it filters. Its class is the line edit's with this in front. */
static MgfClass search_class;
static const MgfClass *lineedit_cls;

static int search_event(MgfWidget *w, const MgfEvent *ev)
{
    struct uiref *r = mgf_user(w);
    if (r && ev->type == MGF_EV_KEY && ev->extended &&
        (ev->scancode == SC_UP || ev->scancode == SC_DOWN ||
         ev->scancode == SC_PGUP || ev->scancode == SC_PGDN)) {
        MgfWidget *list = r->ui->fw[r->ui->F.f[r->i].filters];
        return list->cls->event ? list->cls->event(list, ev) : 0;
    }
    return lineedit_cls->event(w, ev);
}

/* ---- Building ------------------------------------------------------------- */

static void browse(MgfWidget *b, void *data)
{
    struct uiref *r = data;
    MgfUi *ui = r->ui;
    struct uf_field *f = &ui->F.f[r->i];
    char dir[FS_PATH_MAX], out[FS_PATH_MAX];
    snprintf(dir, sizeof dir, "%s", mgf_text(ui->fw[r->i]));
    char *slash = strrchr(dir, '/');
    if (dir[0] != '/' || !slash) dir[0] = '\0';
    else if (slash == dir) dir[1] = '\0';
    else *slash = '\0';
    const char *start = dir[0] ? dir : NULL;
    int rc = f->kind == UF_OPEN ? mgf_open_file(b, f->filter, start, out, sizeof out)
           : f->kind == UF_SAVE ? mgf_save_file(b, f->filter, start, out, sizeof out)
           :                      mgf_pick_folder(b, start, out, sizeof out);
    if (rc == 0 && out[0]) set_value(ui, r->i, out);
}

/* A width from Designer's minimumSize (pixels at the 16-pixel default
   text), grown or shrunk with the text; or `lines` text heights if unset. */
static int designer_w(int px, int lines)
{
    return px > 0 ? px * mgf_text_height() / 16 : lines * mgf_text_height();
}

static int list_rows_px(int rows)
{
    int rh = mgf_text_height() + 4;
    if (rh < 18) rh = 18;
    return rows * rh + 6;
}

static MgfWidget *build_field(MgfUi *ui, int fi, MgfWidget *parent)
{
    struct uf_field *f = &ui->F.f[fi];
    struct uiref *ref = &ui->ref[fi];
    MgfWidget *w = NULL, *place = NULL;
    switch (f->kind) {
    case UF_TEXT:
        w = mgf_lineedit(parent, NULL);
        if (!w) return NULL;
        mgf_lineedit_set_max(w, f->maxlen);
        mgf_lineedit_set_password(w, f->password);
        mgf_lineedit_set_placeholder(w, f->placeholder);
        set_text_max(w, f->text, f->maxlen);
        if (f->filters >= 0) {
            if (!lineedit_cls) {
                lineedit_cls = w->cls;
                search_class = *w->cls;
                search_class.name = "uisearch";
                search_class.event = search_event;
            }
            w->cls = &search_class;
            mgf_set_user(w, ref);
        }
        break;
    case UF_OPEN: case UF_SAVE: case UF_FOLDER: {
        place = mgf_hbox(parent);
        if (!place) return NULL;
        mgf_set_spacing(place, 4);
        w = mgf_lineedit(place, NULL);
        if (!w) return NULL;
        mgf_set_stretch(w, 1);
        mgf_lineedit_set_max(w, f->maxlen);
        mgf_lineedit_set_placeholder(w, f->placeholder);
        set_text_max(w, f->text, f->maxlen);
        MgfWidget *b = mgf_button(place, "...");
        if (b) {
            mgf_set_size_hint(b, mgf_text_width("...") + 16, -1);
            mgf_on(b, MGF_CLICKED, browse, ref);
        }
        break;
    }
    case UF_INT:
        w = mgf_spinbox(parent, f->min, f->max, f->value);
        break;
    case UF_SLIDER: {
        place = f->vertical ? mgf_vbox(parent) : mgf_hbox(parent);
        if (!place) return NULL;
        w = mgf_slider(place, f->min, f->max, f->value, f->vertical ? MGF_VERTICAL : 0);
        if (!w) return NULL;
        mgf_set_stretch(w, 1);
        if (f->fill >= 0) mgf_slider_set_color(w, f->fill);
        char most[16];
        snprintf(most, sizeof most, "%d", f->max > -f->min ? f->max : f->min);
        ui->num[fi] = mgf_label(place, "");
        if (ui->num[fi]) mgf_set_size_hint(ui->num[fi], mgf_text_width(most) + 12, -1);
        break;
    }
    case UF_PROGRESS:
        w = mgf_progress(parent, f->max);
        if (!w) return NULL;
        mgf_set_range(w, f->min, f->max);
        mgf_set_value(w, f->value);
        break;
    case UF_BOOL:
        w = mgf_checkbox(parent, f->label, f->value);
        break;
    case UF_RADIO:
        w = mgf_radio(parent, f->label);
        if (w && f->value) mgf_set_checked(w, 1);
        break;
    case UF_CHOICE:
        w = mgf_combobox(parent);
        if (!w) return NULL;
        for (int o = 0; o < f->nopt; o++) mgf_combo_add(w, ui->F.opt[f->opt0 + o]);
        if (f->nopt) mgf_combo_set_current(w, clampi(f->value, 0, f->nopt - 1));
        break;
    case UF_FONT:
        w = mgf_widget_new(parent, &font_class);
        if (!w) return NULL;
        ((struct fontfield *)w->priv)->filter = f->filter;
        mgf_set_text(w, f->text);
        break;
    case UF_COLOR:
        w = mgf_widget_new(parent, &color_class);
        if (w) mgf_set_text(w, f->text);
        break;
    case UF_LIST:
        w = mgf_listbox(parent);
        if (!w) return NULL;
        ui->fw[fi] = w;
        if (f->dir) load_dir(ui, fi);
        list_fill(ui, fi, NULL, -1);
        if (f->value > 0 && f->value < ui->list[fi].nshown) mgf_list_set_current(w, f->value);
        mgf_set_size_hint(w, designer_w(f->width, 14), list_rows_px(f->rows > 0 ? f->rows : 6));
        break;
    case UF_PALETTE: {
        w = mgf_widget_new(parent, &palette_class);
        if (!w) return NULL;
        struct palette *pl = w->priv;
        pl->ui = ui; pl->fi = fi; pl->sel = -1;
        break;
    }
    case UF_BUTTON:
        w = mgf_button(parent, f->label);
        if (w && f->isdefault) mgf_button_set_default(w, 1);
        break;
    case UF_MULTILINE:
        w = mgf_textedit(parent, f->text);
        if (w) mgf_set_size_hint(w, designer_w(f->width, 20),
                                 (f->rows > 0 ? f->rows : 5) * mgf_text_height() + 10);
        break;
    }
    if (!w) return NULL;
    ui->fw[fi] = w;
    mgf_set_name(w, f->name);
    mgf_on(w, MGF_CHANGED, field_changed, ref);
    return place ? place : w;
}

static MgfWidget *build_layout(MgfUi *ui, int l, MgfWidget *parent);

static MgfWidget *build_item(MgfUi *ui, int ii, MgfWidget *parent, int in_grid)
{
    struct uf_item *it = &ui->F.it[ii];
    MgfWidget *w = NULL;
    switch (it->type) {
    case UF_I_FIELD:
        return build_field(ui, it->field, parent);
    case UF_I_LABEL:
        w = mgf_label(parent, it->text);
        if (w && it->wrap)
            mgf_label_set_wrap(w, it->h > 0 ? (it->h - 4) / mgf_text_height() + 1 : 3);
        if (w && it->w > 0) {               /* Designer's minimum width: a label whose text */
            int cw, ch;                     /* comes from a list knows no better one */
            mgf_size_hint(w, &cw, &ch);
            if (cw < designer_w(it->w, 0)) mgf_set_size_hint(w, designer_w(it->w, 0), -1);
        }
        break;
    case UF_I_GROUP:
        w = mgf_groupbox(parent, it->text);
        if (w && it->layout >= 0) build_layout(ui, it->layout, w);
        break;
    case UF_I_LAYOUT:
        w = build_layout(ui, it->layout, parent);
        break;
    case UF_I_LINE:
        w = mgf_separator(parent);
        break;
    case UF_I_SPACER:
        if (!in_grid) return mgf_spacer(parent);
        w = mgf_panel(parent);
        if (w) mgf_set_size_hint(w, 0, 0);
        break;
    case UF_I_PREVIEW: {
        w = mgf_widget_new(parent, &preview_class);
        if (!w) return NULL;
        struct preview *pv = w->priv;
        pv->ui = ui; pv->ii = ii;
        break;
    }
    case UF_I_IMAGE:
        w = mgf_image(parent, NULL);
        if (w && (it->w > 0 || it->h > 0)) mgf_set_size_hint(w, it->w, it->h);
        break;
    case UF_I_TABS: {
        w = mgf_tabs(parent);
        if (!w) return NULL;
        for (int pi = ui->F.lay[it->layout].first; pi >= 0; pi = ui->F.it[pi].next) {
            MgfWidget *page = mgf_tabs_add(w, ui->F.it[pi].text);
            if (!page) continue;
            if (ui->F.it[pi].name[0]) mgf_set_name(page, ui->F.it[pi].name);
            ui->iw[pi] = page;
            build_layout(ui, ui->F.it[pi].layout, page);
        }
        mgf_tabs_set_current(w, it->field);
        break;
    }
    }
    if (!w) return NULL;
    ui->iw[ii] = w;
    if (it->name[0]) mgf_set_name(w, it->name);
    return w;
}

static MgfWidget *build_layout(MgfUi *ui, int l, MgfWidget *parent)
{
    struct uf_layout *ly = &ui->F.lay[l];
    int grid = ly->kind == UF_L_FORM || ly->kind == UF_L_GRID;
    MgfWidget *box = ly->kind == UF_L_VBOX ? mgf_vbox(parent)
                   : ly->kind == UF_L_HBOX ? mgf_hbox(parent) : mgf_grid(parent);
    if (!box) return NULL;
    if (ly->kind == UF_L_FORM) mgf_grid_col_stretch(box, 1, 1);
    const char *rs = ly->rowstretch;
    for (int row = 0; rs && *rs; row++) {
        mgf_grid_row_stretch(box, row, atoi(rs));
        while (*rs && *rs != ',') rs++;
        if (*rs) rs++;
    }
    for (int ii = ly->first; ii >= 0; ii = ui->F.it[ii].next) {
        struct uf_item *it = &ui->F.it[ii];
        MgfWidget *w = build_item(ui, ii, box, grid);
        if (w && grid) mgf_grid_cell(w, it->row, it->col, it->rowspan, it->colspan);
    }
    /* A label in a form layout's first column names the field beside it:
       Alt and its letter go there. */
    if (ly->kind == UF_L_FORM)
        for (int a = ly->first; a >= 0; a = ui->F.it[a].next) {
            struct uf_item *la = &ui->F.it[a];
            if (la->type != UF_I_LABEL || la->col != 0 || !ui->iw[a]) continue;
            for (int b = ly->first; b >= 0; b = ui->F.it[b].next)
                if (ui->F.it[b].type == UF_I_FIELD && ui->F.it[b].row == la->row)
                    mgf_label_set_buddy(ui->iw[a], ui->fw[ui->F.it[b].field]);
        }
    return box;
}

/* ---- The installed themes and languages ----------------------------------- */

static MgfUi *listing;                  /* theme_list / lang_list's callbacks fill it */

static void saw_theme(const char *codename, void *arg)
{
    (void)arg;
    MgfUi *ui = listing;
    struct theme th;
    if (ui->ntheme >= MAX_THEMES || theme_open(&th, codename) != 0) return;
    int k = ui->ntheme++;
    snprintf(ui->theme_codes[k], sizeof ui->theme_codes[k], "%s", codename);
    snprintf(ui->theme_names[k], sizeof ui->theme_names[k], "%s", theme_name(&th));
    for (; k > 0 && strcasecmp(ui->theme_names[k - 1], ui->theme_names[k]) > 0; k--) {
        char n[THEME_NAME_MAX], c[THEME_CODENAME_MAX];
        memcpy(n, ui->theme_names[k], sizeof n);
        memcpy(ui->theme_names[k], ui->theme_names[k - 1], sizeof n);
        memcpy(ui->theme_names[k - 1], n, sizeof n);
        memcpy(c, ui->theme_codes[k], sizeof c);
        memcpy(ui->theme_codes[k], ui->theme_codes[k - 1], sizeof c);
        memcpy(ui->theme_codes[k - 1], c, sizeof c);
    }
}

static void saw_lang(const char *code, const char *name, void *arg)
{
    (void)arg;
    MgfUi *ui = listing;
    if (ui->nlang >= MAX_LANGS) return;
    int k = ui->nlang++;
    snprintf(ui->lang_codes[k], sizeof ui->lang_codes[k], "%s", code);
    snprintf(ui->lang_names[k], sizeof ui->lang_names[k], "%s", name);
    for (; k > 0 && strcasecmp(ui->lang_names[k - 1], ui->lang_names[k]) > 0; k--) {
        char n[LANG_NAME_MAX], c[LANG_CODE_MAX];
        memcpy(n, ui->lang_names[k], sizeof n);
        memcpy(ui->lang_names[k], ui->lang_names[k - 1], sizeof n);
        memcpy(ui->lang_names[k - 1], n, sizeof n);
        memcpy(c, ui->lang_codes[k], sizeof c);
        memcpy(ui->lang_codes[k], ui->lang_codes[k - 1], sizeof c);
        memcpy(ui->lang_codes[k - 1], c, sizeof c);
    }
}

/* Give leptos=themes and leptos=languages combo boxes their items. */
static void fill_lists(MgfUi *ui)
{
    listing = ui;
    for (int i = 0; i < ui->F.nf; i++) {
        struct uf_field *f = &ui->F.f[i];
        if (!f->themes && !f->langs) continue;
        int n;
        if (f->themes) {
            if (!ui->ntheme) {
                theme_list(saw_theme, NULL);
                if (!ui->ntheme) {
                    snprintf(ui->theme_codes[0], sizeof ui->theme_codes[0], "light");
                    /* TRANSLATORS: the built-in theme's name. */
                    snprintf(ui->theme_names[0], sizeof ui->theme_names[0], "%s", _("Light"));
                    ui->ntheme = 1;
                }
            }
            n = ui->ntheme;
        } else {
            if (!ui->nlang) {
                lang_list(saw_lang, NULL);
                if (!ui->nlang) {
                    snprintf(ui->lang_codes[0], sizeof ui->lang_codes[0], "%s", LANG_DEFAULT);
                    snprintf(ui->lang_names[0], sizeof ui->lang_names[0], "English (US)");
                    ui->nlang = 1;
                }
            }
            n = ui->nlang;
        }
        if (ui->F.nopt + n > UF_MAX_OPTS) continue;     /* keep Designer's items */
        f->opt0 = ui->F.nopt;
        for (int k = 0; k < n; k++) {
            ui->F.optnode[ui->F.nopt] = NULL;
            ui->opt_en[ui->F.nopt] = ui->F.opt[ui->F.nopt] = f->themes ? ui->theme_names[k] : ui->lang_names[k];
            ui->F.nopt++;
        }
        f->nopt = n;
        f->value = 0;
    }
    listing = NULL;
}

/* ---- Translation ---------------------------------------------------------- */

/* The form's text in the user's language: its title, labels, group and
   tab titles, placeholders, items, buttons and preview samples, from its
   domain (dynamic `domain` on the top widget; else "forms", the system
   forms'). A pack's form (/apps/<pack>/...) finds its catalogs in the pack.
   A choice's value stays English (opt_en). */
static void translate(MgfUi *ui, const char *path)
{
    struct uf_form *F = &ui->F;
    for (int i = 0; i < F->nopt; i++) ui->opt_en[i] = F->opt[i];
    const char *domain = F->domain ? F->domain : "forms";
    if (F->domain && path && !strncmp(path, "/apps/", 6)) {
        const char *end = strchr(path + 6, '/');
        char dir[300];
        if (end && (size_t)(end - path) < sizeof dir - 8) {
            snprintf(dir, sizeof dir, "%.*s/locale", (int)(end - path), path);
            bindtextdomain(domain, dir);
        }
    }
#define T(s) ((s) = (s) && *(s) ? dgettext(domain, (s)) : (s))
    T(F->title);
    for (int i = 0; i < F->nf; i++) {
        T(F->f[i].label);
        T(F->f[i].placeholder);
    }
    for (int i = 0; i < F->nit; i++) {
        int t = F->it[i].type;
        if (t == UF_I_LABEL || t == UF_I_GROUP || t == UF_I_PREVIEW || t == UF_I_PAGE)
            T(F->it[i].text);
    }
    for (int i = 0; i < F->nopt; i++) T(F->opt[i]);
#undef T
    static const char *const std[][2] = {
        { "OK", N_("OK") }, { "Save", N_("Save") }, { "Yes", N_("Yes") },
        { "Cancel", N_("Cancel") }, { "Close", N_("Close") }, { "No", N_("No") },
    };
    for (size_t k = 0; k < sizeof std / sizeof std[0]; k++) {
        if (F->ok && !strcmp(F->ok, std[k][0])) F->ok = _(std[k][1]);
        if (F->cancel && !strcmp(F->cancel, std[k][0])) F->cancel = _(std[k][1]);
    }
}

/* ---- Loading -------------------------------------------------------------- */

static void ui_free(MgfWidget *w, void *data)
{
    (void)w;
    MgfUi *ui = data;
    for (int i = 0; i < UF_MAX_FIELDS; i++) {
        for (int k = 0; k < ui->list[i].nnames; k++) free(ui->list[i].names[k]);
        free(ui->list[i].names);
        free(ui->list[i].map);
    }
    for (int i = 0; i < UF_MAX_ITEMS; i++) free(ui->imgpath[i]);
    free(ui->buf);
    free(ui->arena);
    free(ui);
}

MgfUi *mgf_ui_load(MgfWidget *parent, const char *text)
{
    ui_err[0] = '\0';
    ui_err_line = 0;
    if (!parent || !text) { set_error("no form", 0); return NULL; }
    const char *s = text;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    int is_xml = *s == '<';
    MgfUi *ui = calloc(1, sizeof *ui);
    size_t len = 0;
    if (ui) ui->arena = malloc(UI_ARENA);
    if (ui && ui->arena) {
        if (is_xml) {
            len = strlen(text);
            if ((ui->buf = malloc(len + 1))) memcpy(ui->buf, text, len + 1);
        } else {
            ui->buf = read_all(text, UI_FILE_MAX, &len);
            if (!ui->buf) set_error(_("the file cannot be read"), 0);
        }
    }
    if (!ui || !ui->arena || !ui->buf) {
        if (!ui_err[0]) set_error("out of memory", 0);
        if (ui) { free(ui->buf); free(ui->arena); free(ui); }
        return NULL;
    }
    if (uf_load(&ui->F, ui->buf, len, ui->arena, UI_ARENA) < 0) {
        set_error(ui->F.err.msg, ui->F.err.line);
        free(ui->buf); free(ui->arena); free(ui);
        return NULL;
    }
    ui->pressed = -1;
    for (int i = 0; i < UF_MAX_FIELDS; i++) { ui->ref[i].ui = ui; ui->ref[i].i = i; }
    translate(ui, is_xml ? NULL : text);
    fill_lists(ui);

    mgf_busy++;                         /* nothing destroyed half-built */
    ui->root = build_layout(ui, ui->F.root, parent);
    mgf_busy--;
    if (!ui->root) {
        set_error("out of memory", 0);
        ui_free(NULL, ui);
        return NULL;
    }
    mgf_set_stretch(ui->root, 1);
    mgf_on(ui->root, MGF_DESTROYED, ui_free, ui);
    for (int i = 0; i < ui->F.nf; i++)          /* a search box with text filters now */
        if (ui->F.f[i].filters >= 0 && mgf_text(ui->fw[i])[0]) apply_filter(ui, i);
    ui_refresh(ui);
    return ui;
}

MgfWidget  *mgf_ui_root(MgfUi *ui)  { return ui ? ui->root : NULL; }
const char *mgf_ui_title(MgfUi *ui) { return ui ? ui->F.title : ""; }

MgfWidget *mgf_ui_widget(MgfUi *ui, const char *name)
{
    return ui && name ? mgf_find(ui->root, name) : NULL;
}

/* ---- Handlers by name ----------------------------------------------------- */

static size_t name_len(const char *s)          /* "clicked()" -> 7 */
{
    size_t n = 0;
    while (s[n] && s[n] != '(') n++;
    return n;
}

static const char *child_text(const struct xml_node *n, const char *name)
{
    const struct xml_node *c = xml_child(n, name);
    return c && c->text ? c->text : "";
}

static void dialog_accept(MgfWidget *w, void *data) { (void)w; mgf_dialog_done(data, 1); }
static void dialog_reject(MgfWidget *w, void *data) { (void)w; mgf_dialog_done(data, 0); }

int mgf_ui_connect(MgfUi *ui, const MgfUiHandler *handlers, void *data)
{
    if (!ui || !handlers) return 0;
    int n = 0;
    char wn[128];
    for (const MgfUiHandler *h = handlers; h->name; h++) {
        int sig = mgf_ui_split_handler(h->name, wn, sizeof wn);
        MgfWidget *w = sig > 0 ? mgf_find(ui->root, wn) : NULL;
        if (w && h->fn) { mgf_on(w, sig, h->fn, data); n++; }
    }
    /* Designer's signal/slot editor: a connection to a slot of the form's
       own (receiver: the top widget) calls the handler of that name. */
    const struct xml_node *cs = ui->F.xml ? xml_child(ui->F.xml, "connections") : NULL;
    for (const struct xml_node *c = cs ? xml_child(cs, "connection") : NULL; c;
         c = xml_next(c, "connection")) {
        const char *signal = child_text(c, "signal"), *slot = child_text(c, "slot");
        int sig = mgf_ui_signal(signal, name_len(signal));
        MgfWidget *w = sig > 0 ? mgf_find(ui->root, child_text(c, "sender")) : NULL;
        if (!w) continue;
        size_t sl = name_len(slot);
        for (const MgfUiHandler *h = handlers; h->name; h++)
            if (h->fn && strlen(h->name) == sl && !memcmp(h->name, slot, sl)) {
                mgf_on(w, sig, h->fn, data);
                n++;
                break;
            }
    }
    return n;
}

/* ---- A dialog of a form --------------------------------------------------- */

static void button_ends(MgfWidget *w, void *data)
{
    (void)w;
    struct uiref *r = data;
    r->ui->pressed = r->i;
    if (r->ui->dialog) mgf_dialog_done(r->ui->dialog, 1);
}

/* The size a dialog of the form wants: the form and its button row, within
   the screen (*scroll: taller than that, it scrolls). */
static void dialog_size(MgfUi *ui, MgfWidget *col, int offscreen, int *w, int *h, int *scroll)
{
    int sw = 1024, sh = 768;
    if (!offscreen) gfx_screen_size(&sw, &sh);
    mgf_size_hint(col, w, h);
    *h += (ui->F.ok || ui->F.cancel) ? field_h() + 12 : 0;
    *scroll = *h > sh - 60;
    if (*scroll) { *w += 16; *h = sh - 60; }
    *w = clampi(*w, 340, sw - 40);
}

MgfWidget *mgf_ui_dialog(MgfWidget *owner, const char *text, int flags, MgfUi **out)
{
    if (out) *out = NULL;
    /* The display opens a window at its size: measure the form first, built
       in a window that is never shown, then build it in the dialog. */
    MgfWidget *m = mgf_window_offscreen(1, 1);
    MgfWidget *mcol = m ? mgf_vbox(m) : NULL;
    MgfUi *ui = mcol ? mgf_ui_load(mcol, text) : NULL;
    if (!ui) {
        if (!m) set_error("out of memory", 0);
        if (m) mgf_close(m);
        return NULL;
    }
    int offscreen = owner && owner->win && owner->win->offscreen, w, h, scroll;
    dialog_size(ui, mcol, offscreen, &w, &h, &scroll);
    char *title = strdup(ui->F.title);
    mgf_close(m);

    MgfWidget *d = mgf_dialog_styled(owner, title ? title : "", w, h, flags & MGF_UI_MODAL ? MGF_MODAL : 0);
    free(title);
    if (!d) { set_error("cannot open a window", 0); return NULL; }
    MgfWidget *col = mgf_vbox(d);
    ui = col ? mgf_ui_load(col, text) : NULL;
    if (!ui) {
        mgf_close(d);
        return NULL;
    }
    ui->dialog = d;
    if (scroll) {
        MgfWidget *area = mgf_scrollarea(col);
        if (area) {
            mgf_scrollarea_set_widget(area, ui->root);
            mgf_set_stretch(area, 1);
        }
    }

    if (ui->F.ok || ui->F.cancel) {
        MgfWidget *row = mgf_hbox(col);
        if (row) {
            mgf_spacer(row);
            if (ui->F.ok) {
                MgfWidget *ok = mgf_button(row, ui->F.ok);
                mgf_button_set_default(ok, 1);
                mgf_set_name(ok, "ok");
                mgf_on(ok, MGF_CLICKED, dialog_accept, d);
            }
            if (ui->F.cancel) {
                MgfWidget *cancel = mgf_button(row, ui->F.cancel);
                mgf_button_set_cancel(cancel, 1);
                mgf_set_name(cancel, "cancel");
                mgf_on(cancel, MGF_CLICKED, dialog_reject, d);
            }
        }
    }
    for (int i = 0; i < ui->F.nf; i++)
        if (ui->F.f[i].kind == UF_BUTTON && (flags & MGF_UI_BUTTONS_END))
            mgf_on(ui->fw[i], MGF_CLICKED, button_ends, &ui->ref[i]);

    /* Designer's accept() / reject() connections (a button of the form's). */
    const struct xml_node *cs = ui->F.xml ? xml_child(ui->F.xml, "connections") : NULL;
    for (const struct xml_node *c = cs ? xml_child(cs, "connection") : NULL; c;
         c = xml_next(c, "connection")) {
        const char *signal = child_text(c, "signal"), *slot = child_text(c, "slot");
        int sig = mgf_ui_signal(signal, name_len(signal));
        MgfWidget *s = sig > 0 ? mgf_find(ui->root, child_text(c, "sender")) : NULL;
        if (s && !strcmp(slot, "accept()")) mgf_on(s, sig, dialog_accept, d);
        else if (s && !strcmp(slot, "reject()")) mgf_on(s, sig, dialog_reject, d);
    }

    MgfWidget *first = mgf_focus_next(d, NULL, 0);
    if (first) mgf_set_focus(first);
    if (out) *out = ui;
    return d;
}
