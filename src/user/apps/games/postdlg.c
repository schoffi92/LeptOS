/*
 * postdlg.c - the Games app's post-processing settings: the chain of
 * effects (docs/opengl.md, "Post-processing") every game's GL picture
 * goes through, or one game's own. applaunch hands it to the game as
 * LEPTOS_GL_POST; libgame keeps it (lgame_post, lgame_set_post).
 *
 * A preset to start from (libGL's lglPostPresets), then a row an effect:
 * a check box to use it, a slider for its value, the value. The preview
 * is a small scene drawn once into a GL context with no window, copied
 * out through the chain again at each change. Below it, the chain as
 * text, and whether libGL takes it.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <GL/gl.h>
#include <GL/glu.h>
#include <GL/lept.h>

#include "lgame.h"
#include "mgf.h"
#include "games.h"

#define N_(s) s

/* The preset names libGL gives, marked here so xgettext puts them in the
   catalogue; the combo box translates libGL's own with _(). */
__attribute__((unused)) static const char *const preset_names[] = {
    N_("off"), N_("retro CRT"), N_("soft glow"), N_("depth of field"),
    N_("fog"), N_("film"), N_("8-bit"),
};

#define MAX_EFFECTS 32
#define PREVIEW_W   240
#define PREVIEW_H   180

static const LGLposteffect *eff;
static int neff;
static const LGLpostpreset *presets;
static int npresets;

static struct {
    MgfWidget *on, *slider, *value;
    char extra[64];                     /* what came after a second ':' (fog's colour, dof's range) */
} rows[MAX_EFFECTS];

static MgfWidget *dlg, *preset, *own, *same, *effects_box, *chain_label, *preview;
static int loading;                     /* setting the controls ourselves: no "Custom" */

/* ---- the effects' controls ---------------------------------------------- */

/* A slider's steps for effect i: whole numbers for a whole effect, else
   hundredths, so every value with two decimals (the presets') is exact. */
static int slider_steps(int i)
{
    return (int)lrintf((eff[i].max - eff[i].min) * (eff[i].whole ? 1 : 100));
}

/* Effect i's value as its slider has it. */
static float effect_value(int i)
{
    int s = mgf_value(rows[i].slider);
    return eff[i].min + (eff[i].max - eff[i].min) * s / slider_steps(i);
}

/* Effect i's slider set to value v. */
static void set_effect_value(int i, float v)
{
    mgf_set_value(rows[i].slider,
                  (int)lrintf((v - eff[i].min) / (eff[i].max - eff[i].min) * slider_steps(i)));
}

/*
 * The chain the controls describe (written by Claude at the user's "do
 * it"): the ticked effects in eff[]'s order, comma-separated, each "name",
 * "name:v" or "name:v:extra" (v "%d" for a whole effect, else "%g" of it
 * rounded to two decimals). Each item is built on its own first, so one
 * that would not fit is left out whole and the chain stops there.
 */
static void build_chain(char *out, size_t size)
{
    size_t pos = 0;
    if (!size)
        return;
    out[0] = '\0';
    for (int i = 0; i < neff; i++) {
        if (!mgf_checked(rows[i].on))
            continue;
        char item[160], val[32] = "";
        if (eff[i].value) {
            float v = effect_value(i);
            if (eff[i].whole)
                snprintf(val, sizeof val, ":%d", (int)lrintf(v));
            else
                snprintf(val, sizeof val, ":%g", roundf(v * 100) / 100);
        }
        int n = snprintf(item, sizeof item, "%s%s%s%s%s", pos ? "," : "", eff[i].name, val,
                         rows[i].extra[0] ? ":" : "", rows[i].extra);
        if (n < 0 || (size_t)n >= sizeof item || pos + (size_t)n >= size)
            break;                      /* would not fit: stop at the last whole one */
        memcpy(out + pos, item, (size_t)n + 1);
        pos += (size_t)n;
    }
}

