/*
 * uiform.c - read a Qt Designer .ui file into a form model (see uiform.h).
 *
 * A .ui file is a tree: the top <widget class="QDialog"> holds a <layout>,
 * whose <item>s each hold a <widget>, a nested <layout> or a <spacer>. A
 * widget's settings are <property name="..."> elements whose one child gives
 * the value: <string>, <number>, <bool>, <enum>, <set> or <rect>. Properties
 * added by hand in Designer ("dynamic" ones, like our "leptos") look the same
 * with stdset="0".
 *
 * Anything we do not support is an error that names the line, rather than
 * something silently missing from the dialog.
 */
#include "uiform.h"

static int fail(struct uf_form *f, int line, const char *a, const char *b, const char *c)
{
    if (f->err.msg[0])
        return -1;
    f->err.line = line;
    size_t o = 0;
    const char *parts[3] = { a, b, c };
    for (int i = 0; i < 3; i++)
        for (const char *s = parts[i]; s && *s && o < sizeof f->err.msg - 1; s++)
            f->err.msg[o++] = *s;
    f->err.msg[o] = '\0';
    return -1;
}

static int starts_with(const char *s, const char *p)
{
    while (*p) if (*s++ != *p++) return 0;
    return 1;
}

static int contains(const char *s, const char *needle)
{
    for (; *s; s++)
        if (starts_with(s, needle))
            return 1;
    return 0;
}

static int to_int(const char *s, int dflt)
{
    if (!s) return dflt;
    while (*s == ' ' || *s == '\n' || *s == '\t' || *s == '\r') s++;
    int neg = 0, v = 0, any = 0;
    if (*s == '-') { neg = 1; s++; } else if (*s == '+') s++;
    for (; *s >= '0' && *s <= '9'; s++, any = 1)
        v = v * 10 + (*s - '0');
    return any ? (neg ? -v : v) : dflt;
}

/* The <property name="name"> of widget/layout n, or NULL. */
static struct xml_node *prop_node(const struct xml_node *n, const char *name)
{
    for (struct xml_node *p = xml_child(n, "property"); p; p = xml_next(p, "property"))
        if (xml_eq(xml_attr(p, "name"), name))
            return p;
    return 0;
}

/* A property's value as text (the text of its one value element), or NULL. */
static const char *prop(const struct xml_node *n, const char *name)
{
    struct xml_node *p = prop_node(n, name);
    struct xml_node *v = p ? xml_child(p, 0) : 0;
    return v ? v->text : 0;
}

const char *uf_prop(const struct xml_node *n, const char *name) { return prop(n, name); }

int uf_fill(char *out, size_t cap, const char *tmpl, const char *const *kv)
{
    size_t o = 0;
    int full = 0;
    while (*tmpl) {
        const char *val = 0;
        size_t klen = 0;
        if (tmpl[0] == '{' && tmpl[1] == '{') {
            const char *e = tmpl + 2;
            while (*e && *e != '}' && *e != '{') e++;
            if (e[0] == '}' && e[1] == '}') {
                klen = (size_t)(e - tmpl - 2);
                for (int i = 0; kv && kv[i] && kv[i + 1]; i += 2) {
                    size_t n = 0;
                    while (kv[i][n] && n < klen && kv[i][n] == tmpl[2 + n]) n++;
                    if (n == klen && !kv[i][n]) { val = kv[i + 1]; break; }
                }
            }
        }
        if (val) {
            for (; *val; val++)
                if (o + 1 < cap) out[o++] = *val; else full = 1;
            tmpl += klen + 4;
        } else {
            if (o + 1 < cap) out[o++] = *tmpl; else full = 1;
            tmpl++;
        }
    }
    if (cap) out[o] = '\0';
    return full ? -1 : (int)o;
}

static int prop_bool(const struct xml_node *n, const char *name, int dflt)
{
    const char *v = prop(n, name);
    if (!v) return dflt;
    return xml_eq(v, "true") || xml_eq(v, "1");
}

/* The y, then x, of a widget's geometry, to order absolutely placed widgets. */
static int geom_key(const struct xml_node *w)
{
    struct xml_node *p = prop_node(w, "geometry");
    struct xml_node *r = p ? xml_child(p, "rect") : 0;
    if (!r) return 0;
    struct xml_node *x = xml_child(r, "x"), *y = xml_child(r, "y");
    return to_int(y ? y->text : 0, 0) * 4096 + to_int(x ? x->text : 0, 0);
}

static int valid_key(const char *s)
{
    if (!s || !*s) return 0;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') ||
              *s == '_' || *s == '-' || *s == '.'))
            return 0;
    return 1;
}

