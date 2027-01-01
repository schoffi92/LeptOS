#pragma once
#include <stddef.h>

/* The session's theme changed to `codename` (WIN_EVENT_LOOK): recolour
   NetSurf's toolbar, status bar and scrollbars and redraw them. See
   leptos_theme.c. */
void leptos_theme_relook(const char *codename);

/* Put our key handler in front of fbtk's in a writable text (the URL bar):
   Delete works, keys that type nothing insert nothing. See leptos_text.c. */
struct fbtk_widget_s;
void leptos_text_keys(struct fbtk_widget_s *w);

/* F6: put the keyboard in the URL bar, the caret at its end. */
void leptos_text_focus_url(void);

/* The character the key with nsfb code `code` typed last, in the session's
   keyboard layout: a code point, -1 for none (a dead key), or 0 when the
   surface does not know (fbtk's own US table then answers). See
   leptos_surface.c; used by the fbtk_keycode_to_ucs4 wrapper in
   leptos_text.c. */
int leptos_key_typed(int code);

/* The mouse buttons held now (bit 0: left), for a drag in the URL bar. */
int leptos_mouse_buttons(void);

/* The system clipboard's text (clip.h), for the URL bar: set n bytes of s;
   get into out (NUL-terminated), returning its length or -1 for no text.
   Here so leptos_text.c needs no native LeptOS headers. */
void leptos_clip_set(const char *s, size_t n);
int leptos_clip_get(char *out, size_t sz);
