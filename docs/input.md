# Keyboard and mouse input

How a key press becomes a character in a program, how the keyboard layout
and the mouse are set, and what a program uses to read the typed letter.

## From the key to the program

1. **The keyboard driver** (the PS/2 driver,
   `src/user/programs/ps2/ps2.c`) reads scancodes (set 1) and feeds each
   press and release, raw, to the input service with a call
   (`struct input_feed`, `src/include/rat/input.h`). Mouse packets go
   the same way, with the wheel's notches when the mouse has one: the
   driver switches a PS/2 mouse to the IntelliMouse's 4-byte packets
   (sample rates 200, 100, 80; it then reports id 3), which VirtualBox's
   and QEMU's mice understand; a USB mouse sends the wheel in its boot
   report's fourth byte. The display server gives a wheel turn to the
   window under the pointer.
2. **The input service** (`src/user/programs/inputd/inputd.c`,
   registered as `input`) takes feeds only from root, so one place serves
   every keyboard and mouse: the PS/2 ones and the USB ones (`xhcid`,
   `src/user/programs/xhcid/hid.c`). It sends its one listener, the display server, an `INPUT_KEY` for every
   press and release (`struct input_key`). Nobody else may listen, because
   the keys include passwords: `INPUT_LISTEN` is refused to other users,
   and to anyone while the display server runs (`padtest` checks this). It knows where a key is, not what is printed on
   it: it fills in `ascii` and `ch` from a US layout, and the modifiers
   held on any keyboard, including `INPUT_MOD_ALTGR` (the right Alt) and
   `INPUT_MOD_CAPS` (Caps Lock on). It also **repeats** a held key: after
   500 ms, then about 30 times a second (`INPUT_REPEAT_DELAY_MS`,
   `INPUT_REPEAT_MS`), until it is released or another key is pressed.
   The keyboard's own repeats are dropped, so a PS/2 keyboard (which
   repeats by itself) and a USB one (which does not) behave the same.
3. **The display server** translates every key again with the session's
   layout (`translate_key`, using `src/user/lib/keymap.c`) before it
   handles shortcuts or passes the key to the focused window. After that,
   `ch` is the character the key typed, as a Unicode code point, and
   `ascii` is `ch` when it is ASCII (else 0). On a layout with AltGr
   characters, AltGr no longer counts as Alt, so AltGr+Q (@ on a German
   keyboard) is not taken for an Alt shortcut.
4. **The program** gets the key in its `WIN_EVENT_KEY`. Shortcuts that
   name keys by position (Super+D, Super+E, Super+G, Super+I, Super+L, PrtSc, the arrows) still use
   `scancode`, so they stay on the same keys whatever the layout.

## Layouts

`src/user/lib/keymap.c` holds the layouts: US, UK, German, French and
Hungarian. Each layout is written the way the keyboard looks: one UTF-8
string per row of keys and per level (plain, Shift, AltGr, AltGr+Shift),
with a space where that level types nothing.

- **Caps Lock** acts as Shift on keys whose Shift character is the
  capital of the plain one, so it capitalises ő but leaves the digits.