static int is_hex6(const char *s)
{
    int n = 0;
    for (; s[n]; n++)
        if (!((s[n] >= '0' && s[n] <= '9') || (s[n] >= 'a' && s[n] <= 'f') || (s[n] >= 'A' && s[n] <= 'F')))
            return 0;
    return n == 6;
}

/* The palette's colours when the form gives none: the system colour dialog's. */
static const char default_colors[] =
    "000000 404040 808080 B0B0B0 E0E0E0 FFFFFF 7A4B28 C08040 "
    "900000 E00000 FF6060 E07000 F0A000 F0E000 80C000 00A000 "
    "00C080 00C0C0 40A0E0 2050E0 000090 6030C0 A040E0 E040C0 "
    "F080B0 402010 204020 102040 301030 C0C080 80C0C0 C080C0";

/* Designer's minimumSize property: its width and height (0 if not set). */
static void min_size(const struct xml_node *w, int *mw, int *mh)
{
    struct xml_node *p = prop_node(w, "minimumSize");
    struct xml_node *s = p ? xml_child(p, "size") : 0;
    struct xml_node *a = s ? xml_child(s, "width") : 0, *b = s ? xml_child(s, "height") : 0;
    *mw = to_int(a ? a->text : 0, 0);
    *mh = to_int(b ? b->text : 0, 0);
}

/* Field references are resolved once the whole form is read: until then a
   widget keeps the text, here, and where to put the result. */
#define UF_MAX_REFS 32
static struct uf_ref {
    const char *text;           /* "name" or "r,g,b" */
    int kind;                   /* 'c': a colour source, 'f': a font source */
    int *out, *nout;            /* where the field indices go */
    /* kind 'l': one QListWidget (a label's or image's `list`, a search box's `filters`) */
    int line;
    const char *what;           /* for messages: "palette 'x'" */
} refs[UF_MAX_REFS];
static int nrefs;

static int add_ref(struct uf_form *f, const char *text, int kind, int *out, int *nout, int line)
{
    if (nrefs >= UF_MAX_REFS) return fail(f, line, "too many field references in one form", 0, 0);
    refs[nrefs].text = text; refs[nrefs].kind = kind;
    refs[nrefs].out = out; refs[nrefs].nout = nout; refs[nrefs].line = line;
    nrefs++;
    return 0;
}

static int field_named(const struct uf_form *f, const char *s, int n)
{
    for (int i = 0; i < f->nf; i++) {
        const char *nm = f->f[i].name;
        int k = 0;
        while (k < n && nm[k] == s[k]) k++;
        if (k == n && nm[k] == '\0') return i;
    }
    return -1;
}

static int resolve_refs(struct uf_form *f)
{
    for (int r = 0; r < nrefs; r++) {
        struct uf_ref *rf = &refs[r];
        int idx[4], n = 0;
        const char *s = rf->text;
        while (*s) {
            while (*s == ' ' || *s == ',') s++;
            const char *b = s;
            while (*s && *s != ' ' && *s != ',') s++;
            if (s == b) break;
            char nm[64];
            int len = (int)(s - b) < 63 ? (int)(s - b) : 63;
            for (int k = 0; k < len; k++) nm[k] = b[k];
            nm[len] = '\0';
            if (n == 4) return fail(f, rf->line, "too many field names in '", rf->text, "'");
            idx[n] = field_named(f, b, (int)(s - b));
            if (idx[n] < 0) return fail(f, rf->line, "there is no field named '", nm, "'");
            n++;
        }
        if (rf->kind == 'l') {
            if (n != 1 || f->f[idx[0]].kind != UF_LIST)
                return fail(f, rf->line, "'", rf->text, "' must name one QListWidget field");
            *rf->out = idx[0];
        } else if (rf->kind == 'f') {
            int k = n == 1 ? f->f[idx[0]].kind : -1;
            if (k != UF_FONT && k != UF_LIST)
                return fail(f, rf->line, "'", rf->text, "' must name one QFontComboBox or QListWidget field");
            *rf->out = idx[0];
        } else if (n == 1 && f->f[idx[0]].kind == UF_COLOR) {
            rf->out[0] = idx[0];
            *rf->nout = 1;
        } else if (n == 3) {
            for (int k = 0; k < 3; k++) {
                int kk = f->f[idx[k]].kind;
                if (kk != UF_INT && kk != UF_SLIDER)
                    return fail(f, rf->line, "'", rf->text, "': red, green and blue must be QSpinBox or QSlider fields");
                rf->out[k] = idx[k];
            }
            *rf->nout = 3;
        } else {
            return fail(f, rf->line, "'", rf->text,
                        "' must name one colour field, or three number fields (red,green,blue)");
        }
    }
    return 0;
}

