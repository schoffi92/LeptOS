/*
 * patchbay - the patch window: which sound goes where (docs/sound.md, "The
 * patch window"). Every node of the audio graph is a box, every link a
 * cable; drag from an output to an input to link them, click a cable and
 * press Delete to take it away.
 *
 * What the user links here is remembered in $LOCALAPPDATA/soundlinks
 * (lib/audiopatch.h); the tray links it again when the programs come back.
 */

#include <errno.h>
#include <libintl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lsound.h"
#include "mgf.h"
#include "../../lib/audiopatch.h"
#include "canvas.h"

#define _(s) gettext(s)

#define REFRESH_MS 500

static MgfWidget *win, *canvas, *status;
static MgfMenuItem *item_remove;
static MgfMenu *cable_menu;
static struct audio_graph graph;
static int have_graph;
static char note[256];              /* what went wrong last; shown until the next action */

/* ---- The status line ----------------------------------------------------- */

static const struct audio_graph_node *node(uint32_t id)
{
    for (uint32_t i = 0; i < graph.nodes; i++)
        if (graph.node[i].id == id)
            return &graph.node[i];
    return NULL;
}

static void show_status(void)
{
    static struct audio_top top;
    char text[256];
    struct audio_graph_link l;
    const struct audio_graph_node *n = node(canvas_hovered(canvas));
    if (note[0]) {
        snprintf(text, sizeof text, "%s", note);
    } else if (!have_graph) {
        snprintf(text, sizeof text, "%s", _("The sound service does not answer."));
    } else if (n && lsound_top(&top) == 0 && top.rate) {
        /* TRANSLATORS: a program in the sound graph: its name, how many inputs
           and outputs, by how much it delays the sound, how many blocks of
           sound it was too late with. */
        snprintf(text, sizeof text, _("%s: %u in, %u out, delay %.1f ms, late %u times"), n->name, n->ins,
                 n->outs, n->delay * 1000.0 / top.rate, n->late);
    } else if (canvas_selected(canvas, &l) && node(l.from) && node(l.to)) {
        /* TRANSLATORS: a link: output number %u of a program to input number %u
           of another. */
        snprintf(text, sizeof text, _("%s, output %u, to %s, input %u"), node(l.from)->name, l.out,
                 node(l.to)->name, l.in);
    } else {
        snprintf(text, sizeof text, "%s", _("Drag from an output to an input to link them."));
    }
    mgf_statusbar_message(status, text);
}

/* mine: the user changed a link in this window just now. */
static void refresh(int mine)
{
    static struct audio_graph now;
    int ok = lsound_graph(&now) == 0;
    if (!ok)
        memset(&now, 0, sizeof now);
    /* The transport moves on all the time, and nobody sees it here. */
    memset(&now.transport, 0, sizeof now.transport);
    if (ok != have_graph || memcmp(&now, &graph, sizeof now) != 0) {
        have_graph = ok;
        graph = now;
        canvas_set_graph(canvas, &graph, mine);
    }
    show_status();
}

/* ---- The remembered links ------------------------------------------------ */

static int patch_path(char *path, size_t size, int make)
{
    const char *data = getenv("LOCALAPPDATA");
    char dir[512];
    if (data && data[0]) {
        snprintf(dir, sizeof dir, "%s", data);
    } else {
        struct passwd *pw = getpwuid(getuid());
        if (!pw || !pw->pw_dir)
            return -1;
        snprintf(dir, sizeof dir, "%s/.config", pw->pw_dir);
    }
    if (make)
        mkdir(dir, 0755);               /* it is there, mostly */
    return (size_t)snprintf(path, size, "%s/%s", dir, AUDIO_PATCH_FILE) < size ? 0 : -1;
}

static void patch_load(struct audio_patch *p)
{
    static char text[AUDIO_PATCH_TEXT];
    char path[600];
    size_t n = 0;
    FILE *f = patch_path(path, sizeof path, 0) == 0 ? fopen(path, "r") : NULL;
    if (f) {
        n = fread(text, 1, sizeof text, f);
        fclose(f);
    }
    audio_patch_read(p, text, n);
}

