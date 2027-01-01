# The Retro theme

A third look for LeptOS, after Light and Dark, after the
pop-up windows of old computers: cream paper, thick black
outlines, and flat yellow, teal and orange. It is being tried on the
`retro-design` branch.

Pick it in **Appearance → Theme → Retro**. It is saved as `theme=retro` in
`~/.config/appearance`, and every program draws it from the theme file
`/usr/share/theme/retro.theme`, built from `src/themes/retro/theme.ini`
(see [theme_format.md](theme_format.md)). No program has Retro's colours
built in.

## The palette

| Colour    | Used for (the theme's keys)                                        |
|-----------|--------------------------------------------------------------------|
| `#FFFAEA` cream  | dialog paper, the top strip, file marks (`window`, `panel`, `file`, `menu`) |
| `#FFF6D9` paper  | button bars, headers, inactive title bars, the wallpaper (`strip`, `title_inactive`, `desktop`) |
| `#1A1A1A` ink    | outlines, rules, borders, text (`outline`, `rule`, `border`, `text`, ...) |
| `#FDBE11` yellow | the focused title bar, Cancel, selected rows (`title`, `button`, `selection`) |
| `#01C9AD` teal   | OK / default buttons, focus rings, scroll tracks (`default_button`, `focus`, `scroll_track`) |
| `#F85C2B` orange | the close circle, slider knobs, error icons (`close`, `accent`, `danger`) |

Outlines, borders and rules are 2 pixels thick (the metrics `outline`,
`border`, `title_rule`); hard shadows are 3 (`shadow`).

## Where it is drawn

- **Window chrome** (`programs/display/display.c`): the display server
  starts before the filesystem and can't read theme files, so the desktop
  sends it the theme's chrome (`struct appearance_chrome`) along with the
  appearance settings. In Retro, window borders are 2 pixels of ink instead
  of 1. The title bar is a yellow band (paper when the window isn't
  focused) over an ink rule, with ink text. Since `title_buttons` is 1,
  three ink-ringed circles replace the glyph buttons: close orange, maximise
  teal, minimise cream. They take the inactive bar's colour when the window
  isn't focused, and a dialog shows only the close circle. The top strip is
  cream with an ink rule. Title-bar colours picked in Appearance win over
  the theme's once they differ from the defaults; the wallpaper colour
  always applies.
- **Form dialog** (`apps/formdlg`): see [form_dialog.md](form_dialog.md#looks).
- **System dialogs**: message box, input box, file dialog, properties and
  run-as, through `lib/uitheme.c`. `ui_theme_load()` opens the user's theme
  file and fills `struct ui_theme` from its colours and metrics; `ui_button`,
  `ui_field`, `ui_strip`, `ui_badge` and `ui_outline` draw the pieces. A
  theme whose `outline` metric is 2 or more is drawn outlined, like Retro,
  and its `shadow` and `uppercase` metrics set the shadows and labels. It's
  native-only, because it finds the home directory with `user_home`.
- **Desktop** (`apps/desktop`): opens the user's theme file when it reads
  the appearance settings. Folders, files and the Trash get the theme's
  48-pixel pictures. In an outlined theme, app icons keep their pictures but
  get an ink frame and a hard shadow; the drawn tiles become a yellow folder,
  a lined cream page and a teal app tile; and a selected icon's label sits on
  a yellow tab instead of a blue cell. The right-click menu takes the theme's
  menu colours, with a thick frame when outlined. Labels use `desktop_text`.
- **Wallpaper**: still the user's colour. Choosing a theme in Appearance sets
  it to that theme's `desktop` colour (Retro's is the paper, as in the
  design). It stays as it is if the wallpaper was changed in the same visit,
  or was the user's own colour rather than the old theme's.

- **Files** (`apps/filer`): MGF's widgets, which take the theme as every
  MGF program does: a yellow selected row, the theme's file icons, a teal
  scroll track with a cream thumb, an ink-framed cream right-click menu. The
  new-folder prompt is the system's input box.
- **Terminal** (`programs/terminal`), and so **Edit** and every other
  terminal program: the theme gives the terminal's colours, `term_background`,
  `term_text`, `term_cursor` and the 16 ANSI colours `term_0` ... `term_15`.
  The default text and background have their own colour slots, apart from
  ANSI black and white, so a paper background doesn't swallow text printed
  in black (`ESC[30m`). Retro is ink on paper with an orange cursor, every
  ANSI colour darkened enough to read on the paper: "white" is a warm grey,
  and bright white (bold default text) the darkest ink. Edit's status bar,
  inverse video, comes out as a paper-on-ink band.
- **Kernel journal** (`programs/logview`): the theme's `log_background`,
  `log_text`, `log_program` (lines from programs) and `log_notice`. Retro
  is ink on paper, with programs' lines in green and notes in orange. init
  starts it as root before anyone logs in, so it starts in root's theme
  (`/.config/appearance`); once a session starts, it follows the
  session's theme (see below).
- **Clock** (`programs/clock`): the theme's `clock_background`,
  `clock_time` and `clock_dim` (the date and uptime). Retro is ink digits
  on paper with warm-grey small print. `/etc/session` starts it as the
  logged-in user, so it follows the user's theme.
- **Paint** (`programs/winpaint`): drawn with `uitheme`. The menu bar,
  tool panel and status line are `strip`, ruled in ink when outlined; the
  chosen tool and brush size take the selection colour, every tool button
  an ink outline; the scrollbars and drop-down menus take the theme's.
  The backdrop around a small picture is `text_dim` when outlined (Retro's
  warm grey), else `rule`. The picture's own ink and paper don't change.
- **NetSurf**: its toolbar, status bar and scrollbars come from the
  framebuffer toolkit's fixed colours. The sources stay unmodified, so
  `apps/netsurf/leptos_theme.c` wraps the toolkit's `fbtk_create_*`
  calls at link time (`ld --wrap`) and swaps those colours: the frame grey
  for `strip`, the scroll well for `scroll_track`, black for `text` and
  white (the address box) for `field`. Retro gives a cream toolbar and
  teal scroll wells. Web pages are drawn as they are.


## Changing the theme while windows are open

When the desktop pushes a new look to the display (at login, and after
Appearance saves), the display sends every other window
`WIN_EVENT_LOOK` with the theme's codename (`struct win_look_event` in
`<rat/window.h>`; `gfx_event.theme` in libgfx). The terminal (and so
Edit), Files, Paint, the Clock and the Kernel journal open that theme
and redraw; `ui_theme_use()` does it for the `uitheme` programs. The
terminal also reads the font again. Title bars change with the display.
NetSurf's toolkit keeps each widget's colours from when it was made, so
`leptos_theme_relook()` walks its widget tree and swaps the old theme's
colours for the new one's, then asks for a redraw.