/* The controls set from a chain: an effect named is ticked, its slider at
   the value given (or its default), anything after a second ':' kept. An
   item libGL would not know is skipped (libGL refuses the whole chain, so
   the line below the preview says so). */
static void load_chain(const char *chain)
{
    loading = 1;
    for (int i = 0; i < neff; i++) {
        mgf_set_checked(rows[i].on, 0);
        if (rows[i].slider)
            set_effect_value(i, eff[i].def);
        rows[i].extra[0] = '\0';
    }
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", chain ? chain : "");
    for (char *item = strtok(buf, ","); item; item = strtok(NULL, ",")) {
        while (*item == ' ')
            item++;
        char *val = strchr(item, ':'), *extra = NULL;
        if (val) {
            *val++ = '\0';
            extra = strchr(val, ':');
            if (extra)
                *extra++ = '\0';
        }
        for (int i = 0; i < neff; i++) {
            if (strcmp(eff[i].name, item))
                continue;
            mgf_set_checked(rows[i].on, 1);
            if (val && eff[i].value)
                set_effect_value(i, strtof(val, NULL));
            if (extra)
                snprintf(rows[i].extra, sizeof rows[i].extra, "%s", extra);
        }
    }
    loading = 0;
}

/* ---- the preview -------------------------------------------------------- */

static LGLcontext *pv_ctx;
static uint32_t pv_xrgb[PREVIEW_W * PREVIEW_H];
static uint8_t pv_rgba[PREVIEW_W * PREVIEW_H * 4];

/* The scene, drawn once: a checker floor, two lit spheres and a lamp. The
   planes are chosen so the spheres sit at distance 0.6-0.64, where the
   presets' depth of field focuses (as gears' gears do). */
