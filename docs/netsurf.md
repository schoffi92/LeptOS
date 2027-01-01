# NetSurf, the graphical web browser

`netsurf` is the [NetSurf](https://www.netsurf-browser.org/) browser,
version 3.11, in its own LeptOS window. It lays out HTML and CSS
(including flexbox), shows images, and draws text with real fonts. It
speaks http and https (through libcurl over Mbed TLS) and reads local
files. It runs no JavaScript.

It is an application pack, `netsurf.lapp`, installed at `/apps/netsurf`.
Like any pack, it can be removed with `pkg remove netsurf`. You can open
it in these ways:

- From the desktop: the **NetSurf** icon (`applaunch netsurf`) opens it on
  its welcome page.
- From a shell: run `netsurf`, which is found by name like any pack's
  program.
- From another program: `applaunch netsurf <url>` opens NetSurf in its
  own window on that page.

```
netsurf                                 # the welcome page
netsurf https://example.com/            # that page
netsurf file:///usr/share/doc/page.html # a local file
netsurf -v https://example.com/         # the same, logging to stderr
```

Always give a URL after `-v`. Without one, NetSurf's option parsing
takes the next word for itself.

## Keys and mouse

| Input | What |
|---|---|
| PgUp, PgDn | scroll a screen |
| Up, Down, Left, Right | scroll 100 pixels (or move the caret in a text field) |
| Ctrl-Left, Ctrl-Right | to the left / right edge of the page |
| Ctrl-`=`, Ctrl-`-`, Ctrl-`0` | zoom in, zoom out, back to 100% |
| Ctrl-Z, Ctrl-Shift-Z / Ctrl-Y | undo / redo in a text field |
| F6, or a click on the URL bar | go to the URL bar, its address selected: type the new one |
| Delete | erase the character after the caret, or what is selected |
| Shift with the arrows, Home, End; a drag; a double click | in the URL bar: select (a double click: a word) |
| Ctrl-A, Ctrl-C, Ctrl-X, Ctrl-V | in the URL bar: select all, copy, cut, paste |
| left button | follow a link, press a toolbar button, put the caret in a field |
| wheel | scroll |

The toolbar has back, history, forward, stop, reload, the URL bar and the
throbber. To go to a page, click the URL bar (or press F6), type the
address and press Enter.

## What it supports

| | |
|---|---|
| Images | PNG (libpng), JPEG (IJG libjpeg), GIF (animated too), BMP, ICO, and WebP still images (libwebp; an animated WebP is not drawn). No SVG or JPEG XL. A `.webp` opened as a file on its own is taken for HTML (the framebuffer front end names local files by a fixed list of extensions); in a page, and over HTTP, NetSurf recognises it |
| Fonts | FreeType renders DejaVu from `/usr/share/font`: Sans and Sans Bold, Serif in four styles, Sans Mono. A style with no file uses its family's plain face: sans italic → Sans, mono bold → Sans Mono. `cursive` and `fantasy` use Sans |
| Network | http, https (TLS 1.2/1.3, the system CA bundle), gzip and deflate responses, cookies, redirects |
| Not here | JavaScript, downloads to disk, printing, multiple windows or tabs |

## Files

| Path | What |
|---|---|
| `/apps/netsurf/bin/netsurf` | the program |
| `/apps/netsurf/share/netsurf/` | its resources: Messages, the CSS files (default, quirks, internal, adblock), the welcome, credits and licence pages, icons |
| `~/.netsurf/` | searched first for resources, so a `Choices` file there overrides the defaults |

The resource search path is `~/.netsurf/`, then `$NETSURFRES`, then the
pack's `share/netsurf/`.

**Language.** In each of those directories NetSurf looks first in a
subdirectory named after the language in `LANG` (`de_DE`, then `de`),
which applaunch sets to the user's (Appearance). The pack has
`share/netsurf/de/` and `fr/`: German and French Messages, made from
upstream's `resources/FatMessages` by `split-messages` with English for
the few messages a language lacks, and the German welcome page. NetSurf
has no Hungarian upstream, so in Hungarian it stays English.

## How it is built

NetSurf's core (content handlers, layout, fetchers) and its framebuffer
frontend come from `third_party/netsurf/netsurf`. They are compiled
unmodified into one archive, using upstream's own source list for the
"framebuffer" target. The frontend draws through libnsfb, NetSurf's
framebuffer library. libnsfb picks a *surface* (SDL, X11, VNC, ...) to
draw on, and LeptOS adds one of its own,
`src/user/apps/netsurf/leptos_surface.c`. It does two jobs:

- It creates a LeptOS window and plots straight into its pixels.
- It turns window events (keys, mouse, resize, close) into nsfb events.

Each surface registers itself from a C constructor. libnsfb always
uses the surface registered **last**, and constructors run in link
order. The one other surface linked in is RAM, which NetSurf needs to
hold decoded images as bitmaps. So `src/user/apps/netsurf/app.mk` puts `ram.o`
first on the link line (`APP_FIRST_netsurf`), ahead of the app's objects.
It also links `ram.o` as an object file, not from the archive: nothing
calls into it by name, so the linker would drop it from an archive.

Libraries, all in `third_party/` (see its README for versions and
checksums):

| Library | For |
|---|---|
| libwapcaplet, libparserutils, libhubbub, libdom, libcss | strings, the HTML5 parser, the DOM, CSS |
| libnsutils, libnspsl, libutf8proc | utilities, the public suffix list (cookies), Unicode |
| libnsgif, libnsbmp, libpng, libjpeg | images |
| FreeType (`/lib/libfreetype.so`) | text |
| libwebp (`/lib/libwebp.so`) | WebP images |
| libcurl, Mbed TLS, zlib | fetching |

These checks run at boot (from `/apps/tests`): `nslibtest` for NetSurf's
libraries, `imgtest` for the image decoders, `fttest` for FreeType, and
`libcurltest` for fetching. `imgtest` decodes the libjpeg and libpng test
images and compares the result with their reference output.

The toolbar, status bar and scrollbars take the user's theme. The
frontend's toolkit (fbtk) uses fixed colours from `fbtk.h`, so
`src/user/apps/netsurf/leptos_theme.c` wraps each `fbtk_create_*` call
that takes colours (`ld --wrap`, set in `src/user/apps/netsurf/app.mk`) and swaps
those four colours for the theme's. The NetSurf sources stay unmodified.
When the theme changes while NetSurf runs (`WIN_EVENT_LOOK`, which
`leptos_surface.c` passes on), `leptos_theme_relook()` walks fbtk's
widget tree from its root and swaps each widget's colours from the old
theme's to the new one's. That reads fbtk's own widget struct
(`fbtk/widget.h`, included unchanged), so `leptos_theme.o` is built with
NetSurf's include paths.

The URL bar is fbtk's writable text (`fbtk/text.c`). It has no Delete
and no selection, moves and deletes a byte at a time, and inserts any key
it has no case for as a character: a key that types nothing (Delete,
Insert, Escape, Tab, the F-keys) became a junk byte 0xFF. The same
`fbtk_create_writable_text` wrapper therefore puts
`src/user/apps/netsurf/leptos_text.c`'s handlers in front of upstream's
(`fbtk_set_handler` returns the old one). They do all the editing, in
UTF-8 characters, with the selection and the clipboard; only Enter, the
modifier keys and the focus go on to upstream. `fbtk_keycode_to_ucs4` is
wrapped too, so that keys type what the session's keyboard layout says,
in the page's fields as well. The first click on the URL bar, or F6,
selects the whole address, so that typing replaces it; the next click
places the caret.

The wrappers come in by the linker's `--wrap` (`apps/netsurf/app.mk`).
Without it NetSurf works, but has none of this: that happened unnoticed when
apps became dynamically linked, so `leptos_text.c` now makes such a link
fail.

## Known issues

- **A small image on its own is drawn at the bottom right.** If you open
  an image URL directly and the image is smaller than the window,
  NetSurf scrolls it to a negative offset. This is a bug in the upstream
  framebuffer frontend: `widget_scroll_y` and `widget_scroll_x` in
  `frontends/framebuffer/gui.c` clamp the scroll to the top before they
  clamp it to `content size − view size`, and that difference is negative
  here. Web pages are larger than the view and are not affected. The bug
  is left in place, because the NetSurf sources stay unmodified.
- No JavaScript. Pages that build themselves with scripts show their
  `<noscript>` content, or nothing.
- Modern CSS that NetSurf 3.11 doesn't support, such as `light-dark()`,
  `grid` and custom properties, is ignored. Those pages look plainer.
- The mouse has not been tested much. Scrolling with the keyboard is the
  path that has been checked.
