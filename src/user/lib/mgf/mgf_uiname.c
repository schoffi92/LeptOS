/*
 * mgf_uiname.c - handlers by name: Qt's signal names, and the
 * on_<widget>_<signal> names a program gives its handlers (mgf_ui_connect).
 */
#include <string.h>
#include "mgf_internal.h"

/* Qt's signals as MGF's. A form's widgets are Qt's, so a program says
   what Designer shows it: a check box's toggled, a slider's valueChanged. */
static const struct { const char *qt; int signal; } signals[] = {
    { "clicked",              MGF_CLICKED },
    { "changed",              MGF_CHANGED },
    { "toggled",              MGF_CHANGED },
    { "stateChanged",         MGF_CHANGED },
    { "valueChanged",         MGF_CHANGED },
    { "textChanged",          MGF_CHANGED },
    { "textEdited",           MGF_CHANGED },
    { "currentIndexChanged",  MGF_CHANGED },
    { "currentTextChanged",   MGF_CHANGED },
    { "currentRowChanged",    MGF_CHANGED },
    { "itemSelectionChanged", MGF_CHANGED },
    { "currentChanged",       MGF_CHANGED },
    { "activated",            MGF_ACTIVATED },
    { "returnPressed",        MGF_ACTIVATED },
    { "itemActivated",        MGF_ACTIVATED },
    { "itemDoubleClicked",    MGF_ACTIVATED },
    { "focusIn",              MGF_FOCUS_IN },
    { "focusOut",             MGF_FOCUS_OUT },
};

int mgf_ui_signal(const char *name, size_t length)
{
    if (!name) return -1;
    for (size_t k = 0; k < sizeof signals / sizeof signals[0]; k++)
        if (strlen(signals[k].qt) == length && !memcmp(signals[k].qt, name, length))
            return signals[k].signal;
    return -1;
}

/*
 * Co-op piece (MGF W6): mgf_ui_split_handler, written by Claude at
 * Istvan's request ("do the rest of this phase").
 *
 * A handler's name is "on_", the widget's objectName, "_", then a signal
 * name from the table above: on_save_clicked, on_font_size_valueChanged.
 * Split it: copy the widget's name into `widget` (with its '\0'; it must
 * fit in `size` bytes) and return the signal (mgf_ui_signal). Return -1,
 * leaving `widget` as it may, if
 *   - the name does not start with "on_",
 *   - there is no '_' after that (no signal),
 *   - the widget's name is empty ("on__clicked"),
 *   - the signal is not one mgf_ui_signal knows ("on_save_pressed"),
 *   - the widget's name does not fit.
 *
 * Mind: a widget's name may hold '_' itself (font_size), a signal's never
 * does. So which '_' ends the widget's name?
 *
 *   mgf_ui_split_handler("on_font_size_valueChanged", w, 64) == MGF_CHANGED, w = "font_size"
 *   mgf_ui_split_handler("on_ok_clicked", w, 3) == MGF_CLICKED, w = "ok"   (3 bytes: fits)
 *   mgf_ui_split_handler("on_ok_clicked", w, 2) == -1                     (does not fit)
 */
int mgf_ui_split_handler(const char *handler, char *widget, size_t size)
{
    if (!handler || !widget || strncmp(handler, "on_", 3) != 0) return -1;
    const char *name = handler + 3;
    const char *sep = strrchr(name, '_');           /* signals have no '_': the last one */
    if (!sep || sep == name) return -1;             /* no signal, or no widget name */
    int signal = mgf_ui_signal(sep + 1, strlen(sep + 1));
    size_t n = (size_t)(sep - name);
    if (signal < 0 || n + 1 > size) return -1;
    memcpy(widget, name, n);
    widget[n] = '\0';
    return signal;
}
