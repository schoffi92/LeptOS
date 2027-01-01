/*
 * formdlg - the standard form dialog: shows a Qt Designer form (.ui).
 *
 *   formdlg <form.ui> <resfile> [values]
 *
 * The form is an MGF dialog (mgf_ui_dialog, lib/mgf/mgf_ui.c): the .ui is
 * read by uiform (lib/uiform.c: the subset LeptOS supports, see
 * docs/form_dialog.md) and built as MGF widgets, which lay it out, draw it
 * in the user's theme and take the keys and the mouse. Each field's widget
 * name is its key. A program can show the same form in its own window
 * with mgf_ui_load; this is the dialog for everyone else (gfx_form, Lua's
 * gfx.form, shell scripts).
 *
 * values (optional): a file of key=value lines. Its values replace the form's
 * defaults when the dialog opens, and on OK the form's keys are written back
 * (atomically: a temporary file renamed over it), keeping every other line of
 * the file. On OK every field is also written to <resfile> as key=value lines.
 * A line <field>.filter=<suffixes> (e.g. font.filter=.ttf) replaces that
 * field's `filter` for this showing: which files a folder list shows, or
 * which fonts a font field's dialog offers. It is never written back.
 *
 * Exit code: 0 OK, 1 Cancel, 2 the form could not be read (an error box says
 * why, with the line).
 *
 * A QPushButton in the form ends the dialog like OK, and its value in the
 * result is 1 (the others' 0): an app with several actions (App Manager:
 * Launch, Install, Remove) learns which one was chosen.
 *
 * The form's text is shown in the user's language: the translations of its
 * domain (the top widget's dynamic `domain`, else "forms"). formdlg's own
 * words (OK, Cancel, messages) are domain "formdlg".
 *
 * It is also the system's colour and font dialog (/usr/share/forms/
 * colorpick.ui, fontpick.ui): a colour or font field in a form runs it
 * again, nested.
 */
#include <stdio.h>
#include <string.h>
#include <libintl.h>
#include "gfx.h"
#include "mgf.h"

#define _(s) gettext(s)

static int bad_form(const char *path, const char *why, int line)
{
    char m[400];
    if (line > 0) snprintf(m, sizeof m, _("This form cannot be shown.\n%s, line %d:\n%s"), path, line, why);
    else snprintf(m, sizeof m, _("This form cannot be shown.\n%s:\n%s"), path, why);
    gfx_error(m);
    return 2;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: formdlg <form.ui> <resfile> [values]\n");
        return 2;
    }
    const char *uipath = argv[1], *resfile = argv[2];
    const char *values = argc > 3 && argv[3][0] ? argv[3] : NULL;
    textdomain("formdlg");
    mgf_init(argc, argv);

    MgfUi *ui;
    MgfWidget *dlg = mgf_ui_dialog(NULL, uipath, MGF_UI_BUTTONS_END | MGF_UI_MODAL, &ui);
    if (!dlg) {
        int line;
        const char *why = mgf_ui_error(&line);
        return bad_form(uipath, why, line);
    }
    if (values) mgf_ui_load_values(ui, values);     /* none yet: the defaults */

    int rc = 1;
    if (mgf_dialog_run(dlg) == 1) {
        static char out[64 * 1024];
        int n = mgf_ui_values(ui, out, sizeof out);
        FILE *fp = resfile[0] ? fopen(resfile, "wb") : NULL;
        if (fp) {
            fwrite(out, 1, n > 0 ? (size_t)n : 0, fp);
            fclose(fp);
        }
        if (values && mgf_ui_save_values(ui, values) < 0) {
            char m[600];
            snprintf(m, sizeof m, _("Could not save the settings to %s."), values);
            gfx_error(m);
        }
        rc = 0;
    }
    mgf_close(dlg);
    return rc;
}