static int preview_scene(void)
{
    LGLcontext *was = lglGetCurrentContext();
    pv_ctx = lglCreateContext(PREVIEW_W, PREVIEW_H, LGL_DEPTH);
    if (!pv_ctx || lglMakeCurrent(pv_ctx) < 0)
        return -1;
    lglSetPost(pv_ctx, NULL);           /* not LEPTOS_GL_POST: the dialog's chain only */
    lglSetPostDepth(pv_ctx, 0.5f, 11);
    glClearColor(0.05f, 0.07f, 0.15f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    gluPerspective(45, (double)PREVIEW_W / PREVIEW_H, 0.5, 11);
    glMatrixMode(GL_MODELVIEW);
    gluLookAt(0, 2, 7, 0, 0.6, 0, 0, 1, 0);
    glEnable(GL_DEPTH_TEST);
    glBegin(GL_QUADS);
    for (int z = -2; z < 4; z++)
        for (int x = -5; x < 5; x++) {
            float k = ((x + z) & 1) ? 0.85f : 0.25f;
            glColor3f(k, k, k * 0.9f);
            glVertex3f(x, 0, z);
            glVertex3f(x, 0, z + 1);
            glVertex3f(x + 1, 0, z + 1);
            glVertex3f(x + 1, 0, z);
        }
    glEnd();
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
    float lp[4] = {3, 5, 4, 1}, spec[4] = {1, 1, 1, 1};
    glLightfv(GL_LIGHT0, GL_POSITION, lp);
    glMaterialfv(GL_FRONT, GL_SPECULAR, spec);
    glMaterialf(GL_FRONT, GL_SHININESS, 40);
    GLUquadric *q = gluNewQuadric();
    glColor3f(0.9f, 0.2f, 0.15f);
    glPushMatrix();
    glTranslatef(-1.3f, 1, 0);
    gluSphere(q, 1, 32, 24);
    glPopMatrix();
    glColor3f(0.2f, 0.5f, 1.0f);
    glPushMatrix();
    glTranslatef(1.4f, 0.7f, 0.5f);
    gluSphere(q, 0.7, 32, 24);
    glPopMatrix();
    glDisable(GL_LIGHTING);
    glColor3f(1, 1, 0.8f);
    glPushMatrix();
    glTranslatef(0.2f, 2.6f, -1.5f);
    gluSphere(q, 0.35, 16, 12);
    glPopMatrix();
    gluDeleteQuadric(q);
    glFinish();
    if (was)
        lglMakeCurrent(was);
    return 0;
}

/* The scene through chain (or as it is, if libGL refuses it). 0, or -1
   if refused. */
static int preview_update(const char *chain)
{
    if (!pv_ctx)
        return 0;
    int ok = lglSetPost(pv_ctx, chain);
    if (ok < 0)
        lglSetPost(pv_ctx, NULL);
    lglCopyToXRGB(pv_ctx, pv_xrgb, PREVIEW_W, PREVIEW_W, PREVIEW_H);
    for (int i = 0; i < PREVIEW_W * PREVIEW_H; i++) {
        uint32_t p = pv_xrgb[i];
        pv_rgba[4 * i] = (uint8_t)(p >> 16);
        pv_rgba[4 * i + 1] = (uint8_t)(p >> 8);
        pv_rgba[4 * i + 2] = (uint8_t)p;
        pv_rgba[4 * i + 3] = 255;
    }
    if (preview)
        mgf_update(preview);
    return ok;
}

static void preview_paint(MgfWidget *w, MgfPainter *p)
{
    (void)w;
    int pw = mgf_paint_width(p), ph = mgf_paint_height(p);
    int x = (pw - PREVIEW_W) / 2, y = (ph - PREVIEW_H) / 2;
    mgf_paint_rgba(p, x, y, PREVIEW_W, PREVIEW_H, pv_rgba, PREVIEW_W, PREVIEW_H);
}

static void preview_size(MgfWidget *w, int *width, int *height)
{
    (void)w;
    *width = PREVIEW_W;
    *height = PREVIEW_H;
}

static const MgfClass preview_class = {
    .name = "postpreview",
    .paint = preview_paint,
    .size_hint = preview_size,
};

/* ---- keeping it all in step --------------------------------------------- */

/* The value labels, the chain line, the preview; with `own`, whether the
   effects can be changed at all. */
static void refresh(void)
{
    char chain[1024], buf[1100];
    for (int i = 0; i < neff; i++) {
        if (!eff[i].value)
            continue;
        if (eff[i].whole)
            snprintf(buf, sizeof buf, "%d", (int)effect_value(i));
        else
            snprintf(buf, sizeof buf, "%.2f", effect_value(i));
        mgf_set_text(rows[i].value, buf);
        mgf_set_enabled(rows[i].slider, mgf_checked(rows[i].on));
    }
    build_chain(chain, sizeof chain);
    int taken = preview_update(chain) == 0;
    if (!chain[0])
        snprintf(buf, sizeof buf, "%s", _("No effects."));
    else
        snprintf(buf, sizeof buf, taken ? "%s" : _("%s (not taken: libGL refuses it)"), chain);
    mgf_set_text(chain_label, buf);
    if (own)
        mgf_set_enabled(effects_box, mgf_checked(own));
}

/* A control was changed by hand: the preset becomes "Custom" (the last). */
static void on_effect(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    if (!loading)
        mgf_combo_set_current(preset, npresets);
    refresh();
}

static void on_preset(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    int i = mgf_combo_current(preset);
    if (i >= 0 && i < npresets)
        load_chain(presets[i].chain);
    refresh();
}

static void on_own(MgfWidget *w, void *data)
{
    (void)w;
    (void)data;
    refresh();
}

/* The preset whose chain is this one, or "Custom". */
static void choose_preset(const char *chain)
{
    int i = 0;
    while (i < npresets && strcmp(presets[i].chain, chain))
        i++;
    loading = 1;
    mgf_combo_set_current(preset, i);
    loading = 0;
}

/* ---- the dialog --------------------------------------------------------- */

int post_dialog(MgfWidget *owner, const char *game, const char *title)
{
    eff = lglPostEffects(&neff);
    presets = lglPostPresets(&npresets);
    if (neff > MAX_EFFECTS)
        neff = MAX_EFFECTS;
    char chain[1024];
    int is_own = lgame_post(game, chain, sizeof chain) == 1;

    char heading[160];
    if (game)
        snprintf(heading, sizeof heading, _("Graphics effects: %s"), title);
    else
        snprintf(heading, sizeof heading, "%s", _("Graphics effects for all games"));
    dlg = mgf_dialog(owner, heading, 700, game ? 560 : 520);
    if (!dlg)
        return -1;
    own = same = NULL;
    preview = NULL;
    MgfWidget *top = mgf_vbox(dlg);
    if (game) {
        same = mgf_radio(top, _("The same as all games (Settings)"));
        own = mgf_radio(top, _("Its own effects:"));
        mgf_set_checked(is_own ? own : same, 1);
        mgf_on(own, MGF_CHANGED, on_own, NULL);
        mgf_on(same, MGF_CHANGED, on_own, NULL);
    } else {
        MgfWidget *note = mgf_label(top, _("Games drawn with OpenGL show their picture through these "
                                           "effects. A game may have its own instead (Graphics...)."));
        mgf_label_set_wrap(note, 2);
    }

    MgfWidget *row = mgf_hbox(top);
    mgf_set_stretch(row, 1);
    effects_box = mgf_vbox(row);
    mgf_set_margins(effects_box, 0);
    MgfWidget *form = mgf_form(effects_box);
    preset = mgf_combobox(form);
    for (int i = 0; i < npresets; i++)
        mgf_combo_add(preset, _(presets[i].name));
    mgf_combo_add(preset, _("Custom"));
    mgf_form_row(form, _("Preset:"), preset);
    MgfWidget *grid = mgf_grid(effects_box);
    mgf_grid_col_stretch(grid, 1, 1);
    for (int i = 0; i < neff; i++) {
        rows[i].on = mgf_checkbox(grid, eff[i].name, 0);
        mgf_grid_cell(rows[i].on, i, 0, 1, 1);
        rows[i].slider = NULL;
        rows[i].value = NULL;
        if (eff[i].value) {
            rows[i].slider = mgf_slider(grid, 0, slider_steps(i), 0, 0);
            mgf_grid_cell(rows[i].slider, i, 1, 1, 1);
            rows[i].value = mgf_label(grid, "");
            mgf_set_size_hint(rows[i].value, 44, -1);
            mgf_grid_cell(rows[i].value, i, 2, 1, 1);
            mgf_on(rows[i].slider, MGF_CHANGED, on_effect, NULL);
        }
        mgf_on(rows[i].on, MGF_CHANGED, on_effect, NULL);
    }

    MgfWidget *right = mgf_vbox(row);
    mgf_set_margins(right, 0);
    mgf_label(right, _("Preview:"));
    preview = mgf_widget_new(right, &preview_class);
    chain_label = mgf_label(right, "");
    mgf_label_set_wrap(chain_label, 4);
    mgf_set_size_hint(chain_label, PREVIEW_W, -1);
    mgf_spacer(right);

    mgf_dialog_buttons(dlg, top, MGF_OK | MGF_CANCEL);

    /* A game that follows the default shows the default's chain, greyed. */
    if (preview_scene() < 0)
        fprintf(stderr, "games: no GL context for the preview\n");
    load_chain(chain);
    choose_preset(chain);
    mgf_on(preset, MGF_CHANGED, on_preset, NULL);
    refresh();

    int ok = mgf_dialog_run(dlg);
    int result = 0;
    if (ok) {
        build_chain(chain, sizeof chain);
        if (game && !mgf_checked(own))
            result = lgame_set_post(game, NULL);
        else
            result = lgame_set_post(game, chain);
        if (result < 0)
            mgf_message(owner, "error", "ok", _("The settings could not be saved."));
    }
    mgf_close(dlg);
    if (pv_ctx)
        lglDestroyContext(pv_ctx);
    pv_ctx = NULL;
    preview = NULL;
    return ok && result == 0;
}