static int new_item(struct uf_form *f, int line)
{
    if (f->nit >= UF_MAX_ITEMS) return fail(f, line, "too many widgets in one form", 0, 0);
    struct uf_item *it = &f->it[f->nit];
    it->type = UF_I_SPACER; it->field = -1; it->text = ""; it->layout = -1; it->name = "";
    it->row = it->col = 0; it->rowspan = it->colspan = 1; it->next = -1; it->line = line;
    it->w = it->h = 0; it->ncsrc = 0; it->fsrc = -1; it->fsize = 22;
    it->lsrc = -1; it->wrap = 0;
    return f->nit++;
}

static int new_layout(struct uf_form *f, int kind, int line)
{
    if (f->nlay >= UF_MAX_LAYOUTS) return fail(f, line, "too many layouts in one form", 0, 0);
    struct uf_layout *l = &f->lay[f->nlay];
    l->kind = kind; l->first = -1; l->rows = l->cols = 0; l->rowstretch = 0;
    return f->nlay++;
}

static int parse_layout(struct uf_form *f, const struct xml_node *ln);
static int build_absolute(struct uf_form *f, const struct xml_node *w);
static int parse_tabs(struct uf_form *f, const struct xml_node *w, int ii);
static void append(struct uf_form *f, int l, int ii);

