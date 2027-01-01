/*
 * mgf_dialog.c - modal dialogs in the program itself, and the system's
 * dialogs (libgfx's file, message and input dialogs: other programs).
 *
 * mgf_dialog_run runs the main loop again, inside the call, until the
 * dialog is done; meanwhile mgf_window.c drops the mouse and the keys of
 * every other window (a press there brings the dialog forward).
 */
#include "mgf_internal.h"
#include <libintl.h>

#define MODAL_MAX 8
static struct mgf_window *modal[MODAL_MAX];
static int nmodal;

struct mgf_window *mgf_modal_window(void) { return nmodal ? modal[nmodal - 1] : NULL; }

/* The close box: while it runs, the same as done(0). */
static void dialog_close(MgfWidget *w, void *data)
{
    (void)data;
    struct mgf_window *win = w->win;
    if (!win->modal_running) return;            /* not running: it just closes */
    mgf_cancel(w);
    mgf_dialog_done(w, 0);
}

MgfWidget *mgf_dialog_styled(MgfWidget *owner, const char *title, int width, int height, int flags)
{
    MgfWidget *d;
    if (owner && owner->win && owner->win->offscreen) {     /* the tests' kind */
        d = mgf_window_offscreen(width, height);
        if (d) mgf_set_text(d, title);
    } else {
        d = mgf_window(title, width, height, MGF_DIALOG | flags);
    }
    if (!d) return NULL;
    d->win->dialog_owner = owner && owner->win ? owner->win->root : NULL;
    mgf_on(d, MGF_CLOSE, dialog_close, NULL);
    return d;
}

MgfWidget *mgf_dialog(MgfWidget *owner, const char *title, int width, int height)
{
    return mgf_dialog_styled(owner, title, width, height, 0);
}

struct gone { int yes, result; };

static void note_gone(MgfWidget *w, void *data)
{
    struct gone *g = data;
    g->yes = 1;
    g->result = w->win->modal_result;
}

/* A dialog closed (mgf_close) while it runs is done: the same as Cancel,
   unless it was done already. */
void mgf_dialog_forget(MgfWidget *root)
{
    struct mgf_window *win = root->win;
    if (win->modal_running && !win->modal_done) mgf_dialog_done(root, 0);
}

int mgf_dialog_run(MgfWidget *d)
{
    if (!d || !d->win || d->win->modal_running || nmodal == MODAL_MAX) return -1;
    if (d->win->root->state & MGF_S_DOOMED) return -1;      /* closed already */
    struct mgf_window *win = d->win;
    MgfWidget *root = win->root;
    struct gone gone = { 0, 0 };
    mgf_on(root, MGF_DESTROYED, note_gone, &gone);
    mgf_popups_close_all();
    modal[nmodal++] = win;
    win->modal_running = 1;
    win->modal_done = 0;
    win->modal_result = 0;
    if (!win->offscreen && win->open) gfx_request_focus(&win->gw);
    while (!gone.yes && !win->modal_done)
        if (mgf_process(-1)) break;             /* the program is quitting */
    /* Take it off the stack, wherever it is (a dialog may end under one
       opened from it). */
    for (int i = 0; i < nmodal; i++)
        if (modal[i] == win) {
            for (int k = i; k + 1 < nmodal; k++) modal[k] = modal[k + 1];
            nmodal--;
            break;
        }
    if (gone.yes) return gone.result;
    mgf_off(root, MGF_DESTROYED, note_gone, &gone);
    win->modal_running = 0;
    if (win->dialog_owner && !win->dialog_owner->win->offscreen && win->dialog_owner->win->open)
        gfx_request_focus(&win->dialog_owner->win->gw);
    return win->modal_result;
}

void mgf_dialog_done(MgfWidget *d, int result)
{
    if (!d || !d->win) return;
    d->win->modal_result = result;
    d->win->modal_done = 1;
}

static void ok_clicked(MgfWidget *b, void *data) { (void)b; mgf_dialog_done(data, 1); }
static void cancel_clicked(MgfWidget *b, void *data) { (void)b; mgf_dialog_done(data, 0); }

MgfWidget *mgf_dialog_buttons(MgfWidget *d, MgfWidget *parent, int which)
{
    if (!d || !parent) return NULL;
    MgfWidget *row = mgf_hbox(parent);
    if (!row) return NULL;
    mgf_spacer(row);
    MgfWidget *root = d->win->root;
    if (which & MGF_OK) {
        MgfWidget *ok = mgf_button(row, dgettext("formdlg", "OK"));    /* MGF's words: formdlg's */
        mgf_button_set_default(ok, 1);
        mgf_on(ok, MGF_CLICKED, ok_clicked, root);
    }
    if (which & MGF_CANCEL) {
        MgfWidget *cancel = mgf_button(row, dgettext("formdlg", "Cancel"));
        mgf_button_set_cancel(cancel, 1);
        mgf_on(cancel, MGF_CLICKED, cancel_clicked, root);
    }
    return row;
}

/* ---- The system's dialogs -------------------------------------------------- */

/* Each one is another program; the call waits for its answer. The window
   asking is painted first, so it is not left half drawn behind it. */
static void before(MgfWidget *window)
{
    if (window && window->win) mgf_repaint(window->win->root);
    mgf_popups_close_all();
}

int mgf_open_file(MgfWidget *window, const char *filter, const char *startdir, char *out,
                  size_t size)
{
    before(window);
    return gfx_open_file(filter, startdir, out, size);
}

int mgf_save_file(MgfWidget *window, const char *filter, const char *startdir, char *out,
                  size_t size)
{
    before(window);
    return gfx_save_file(filter, startdir, out, size);
}

int mgf_pick_folder(MgfWidget *window, const char *startdir, char *out, size_t size)
{
    before(window);
    return gfx_pick_folder(startdir, out, size);
}

int mgf_message(MgfWidget *window, const char *level, const char *buttons, const char *text)
{
    before(window);
    return gfx_message(level ? level : "info", buttons ? buttons : "ok", text ? text : "");
}

int mgf_input(MgfWidget *window, const char *prompt, const char *initial, char *out, size_t size)
{
    before(window);
    return gfx_input(prompt, initial, out, size);
}

int mgf_pick_color(MgfWidget *window, uint32_t rgb, uint32_t *out)
{
    before(window);
    return gfx_pick_color(rgb, out);
}

int mgf_pick_font(MgfWidget *window, const char *filter, char *out, size_t size)
{
    before(window);
    return gfx_pick_font_src_filter(filter, out, size);
}