/* A new file, then the old one's name: never half a file. */
static int patch_save(const struct audio_patch *p)
{
    static char text[AUDIO_PATCH_TEXT];
    char path[600], temp[620];
    size_t n = audio_patch_write(p, text, sizeof text);
    if (patch_path(path, sizeof path, 1) != 0)
        return -1;
    snprintf(temp, sizeof temp, "%s.new", path);
    FILE *f = fopen(temp, "w");
    if (!f)
        return -1;
    int ok = fwrite(text, 1, n, f) == n;
    ok &= fclose(f) == 0;
    if (ok && rename(temp, path) == 0)
        return 0;
    unlink(temp);
    return -1;
}

/* ---- Changing links ------------------------------------------------------ */

static void explain(int error)
{
    switch (error) {
    case EPERM:
        snprintf(note, sizeof note, "%s",
                 _("Not allowed: only members of the group audio change links, and not those of other users."));
        break;
    case ELOOP:
        snprintf(note, sizeof note, "%s", _("That would be a loop: the sound would come back to where it started."));
        break;
    case ENOENT:
        snprintf(note, sizeof note, "%s", _("One of the two is gone."));
        break;
    default:
        snprintf(note, sizeof note, _("That did not work: %s"), strerror(error));
    }
}

/* Link or unlink, and remember it. -1: it did not work (and `note` says why). */
static int change(const struct audio_graph_link *l, int on)
{
    static struct audio_patch p;
    int r = on ? lsound_link(l->from, l->out, l->to, l->in) : lsound_unlink(l->from, l->out, l->to, l->in);
    if (r != 0 && !(on && errno == EEXIST)) {
        explain(errno);
        return -1;
    }
    refresh(1);
    patch_load(&p);
    if (have_graph && audio_patch_remember(&p, &graph, l->to, l->in) && patch_save(&p) != 0)
        snprintf(note, sizeof note, _("The link could not be remembered: %s"), strerror(errno));
    return 0;
}

static void on_link(MgfWidget *w, void *data)
{
    (void)data;
    struct audio_graph_link l = canvas_wanted(w);
    note[0] = 0;
    change(&l, 1);
    show_status();
}

static void on_select(MgfWidget *w, void *data)
{
    (void)data;
    struct audio_graph_link l;
    note[0] = 0;
    mgf_menu_item_set_enabled(item_remove, canvas_selected(w, &l));
    show_status();
}

static void on_hover(MgfWidget *w, void *data)
{
    (void)w, (void)data;
    show_status();
}

static void on_context(MgfWidget *w, void *data)
{
    (void)data;
    struct audio_graph_link l;
    int x, y;
    mgf_context_pos(w, &x, &y);
    if (canvas_selected(w, &l))
        mgf_menu_popup(cable_menu, w, x, y);
}

static void act_remove(MgfMenuItem *item, void *data)
{
    (void)item, (void)data;
    struct audio_graph_link l;
    if (!canvas_selected(canvas, &l))
        return;
    note[0] = 0;
    change(&l, 0);
    show_status();
}

/* ---- A link without the mouse -------------------------------------------- */

struct choice {
    uint32_t id;
    int port;                       /* -1: all of them */
};

/* One side's choices: each node as a whole, then each of its ports. */
static int fill(MgfWidget *combo, struct choice *c, int output)
{
    int n = 0;
    for (uint32_t i = 0; i < graph.nodes; i++) {
        const struct audio_graph_node *a = &graph.node[i];
        int ports = (int)(output ? a->outs : a->ins);
        for (int k = ports > 1 ? -1 : 0; k < ports; k++) {
            char text[64];
            if (k < 0)
                /* TRANSLATORS: all inputs, or all outputs, of the program %s. */
                snprintf(text, sizeof text, _("%s, all"), a->name);
            else
                snprintf(text, sizeof text, "%s, %d", a->name, k);
            mgf_combo_add(combo, text);
            c[n++] = (struct choice){ a->id, k };
        }
    }
    if (n)
        mgf_combo_set_current(combo, 0);
    return n;
}