/* A field widget (QLineEdit, QSpinBox, ...): add it to f->f. Returns its index. */
static int parse_field(struct uf_form *f, const struct xml_node *w, const char *cls)
{
    const char *name = xml_attr(w, "name");
    if (!valid_key(name))
        return fail(f, w->line, cls, " needs a name made of letters, digits, _ - . (it is the value's key)", 0);
    for (int i = 0; i < f->nf; i++)
        if (xml_eq(f->f[i].name, name))
            return fail(f, w->line, "two fields are named '", name, "'");
    if (f->nf >= UF_MAX_FIELDS) return fail(f, w->line, "too many fields in one form", 0, 0);

    struct uf_field *fd = &f->f[f->nf];
    fd->name = name; fd->label = name; fd->text = ""; fd->placeholder = ""; fd->filter = "*";
    fd->value = 0; fd->min = 0; fd->max = 99; fd->step = 1; fd->maxlen = 255; fd->password = 0;
    fd->opt0 = fd->nopt = 0; fd->line = w->line;
    fd->dir = 0; fd->rows = 0; fd->width = 0; fd->fill = -1; fd->colors = ""; fd->ncolors = 0; fd->columns = 8;
    fd->ntarget = 0; fd->novalue = 0; fd->isdefault = 0; fd->filters = -1; fd->themes = 0; fd->langs = 0;
    fd->vertical = 0;

    if (xml_eq(cls, "QLineEdit")) {
        const char *lk = prop(w, "leptos");
        fd->kind = !lk || !*lk ? UF_TEXT
                 : xml_eq(lk, "color") ? UF_COLOR : xml_eq(lk, "open") ? UF_OPEN
                 : xml_eq(lk, "save") ? UF_SAVE : xml_eq(lk, "folder") ? UF_FOLDER : -1;
        if (fd->kind < 0)
            return fail(f, w->line, "the 'leptos' property must be color, open, save or folder, not '", lk, "'");
        const char *t = prop(w, "text");
        fd->text = t ? t : "";
        const char *ph = prop(w, "placeholderText");
        fd->placeholder = ph ? ph : "";
        const char *flt = prop(w, "filter");
        if (flt && *flt) fd->filter = flt;
        int ml = to_int(prop(w, "maxLength"), 255);
        fd->maxlen = ml < 1 ? 1 : ml > 255 ? 255 : ml;
        const char *em = prop(w, "echoMode");
        fd->password = em && contains(em, "Password");
        if (fd->kind == UF_COLOR) {
            const char *s = fd->text;
            if (*s == '#') s++;
            if (*s && !is_hex6(s))
                return fail(f, w->line, "a colour field's text must be six hex digits (rrggbb), not '", fd->text, "'");
            fd->text = *s ? s : "000000";
        }
        const char *fl = prop(w, "filters");            /* dynamic: a search box for a list */
        if (fl && *fl) {
            if (fd->kind != UF_TEXT)
                return fail(f, w->line, "only a plain QLineEdit can have 'filters'", 0, 0);
            if (add_ref(f, fl, 'l', &fd->filters, 0, w->line) < 0) return -1;
        }
    } else if (xml_eq(cls, "QSpinBox")) {
        fd->kind = UF_INT;
        fd->min = to_int(prop(w, "minimum"), 0);
        fd->max = to_int(prop(w, "maximum"), 99);
        fd->step = to_int(prop(w, "singleStep"), 1);
        if (fd->step < 1) fd->step = 1;
        if (fd->min > fd->max)
            return fail(f, w->line, "QSpinBox '", name, "' has minimum > maximum");
        fd->value = to_int(prop(w, "value"), fd->min);
        if (fd->value < fd->min) fd->value = fd->min;
        if (fd->value > fd->max) fd->value = fd->max;
    } else if (xml_eq(cls, "QCheckBox")) {
        fd->kind = UF_BOOL;
        const char *t = prop(w, "text");
        if (t && *t) fd->label = t;
        fd->value = prop_bool(w, "checked", 0);
    } else if (xml_eq(cls, "QComboBox")) {
        fd->kind = UF_CHOICE;
        const char *lk = prop(w, "leptos");
        if (lk && *lk) {
            if (xml_eq(lk, "themes"))
                fd->themes = 1;         /* items come from /usr/share/theme */
            else if (xml_eq(lk, "languages"))
                fd->langs = 1;          /* items come from /usr/share/system/lang */
            else
                return fail(f, w->line, "on a QComboBox the 'leptos' property must be themes or languages, not '", lk, "'");
        }
        fd->opt0 = f->nopt;
        for (struct xml_node *it = xml_child(w, "item"); it; it = xml_next(it, "item")) {
            const char *t = prop(it, "text");
            if (f->nopt >= UF_MAX_OPTS) return fail(f, it->line, "too many combo box items", 0, 0);
            f->opt[f->nopt++] = t ? t : "";
        }
        fd->nopt = f->nopt - fd->opt0;
        if (!fd->nopt && !fd->themes && !fd->langs)
            return fail(f, w->line, "QComboBox '", name, "' has no items (add them in Designer: double-click it)");
        fd->value = to_int(prop(w, "currentIndex"), 0);
        if (fd->value < 0 || fd->value >= fd->nopt) fd->value = 0;
    } else if (xml_eq(cls, "QSlider")) {
        fd->kind = UF_SLIDER;
        const char *o = prop(w, "orientation");
        fd->vertical = o && contains(o, "Vertical");
        fd->min = to_int(prop(w, "minimum"), 0);
        fd->max = to_int(prop(w, "maximum"), 99);
        fd->step = to_int(prop(w, "singleStep"), 1);
        if (fd->step < 1) fd->step = 1;
        if (fd->min >= fd->max)
            return fail(f, w->line, "QSlider '", name, "' needs minimum < maximum");
        fd->value = to_int(prop(w, "value"), fd->min);
        if (fd->value < fd->min) fd->value = fd->min;
        if (fd->value > fd->max) fd->value = fd->max;
        const char *col = prop(w, "color");             /* dynamic: the track's colour */
        if (col && *col) {
            if (*col == '#') col++;
            if (!is_hex6(col))
                return fail(f, w->line, "a slider's 'color' must be six hex digits (rrggbb), not '", col, "'");
            int v = 0;
            for (int k = 0; k < 6; k++)
                v = v * 16 + (col[k] <= '9' ? col[k] - '0' : (col[k] | 32) - 'a' + 10);
            fd->fill = v;
        }
    } else if (xml_eq(cls, "QListWidget")) {
        fd->kind = UF_LIST;
        fd->opt0 = f->nopt;
        for (struct xml_node *it = xml_child(w, "item"); it; it = xml_next(it, "item")) {
            const char *t = prop(it, "text");
            if (f->nopt >= UF_MAX_OPTS) return fail(f, it->line, "too many list items", 0, 0);
            f->optnode[f->nopt] = it;                   /* its other properties: {key}s */
            f->opt[f->nopt++] = t ? t : "";
        }
        fd->nopt = f->nopt - fd->opt0;
        const char *d = prop(w, "dir");                 /* dynamic: list a folder's files */
        if (d && *d) {
            if (d[0] != '/')
                return fail(f, w->line, "a list's 'dir' must be an absolute path, not '", d, "'");
            if (fd->nopt)
                return fail(f, w->line, "QListWidget '", name, "' has both items and a 'dir': choose one");
            fd->dir = d;
        } else if (!fd->nopt) {
            return fail(f, w->line, "QListWidget '", name,
                        "' has no items (add them in Designer, or a dynamic 'dir' property)");
        }
        const char *flt = prop(w, "filter");
        if (flt && *flt) fd->filter = flt;
        fd->value = to_int(prop(w, "currentRow"), 0);
        if (fd->value < 0) fd->value = 0;
        int mw, mh;
        min_size(w, &mw, &mh);
        fd->rows = mh > 0 ? (mh - 4) / 20 : 0;
        if (mh > 0 && fd->rows < 2) fd->rows = 2;
        fd->width = mw;
    } else if (xml_eq(cls, "QFrame") || xml_eq(cls, "QWidget")) {   /* leptos=palette */
        fd->kind = UF_PALETTE;
        fd->novalue = 1;
        const char *cs = prop(w, "colors");
        fd->colors = cs && *cs ? cs : default_colors;
        for (const char *s = fd->colors; *s; ) {
            while (*s == ' ' || *s == ',' || *s == '\n' || *s == '\t' || *s == '\r') s++;
            if (!*s) break;
            int n = 0;
            while (s[n] && s[n] != ' ' && s[n] != ',' && s[n] != '\n' && s[n] != '\t' && s[n] != '\r') n++;
            int ok = n == 6;
            for (int k = 0; ok && k < 6; k++)
                ok = (s[k] >= '0' && s[k] <= '9') || ((s[k] | 32) >= 'a' && (s[k] | 32) <= 'f');
            if (!ok) return fail(f, w->line, "a palette's 'colors' must be rrggbb values separated by spaces", 0, 0);
            fd->ncolors++;
            s += n;
        }
        if (fd->ncolors < 1 || fd->ncolors > 64)
            return fail(f, w->line, "a palette needs 1 to 64 colours", 0, 0);
        fd->columns = to_int(prop(w, "columns"), 8);
        if (fd->columns < 1) fd->columns = 1;
        if (fd->columns > 16) fd->columns = 16;
        const char *tg = prop(w, "target");
        if (!tg || !*tg)
            return fail(f, w->line, "palette '", name,
                        "' needs a 'target': a colour field, or the red,green,blue number fields");
        if (add_ref(f, tg, 'c', fd->target, &fd->ntarget, w->line) < 0) return -1;
    } else if (xml_eq(cls, "QPushButton")) {
        fd->kind = UF_BUTTON;
        const char *t = prop(w, "text");
        fd->label = t && *t ? t : name;
        fd->isdefault = prop_bool(w, "default", 0);
    } else if (xml_eq(cls, "QRadioButton")) {
        fd->kind = UF_RADIO;
        const char *t = prop(w, "text");
        if (t && *t) fd->label = t;
        fd->value = prop_bool(w, "checked", 0);
    } else if (xml_eq(cls, "QPlainTextEdit") || xml_eq(cls, "QTextEdit")) {
        fd->kind = UF_MULTILINE;
        const char *t = prop(w, "plainText");
        fd->text = t ? t : "";
        const char *ph = prop(w, "placeholderText");
        fd->placeholder = ph ? ph : "";
        fd->maxlen = 0;                     /* no limit but the edit's */
        int mw, mh;
        min_size(w, &mw, &mh);
        fd->rows = mh > 0 ? mh / 20 : 0;
        fd->width = mw;
    } else if (xml_eq(cls, "QProgressBar")) {
        fd->kind = UF_PROGRESS;
        fd->min = to_int(prop(w, "minimum"), 0);
        fd->max = to_int(prop(w, "maximum"), 100);
        if (fd->min > fd->max)
            return fail(f, w->line, "QProgressBar '", name, "' has minimum > maximum");
        fd->value = to_int(prop(w, "value"), fd->min);
        if (fd->value < fd->min) fd->value = fd->min;
        if (fd->value > fd->max) fd->value = fd->max;
    } else {                                /* QFontComboBox */
        fd->kind = UF_FONT;
        const char *t = prop(w, "text");    /* a dynamic "text": a default font path */
        fd->text = t ? t : "";
        const char *flt = prop(w, "filter"); /* a dynamic "filter": which fonts (".ttf") */
        if (flt && *flt) fd->filter = flt;
    }
    return f->nf++;
}