- **Dead keys** (the German ^ ´ \` and the French ^ ¨) type nothing on
  their own. They put their accent on the next letter: ^ then e gives ê.
  ^ then Space gives a ^ on its own, and so does pressing ^ twice.
- With **Ctrl** held a key gives its plain character, with no accents, so
  Ctrl+Z is the key printed Z on every layout.

Adding a layout means adding an entry to `sources[]` in `keymap.c` and an
item with its title to the layout box in `src/forms/input.ui`.

## Settings

`~/.config/input` (or `$LOCALAPPDATA/input`) holds the user's settings
(`src/user/lib/inputcfg.c`):

```
layout=hu
mouse_speed=5
left_handed=0
```

- **The desktop** reads it at login and hands it to the display server
  with the `WIN_INPUT` call (`input_settings_push`).
- **The Input settings** (`/bin/inputset`, the Input icon on every
  user's desktop) shows the form `/usr/share/forms/input.ui`. On Save it
  writes the file and pushes it at once.
- The display server takes `WIN_INPUT` only from the session's own user
  (the owner of the desktop window) or root. When the session ends (the
  desktop window goes away) it returns to the defaults: US layout, speed 5,
  right-handed.

The mouse speed is applied in the display server: the movement is
multiplied by a factor in quarters (speed 5 is ×1, 1 is ×¼, 10 is ×3),
and what a slow factor leaves over is kept for the next packet.
Left-handed swaps the left and right buttons before anything else sees
them.

## Reading the typed letter

- `key.ch`: the code point (0 for a release, a modifier, an arrow, or a
  dead key waiting for its letter).
- `gfx_key_utf8(&key, buf)` (`src/user/lib/gfx.h`): the letter as UTF-8
  in a 5-byte buffer; returns the number of bytes.
- `src/user/lib/utf8.h` (header only, for native and POSIX programs):
  `utf8_encode`, `utf8_decode`, and `utf8_next` / `utf8_prev` /
  `utf8_char_len` for moving a cursor and deleting by whole characters.
- `key.ascii` still works for ASCII, and is 0 for any other character.

## Typing into a text field

A field keeps UTF-8 text and a cursor that is a byte index, always at the
start of a character. `utf8.h` has the editing steps:

- `utf8_printable(key.ch)`: whether the key types into a field (not a
  control character).
- `utf8_insert(buf, cap, &len, &cur, key.ch)`: insert at the cursor;
  -1 when it does not fit.
- `utf8_backspace(buf, &len, &cur)` and `utf8_delete(buf, &len, cur)`:
  remove a whole character.
- `utf8_append` / `utf8_pop`: the same for a field typed only at its end
  (a name, a password), with an `int` length.

Measure with `gfx_text_width`, not `strlen`: a character is 1-4 bytes.
A password field draws one star a character (`utf8_count`).

### One-line fields: `textfield.h`

Every one-line field uses `src/user/lib/textfield.h`, so they all edit
alike. A `struct textfield` sits on the caller's buffer and keeps the
caret, the selection's other end (the anchor) and the horizontal scroll:

| Keys / mouse | What it does |
| --- | --- |
| Left / Right, Home / End | move by character / to an end |
| Ctrl+Left / Ctrl+Right | move by word |
| Shift + any of those | grow or shrink the selection |
| Backspace / Delete | remove the selection, else a character (Ctrl+Backspace: a word) |
| typing | replaces the selection |
| Ctrl+A | select all |
| Ctrl+C / Ctrl+X / Ctrl+V | copy, cut, paste (the system clipboard) |
| press / drag / double press | place the caret / select / select a word |

Ctrl shortcuts follow the layout's letters, so Ctrl+A is the key marked
A. A password field shows stars and refuses copy and cut.

```c
struct textfield tf;
tf_init(&tf, buf, sizeof buf);          /* keeps the text in buf */
tf.reject = "/";                        /* optional: refused characters */
...
if (tf_key(&tf, &ev.key)) redraw();     /* Enter, Esc and Tab stay yours */
if (tf_mouse(&tf, &ev)) redraw();
...
ui_textfield(&win, &T, &tf, x, y, w, h, scale, focused);  /* box + text */
```

`tf_draw` draws without the box, in colours you pass (`struct tf_style`).
Positions for the mouse come from the last draw.

**The clipboard** (`clip.h`, `clipboard.md`) holds text, files, a picture
or a sound. A text field copies and pastes text, at most 4096 bytes: a
longer selection is refused with a notification, not cut.

Who uses it:

- **The small fields**: inputbox, the Files name prompt, the file dialog's
  name, deskedit (two fields; a press picks one) and Run as.
- **Form dialogs** (formdlg): every text field; a `.ui` field's
  `maxLength` counts characters, as in Qt. An unfocused field keeps its
  selection in the dimmer selection colour.
- **Passwords at login** (greeter) and the display server's password
  prompt type and erase by character, but have no selection: the display
  server is not a libgfx program, and a password has nothing to copy.
- **Markdown editor**: the caret is a byte, its grid column is counted
  in characters; up and down keep the column.
- **Terminal**: a key's character goes to the shell as UTF-8. The screen
  collects the UTF-8 the shell writes into one character a cell (16 bits:
  every font character is below U+10000). ptyd's line editing and the
  shell's (`lib/termline.c`) erase a whole character.
- **Lua**: a `gfx` key event's `char` is the character as a UTF-8 string;
  `term.readkey()` returns a UTF-8 character as one key. The Text Editor
  (`edit.lua`) moves and deletes by character.
- **NetSurf** (`apps/netsurf/leptos_text.c`): `fbtk_keycode_to_ucs4` is
  wrapped so a key gives the character the session's layout types, for
  a page's form fields and the URL bar. A letter key is sent as the
  letter it types, so Ctrl-Z is the key marked Z.
  - The URL bar edits like a `textfield` (the table above), though it is
    upstream's widget. Our key, click and redraw handlers sit in front of
    upstream's: ours do all the editing and keep the selection.
  - Upstream draws the text and caret; then the selected span is tinted
    (each pixel multiplied by a light blue), so the text stays readable.
  - Clipboard calls go through `leptos_surface.c`, so no native LeptOS
    header meets NetSurf's.
  - A page's own form fields are NetSurf's, with its own selection.

## Text and fonts

Text in LeptOS is UTF-8 (`src/user/lib/utf8.h`). `gfx_text` and
`gfx_text_width` decode it, and so does the display server for window
titles.

Fonts carry a fixed set of characters (`src/include/rat/charset.h`), 342 of
them:

- ASCII
- Latin-1 Supplement (é ö ü ß ç « » £ ...)
- Latin Extended-A (ő ű č ł ś ž ...)
- the spacing accents a Hungarian keyboard types (ˇ ˘ ˛ ˙ ˝)
- dashes, curly quotes, the bullet, the ellipsis and the euro sign

A font file (`.rfn`, `.rfn2`) stores glyph i for the character
`charset_codepoint(i)`. The first 95 are ASCII, as before, so an older
ASCII-only file still loads; a character it lacks is drawn as `?`.

- **The built-in font** (`src/include/rat/font4x8.h`) is 3×8 pixels. It
  builds an accented letter from its base letter and a one-row mark on top
  (`font4x8_row_cp`). Row 1 stays empty under the mark, and a capital is
  squeezed into rows 2–5 to make room. In 3 pixels the marks LeptOS's
  layouts type stay distinct: acute `..#`, double acute `.##`, grave `#..`,
  circumflex `.#.`, diaeresis `#.#`. A cedilla or ogonek goes below. The
  letters that are not a letter plus a mark (ß, æ, ł, đ...) and the symbols
  are drawn by hand. `tools/mkfont/font4x8_unicode.py` writes these tables from Unicode's decompositions and holds the drawings; edit them there and run it again.
- **The .rfn files** (`system.rfn`, `system-bold.rfn`) are written from the
  built-in font by `tools/mkfont`, with all 342 glyphs.
- **TrueType fonts** are baked with every character in the set, at build
  time by `tools/mkttf` (`DejaVuSansMono.rfn2`) and at run time by
  `lib/ttf.c` (Appearance's font choice). A grayscale font keeps at most
  512 KiB of glyph pixels (64 KiB when `tools/mkttf` bakes it), which holds
  every character at 54 pixels: at larger sizes the last ones may be left
  empty, but ASCII comes first.

## Known limits

- The login screen uses the layout of the user picked in its list; before
  anyone is picked, and in the boot menu, it is the US one.
- Links (a text-mode browser in the Terminal) shows UTF-8 as it decides;
  it has not been tested with it.