static void act_add(MgfMenuItem *item, void *data)
{
    (void)item, (void)data;
    static struct choice from[AUDIO_NODES_MAX * (AUDIO_PORTS_MAX + 1)], to[AUDIO_NODES_MAX * (AUDIO_PORTS_MAX + 1)];
    note[0] = 0;
    MgfWidget *d = mgf_dialog(win, _("Add a Link"), 360, 150);
    if (!d)
        return;
    MgfWidget *col = mgf_vbox(d), *form = mgf_form(col);
    MgfWidget *a = mgf_combobox(form), *b = mgf_combobox(form);
    mgf_form_row(form, _("&From:"), a);
    mgf_form_row(form, _("&To:"), b);
    mgf_spacer(col);
    mgf_dialog_buttons(d, col, MGF_OK | MGF_CANCEL);
    int ok = fill(a, from, 1) > 0;
    ok &= fill(b, to, 0) > 0;
    mgf_set_focus(a);
    if (mgf_dialog_run(d) == 1 && ok) {
        struct choice f = from[mgf_combo_current(a)], t = to[mgf_combo_current(b)];
        const struct audio_graph_node *fn = node(f.id), *tn = node(t.id);
        /* All to all: first to first, second to second. One to all and all to
           one mean just that. */
        int outs = fn ? (int)fn->outs : 0, ins = tn ? (int)tn->ins : 0;
        int n = f.port < 0 && t.port < 0 ? (outs < ins ? outs : ins)
              : f.port < 0 ? outs : t.port < 0 ? ins : 1;
        if (!fn || !tn)
            explain(ENOENT);
        else
            for (int i = 0; i < n; i++) {
                struct audio_graph_link l = { f.id, (uint32_t)(f.port < 0 ? i : f.port), t.id,
                                              (uint32_t)(t.port < 0 ? i : t.port) };
                if (change(&l, 1) != 0)
                    break;
            }
    }
    mgf_close(d);
    show_status();
}

/* ---- The other menu items ------------------------------------------------ */

static void act_forget(MgfMenuItem *item, void *data)
{
    (void)item, (void)data;
    char path[600];
    if (mgf_message(win, "warning", "yesno",
                    _("Forget all links made here? Those that are there now stay until their programs end.")) != 0)
        return;
    note[0] = 0;
    if (patch_path(path, sizeof path, 0) == 0 && unlink(path) != 0 && errno != ENOENT)
        snprintf(note, sizeof note, _("That did not work: %s"), strerror(errno));
    show_status();
}

static void act_arrange(MgfMenuItem *item, void *data)
{
    (void)item, (void)data;
    canvas_arrange(canvas);
}

static void act_close(MgfMenuItem *item, void *data)
{
    (void)item, (void)data;
    mgf_quit(0);
}

static void on_timer(void *data)
{
    (void)data;
    refresh(0);
}

int main(int argc, char **argv)
{
    textdomain("patchbay");
    mgf_init(argc, argv);
    win = mgf_window(_("Sound Links"), 700, 420, MGF_RESIZABLE);
    if (!win) {
        fprintf(stderr, "patchbay: cannot open a window\n");
        return 1;
    }
    MgfWidget *col = mgf_vbox(win), *bar = mgf_menubar(win), *area = mgf_scrollarea(col);
    mgf_set_margins(col, 0);
    mgf_set_stretch(area, 1);
    canvas = canvas_new(win);
    mgf_scrollarea_set_widget(area, canvas);
    status = mgf_statusbar(win);

    MgfMenu *links = mgf_menu_new();
    mgf_menu_add(links, _("&Add..."), "Ctrl+L", act_add, NULL);
    item_remove = mgf_menu_add(links, _("&Remove"), "Del", act_remove, NULL);
    mgf_menu_item_set_enabled(item_remove, 0);
    mgf_menu_add_separator(links);
    mgf_menu_add(links, _("&Forget Remembered Links..."), NULL, act_forget, NULL);
    mgf_menu_add_separator(links);
    mgf_menu_add(links, _("&Close"), "Ctrl+Q", act_close, NULL);
    mgf_menubar_add(bar, _("&Links"), links);
    MgfMenu *view = mgf_menu_new();
    mgf_menu_add(view, _("&Arrange"), NULL, act_arrange, NULL);
    mgf_menubar_add(bar, _("&View"), view);
    cable_menu = mgf_menu_new();
    mgf_menu_add(cable_menu, _("&Remove"), NULL, act_remove, NULL);

    mgf_on(canvas, CANVAS_LINK, on_link, NULL);
    mgf_on(canvas, CANVAS_HOVER, on_hover, NULL);
    mgf_on(canvas, MGF_CHANGED, on_select, NULL);
    mgf_on(canvas, MGF_CONTEXT, on_context, NULL);
    mgf_set_focus(canvas);
    refresh(0);
    mgf_timer(REFRESH_MS, 1, on_timer, NULL);
    return mgf_run();
}