Open dialogs switch too: the message box, input box, file dialog,
Properties, Run as root and the form dialog (every settings dialog, such
as Appearance itself) redraw in the new theme. A form keeps the values it
shows. Apps with their own colours (the games, the Lua apps) don't change.

## Icons

`tools/retroicons/mkretroicons.py` draws the pictures, each with a function
of its own: thick ink outlines and flat cream, yellow, teal and orange. It
writes 32-bit BMPs with alpha to `src/themes/retro/icons/`: 16 and 48
pixels for files and folders (the small ones with thicker lines and fewer
details), 48 for apps. Those BMPs are committed, so a build does not need
Pillow, and `mktheme` packs them into `retro.theme`. To change one, edit its
function and run the script on a machine with Pillow.

| Icon          | For                                              |
|---------------|--------------------------------------------------|
| `folder`      | a folder                                         |
| `folder-open` | `..`, the parent folder                          |
| `file`        | any other file (the pack's PDF page, label removed) |
| `pdf`         | `.pdf`                                           |
| `image`       | `.bmp .png .jpg .jpeg .gif`                      |
| `archive`     | `.zip .lapp .tar .gz .tgz`                       |
| `trash`, `trash-full` | the Trash: on the desktop, `trash-full` while `/trash` has anything in it |
| `executable`  | a program with no other icon: a file with an x bit, or an app launcher without `Icon=` (a cog) |

Files (16 px) takes them from the theme with `ui_file_icon()` in
`lib/uitheme.c`; the desktop (48 px) with `theme_icon()` and
`theme_file_icon()`, blending them by their alpha. A theme without icons
gets the drawn marks and tiles.

App icons are named as the `Icon=` of `.desktop` files: for `Icon=appman`
the desktop looks up the theme icon `appman` (`theme_icon_id()`), and
uses `/usr/share/icons/appman.bmp` only if the theme has none. They have
no fallback, so an app the theme doesn't cover keeps its own picture.

| Icon | Apps | The picture |
|---|---|---|
| `appman` | App Manager | an arrow into a box |
| `settings` | Appearance | sliders |
| `leptgp` | LeptOS GP | the chequered flag |
| `doom` | Doom | a horned face |
| `edit` | Editor | a page and a pencil |
| `mdedit` | Markdown editor | a window with a heading and text |
| `monitor` | Monitor | a window with bars |
| `sysmon` | sysmon | a screen with a pulse |
| `play` | play | two notes |
| `links` | Links | two links of a chain |
| `netsurf` | NetSurf | the globe on a wave |
| `files` | Files | the open folder |
| `terminal` | Terminal | a screen with a `>_` prompt |
| `paint` | Paint | a palette and a brush |
| `epubreader` | EPUB reader | an open book |
| `calc` | Calculator | a calculator |
| `clock` | Clock | a clock face at ten past ten |

Home and Temp are folders and get the folder picture. The other apps
(Calendar, Mail, Spreadsheet...) keep their own tiles.

Other apps (Doom, LeptOS GP, the Lua apps...) draw their own colours.