/* Fill item `ii` from a <widget> element. Returns 0, 1 = no item (a button box), or -1. */
static int parse_widget(struct uf_form *f, const struct xml_node *w, int ii)
{
    const char *cls = xml_attr(w, "class");
    struct uf_item *it = &f->it[ii];
    if (!cls) return fail(f, w->line, "a widget without a class", 0, 0);
    const char *wn = xml_attr(w, "name");
    it->name = wn ? wn : "";

    const char *lk = prop(w, "leptos");
    if (lk && *lk && (xml_eq(cls, "QFrame") || xml_eq(cls, "QWidget") || xml_eq(cls, "QLabel"))) {
        if (xml_eq(lk, "palette") && !xml_eq(cls, "QLabel")) {
            int fi = parse_field(f, w, cls);
            if (fi < 0) return -1;
            it = &f->it[ii];
            it->type = UF_I_FIELD;
            it->field = fi;
            min_size(w, &it->w, &it->h);
            return 0;
        }
        if (xml_eq(lk, "image")) {                       /* a .bmp, maybe a list item's */
            it->type = UF_I_IMAGE;
            min_size(w, &it->w, &it->h);
            const char *fp = prop(w, "file");
            if (!fp || !*fp)
                return fail(f, w->line, "an image needs a 'file': a .bmp path (it may use {key}s)", 0, 0);
            it->text = fp;
            const char *ls = prop(w, "list");
            if (ls && *ls && add_ref(f, ls, 'l', &it->lsrc, 0, w->line) < 0) return -1;
            return 0;
        }
        if (!xml_eq(lk, "preview"))
            return fail(f, w->line, "on a ", cls, " the 'leptos' property must be palette, preview or image");
        it->type = UF_I_PREVIEW;
        min_size(w, &it->w, &it->h);
        const char *t = prop(w, xml_eq(cls, "QLabel") ? "text" : "sample");
        it->text = t ? t : "";
        it->fsize = to_int(prop(w, "size"), 22);
        if (it->fsize < 6) it->fsize = 6;
        if (it->fsize > 72) it->fsize = 72;
        const char *cr = prop(w, "color"), *fr = prop(w, "font");
        if ((!cr || !*cr) && (!fr || !*fr))
            return fail(f, w->line, "a preview needs a 'color' and/or a 'font' (the field names it shows)", 0, 0);
        if (cr && *cr && add_ref(f, cr, 'c', it->csrc, &it->ncsrc, w->line) < 0) return -1;
        if (fr && *fr && add_ref(f, fr, 'f', &it->fsrc, 0, w->line) < 0) return -1;
        return 0;
    }
    if (xml_eq(cls, "QLabel")) {
        const char *t = prop(w, "text");
        it->type = UF_I_LABEL;
        it->text = t ? t : "";
        it->wrap = prop_bool(w, "wordWrap", 0);
        min_size(w, &it->w, &it->h);
        const char *ls = prop(w, "list");               /* dynamic: show a list's item */
        if (ls && *ls && add_ref(f, ls, 'l', &it->lsrc, 0, w->line) < 0) return -1;
    } else if (xml_eq(cls, "QGroupBox") || xml_eq(cls, "QWidget") || xml_eq(cls, "QFrame")) {
        const char *t = xml_eq(cls, "QGroupBox") ? prop(w, "title") : 0;
        struct xml_node *ln = xml_child(w, "layout");
        int l = ln ? parse_layout(f, ln) : build_absolute(f, w);
        if (l < 0) return -1;
        f->it[ii].type = t ? UF_I_GROUP : UF_I_LAYOUT;
        f->it[ii].text = t ? t : "";
        f->it[ii].layout = l;
    } else if (xml_eq(cls, "QTabWidget")) {
        return parse_tabs(f, w, ii);
    } else if (xml_eq(cls, "Line")) {
        it->type = UF_I_LINE;
    } else if (xml_eq(cls, "QDialogButtonBox")) {
        const char *sb = prop(w, "standardButtons");
        if (sb) {
            /* No Ok, Save or Yes (only Close, say): no OK button; the form's
               QPushButtons are its actions. */
            f->ok = contains(sb, "Save") ? "Save" : contains(sb, "Yes") ? "Yes"
                  : contains(sb, "Ok") ? "OK" : 0;
            f->cancel = contains(sb, "Cancel") ? "Cancel" : contains(sb, "Close") ? "Close"
                      : contains(sb, "No") ? "No" : 0;
        }
        return 1;
    } else if (xml_eq(cls, "QLineEdit") || xml_eq(cls, "QSpinBox") || xml_eq(cls, "QCheckBox") ||
               xml_eq(cls, "QComboBox") || xml_eq(cls, "QFontComboBox") ||
               xml_eq(cls, "QSlider") || xml_eq(cls, "QListWidget") || xml_eq(cls, "QPushButton") ||
               xml_eq(cls, "QRadioButton") || xml_eq(cls, "QPlainTextEdit") ||
               xml_eq(cls, "QTextEdit") || xml_eq(cls, "QProgressBar")) {
        int fi = parse_field(f, w, cls);
        if (fi < 0) return -1;
        it = &f->it[ii];
        it->type = UF_I_FIELD;
        it->field = fi;
        min_size(w, &it->w, &it->h);
    } else {
        return fail(f, w->line, "unsupported widget ", cls,
                    " (supported: QLineEdit QSpinBox QCheckBox QRadioButton QComboBox QFontComboBox"
                    " QSlider QListWidget QPushButton QPlainTextEdit QTextEdit QProgressBar QLabel"
                    " QGroupBox QTabWidget Line QDialogButtonBox)");
    }
    return 0;
}

static void append(struct uf_form *f, int l, int ii)
{
    struct uf_item *it = &f->it[ii];
    struct uf_layout *ly = &f->lay[l];
    if (ly->first < 0) ly->first = ii;
    else {
        int k = ly->first;
        while (f->it[k].next >= 0) k = f->it[k].next;
        f->it[k].next = ii;
    }
    if (it->row + it->rowspan > ly->rows) ly->rows = it->row + it->rowspan;
    if (it->col + it->colspan > ly->cols) ly->cols = it->col + it->colspan;
}

static int parse_layout(struct uf_form *f, const struct xml_node *ln)
{
    const char *cls = xml_attr(ln, "class");
    int kind = xml_eq(cls, "QFormLayout") ? UF_L_FORM : xml_eq(cls, "QGridLayout") ? UF_L_GRID
             : xml_eq(cls, "QVBoxLayout") ? UF_L_VBOX : xml_eq(cls, "QHBoxLayout") ? UF_L_HBOX : -1;
    if (kind < 0)
        return fail(f, ln->line, "unsupported layout ", cls ? cls : "(none)",
                    " (supported: QFormLayout QGridLayout QVBoxLayout QHBoxLayout)");
    int l = new_layout(f, kind, ln->line);
    if (l < 0) return -1;
    if (kind == UF_L_GRID) f->lay[l].rowstretch = xml_attr(ln, "rowstretch");

    int seq = 0;
    for (struct xml_node *in = xml_child(ln, "item"); in; in = xml_next(in, "item")) {
        struct xml_node *c = xml_child(in, 0);
        if (!c) continue;
        int ii = new_item(f, in->line);
        if (ii < 0) return -1;
        int r;
        if (xml_eq(c->name, "widget")) r = parse_widget(f, c, ii);
        else if (xml_eq(c->name, "layout")) {
            int sub = parse_layout(f, c);
            if (sub < 0) return -1;
            f->it[ii].type = UF_I_LAYOUT;
            f->it[ii].layout = sub;
            r = 0;
        } else if (xml_eq(c->name, "spacer")) r = 0;     /* stays UF_I_SPACER */
        else return fail(f, c->line, "unexpected <", c->name, "> in a layout item");
        if (r < 0) return -1;
        if (r == 1) { f->nit--; continue; }             /* the button box: no item */

        struct uf_item *it = &f->it[ii];
        if (kind == UF_L_VBOX) { it->row = seq++; it->col = 0; }
        else if (kind == UF_L_HBOX) { it->row = 0; it->col = seq++; }
        else {
            it->row = to_int(xml_attr(in, "row"), seq);
            it->col = to_int(xml_attr(in, "column"), 0);
            it->rowspan = to_int(xml_attr(in, "rowspan"), 1);
            it->colspan = to_int(xml_attr(in, "colspan"), 1);
            if (it->row < 0 || it->col < 0 || it->rowspan < 1 || it->colspan < 1 ||
                it->row > 63 || it->col > 15 || it->rowspan > 64 - it->row ||
                it->colspan > 16 - it->col)
                return fail(f, in->line, "a layout item with a bad row/column", 0, 0);
            seq = it->row + 1;
        }
        append(f, l, ii);
    }

    /* A form layout: a label in column 0 names the field beside it. */
    if (kind == UF_L_FORM)
        for (int a = f->lay[l].first; a >= 0; a = f->it[a].next)
            if (f->it[a].type == UF_I_LABEL && f->it[a].col == 0)
                for (int b = f->lay[l].first; b >= 0; b = f->it[b].next)
                    if (f->it[b].type == UF_I_FIELD && f->it[b].row == f->it[a].row &&
                        f->f[f->it[b].field].kind != UF_BOOL &&
                        f->f[f->it[b].field].kind != UF_RADIO &&
                        f->f[f->it[b].field].kind != UF_PALETTE && *f->it[a].text)
                        f->f[f->it[b].field].label = f->it[a].text;
    return l;
}

/* A QTabWidget: its pages are its child widgets, each with a "title"
   attribute and its own layout. They go in a column layout of their own. */
static int parse_tabs(struct uf_form *f, const struct xml_node *w, int ii)
{
    int pages = new_layout(f, UF_L_VBOX, w->line);
    if (pages < 0) return -1;
    f->it[ii].type = UF_I_TABS;
    f->it[ii].layout = pages;
    f->it[ii].field = to_int(prop(w, "currentIndex"), 0);
    int seq = 0;
    for (struct xml_node *pg = xml_child(w, "widget"); pg; pg = xml_next(pg, "widget")) {
        const char *title = 0;
        for (struct xml_node *a = xml_child(pg, "attribute"); a; a = xml_next(a, "attribute"))
            if (xml_eq(xml_attr(a, "name"), "title")) {
                struct xml_node *v = xml_child(a, 0);
                title = v ? v->text : 0;
            }
        struct xml_node *ln = xml_child(pg, "layout");
        int l = ln ? parse_layout(f, ln) : build_absolute(f, pg);
        if (l < 0) return -1;
        int pi = new_item(f, pg->line);
        if (pi < 0) return -1;
        f->it[pi].type = UF_I_PAGE;
        f->it[pi].name = xml_attr(pg, "name") ? xml_attr(pg, "name") : "";
        f->it[pi].text = title ? title : "";
        f->it[pi].layout = l;
        f->it[pi].row = seq++;
        append(f, pages, pi);
    }
    if (!seq) return fail(f, w->line, "QTabWidget '", xml_attr(w, "name"), "' has no pages");
    if (f->it[ii].field < 0 || f->it[ii].field >= seq) f->it[ii].field = 0;
    return 0;
}

/* A container with no layout (Designer's absolute placement): stack its child
   widgets top to bottom, ordered by their geometry. */
static int build_absolute(struct uf_form *f, const struct xml_node *w)
{
    int l = new_layout(f, UF_L_VBOX, w->line);
    if (l < 0) return -1;
    const struct xml_node *kids[UF_MAX_ITEMS];
    int n = 0;
    for (struct xml_node *c = xml_child(w, "widget"); c && n < UF_MAX_ITEMS; c = xml_next(c, "widget"))
        kids[n++] = c;
    for (int i = 1; i < n; i++)             /* insertion sort by (y, x) */
        for (int j = i; j > 0 && geom_key(kids[j - 1]) > geom_key(kids[j]); j--) {
            const struct xml_node *t = kids[j]; kids[j] = kids[j - 1]; kids[j - 1] = t;
        }
    int seq = 0;
    for (int i = 0; i < n; i++) {
        int ii = new_item(f, kids[i]->line);
        if (ii < 0) return -1;
        int r = parse_widget(f, kids[i], ii);
        if (r < 0) return -1;
        if (r == 1) { f->nit--; continue; }
        f->it[ii].row = seq++;
        append(f, l, ii);
    }
    return l;
}

int uf_load(struct uf_form *f, char *buf, size_t len, void *arena, size_t arena_size)
{
    f->title = "Form"; f->ok = "OK"; f->cancel = "Cancel"; f->root = -1; f->xml = 0;
    f->nf = f->nit = f->nlay = f->nopt = 0;
    f->err.line = 0; f->err.msg[0] = '\0';
    nrefs = 0;

    struct xml_node *ui = xml_parse(buf, len, arena, arena_size, &f->err);
    if (!ui) return -1;
    if (!xml_eq(ui->name, "ui"))
        return fail(f, ui->line, "not a Qt Designer form: the root element is <", ui->name, ">, not <ui>");
    f->xml = ui;
    struct xml_node *top = xml_child(ui, "widget");
    if (!top) return fail(f, ui->line, "the form has no top <widget>", 0, 0);
    const char *cls = xml_attr(top, "class");
    if (!xml_eq(cls, "QDialog") && !xml_eq(cls, "QWidget"))
        return fail(f, top->line, "the top widget must be a QDialog or QWidget, not ", cls ? cls : "(none)", 0);
    const char *t = prop(top, "windowTitle");
    if (t && *t) f->title = t;
    const char *dom = prop(top, "domain");              /* dynamic: whose translations */
    f->domain = dom && *dom ? dom : 0;

    struct xml_node *ln = xml_child(top, "layout");
    f->root = ln ? parse_layout(f, ln) : build_absolute(f, top);
    if (f->root < 0) return -1;
    if (!f->nf) return fail(f, top->line, "the form has no fields to fill in", 0, 0);
    if (resolve_refs(f) < 0) return -1;

    /* The focus order: Designer's <tabstops> if given, then the rest in order. */
    int nt = 0, used[UF_MAX_FIELDS] = { 0 };
    struct xml_node *ts = xml_child(ui, "tabstops");
    for (struct xml_node *s = ts ? xml_child(ts, "tabstop") : 0; s; s = xml_next(s, "tabstop"))
        for (int i = 0; i < f->nf; i++)
            if (!used[i] && xml_eq(f->f[i].name, s->text)) { f->tab[nt++] = i; used[i] = 1; }
    for (int i = 0; i < f->nf; i++)
        if (!used[i]) f->tab[nt++] = i;
    return 0;
}
