# Theme files

A theme is the look of the desktop: colours, a few drawing numbers, and
icons. Each one is a single read-only file,

    /usr/share/theme/<codename>.theme

so listing `/usr/share/theme` lists the themes. A theme is **data only**:
no code from a theme ever runs. That matters because a theme is read by
every program that draws, including the display server and the password
prompt, and a theme that could run code could take them over. Its pieces
are also packed into one file owned by root, so they can't be changed one
by one.

| Part | Where |
|---|---|
| The format, and the lists of colours, numbers and icons | `src/include/rat/theme.h` |
| The reader (native and POSIX programs, no malloc) | `src/user/lib/theme.c`, `theme.h` |
| The builder (runs on the build host) | `tools/mktheme/mktheme.c` |
| The themes' sources | `src/themes/<codename>/` |
| The boot test | `src/user/programs/themetest` |

## The themes

| Codename | Name | Look |
|---|---|---|
| `light` | Light | grey and blue: the look LeptOS had before themes. Its values equal the built-in ones in `theme.c`, which every theme falls back to, and themetest checks the two stay equal. `theme_open("light")` works even without the file. |
| `dark` | Dark | Light's dialogs in dark window chrome: a dark top strip, black window borders, grey inactive title bars and light desktop labels |
| `retro` | Retro | cream paper, black ink, flat yellow, teal and orange; see [retro_theme.md](retro_theme.md) |

The user's choice is the `theme=<codename>` line of `~/.config/appearance`.
After saving it, Appearance sends the desktop (registered as `desktop`) an
`APPEARANCE_MSG_CHANGED` message; the desktop reads the file again and
pushes it to the display, so the wallpaper, the desktop and every title
bar take the new theme at once. The display then sends every other
window `WIN_EVENT_LOOK` with the theme's codename, so running programs
can open it and redraw.
The Appearance app offers every theme in `/usr/share/theme`, so a new
`.theme` file there shows up in its list with no code change: its form's
theme box is a `QComboBox` with `leptos=themes` (see
[form_dialog.md](form_dialog.md#supported-widgets)), listing the themes by
name and returning the codename.
It's carried in `struct appearance` as `theme_name`. The struct's first
field, which held the theme as a number before theme files, is now
`reserved` and always 0.

## Making a theme

A theme's source folder holds `theme.ini` and an `icons/` folder:

```ini
[theme]
codename = retro        ; the file's name: a-z, 0-9, _ and -
name = Retro            ; shown to people
version = 2027.1

[colors]
window = FFFAEA         ; RRGGBB; a leading # or 0x is fine

[metrics]
outline = 2
```

The keys are the second column of the lists in `<rat/theme.h>`
(`THEME_COLORS`, `THEME_METRICS`). An unknown key stops the build, so a typo
can't slip through unnoticed. Any key that isn't set is stored as *unset*,
and readers use the built-in Light value for it.

Icons are `icons/<icon>-<size>.bmp`: one of the `THEME_ICONS` names, with
`-` for `_`, in any of the sizes 16, 24, 32, 48, 64, 96 and 128. Each is a
32-bit BMP with alpha. The build packs every theme in `src/themes/` into
`build/themes/<codename>.theme` and installs it.

## The lists

The order of each list gives every entry its number, which is what's stored
in the file. So entries are only ever **added at the end**. A file made
before an entry existed simply lacks it, and readers then use the built-in
value. A reader older than the file ignores the entries it doesn't know.

- **Colours** (`THEME_C_*`): `0x00RRGGBB`, the format gfx and the display
  server draw in.
- **Metrics** (`THEME_M_*`): whole numbers for what colours can't say: the
  outline and border width, the hard-shadow offset (0 means no shadow),
  upper-case button labels, glyph or circle title buttons, and a line under
  the title bar.
- **Icons** (`THEME_I_*`): `folder`, `folder_open` (for `..`), `file`,
  `executable` (a program with no icon of its own), `pdf`, `image`,
  `archive`, `trash`, `trash_full`; then app icons, from
  `THEME_I_FIRST_APP` on, named as the `Icon=` of `.desktop` files
  (`appman`, `doom`, `leptgp`, `edit`, `mdedit`, `monitor`, `sysmon`,
  `play`, `links`, `netsurf`, `settings`, `files`, `terminal`, `paint`,
  `epubreader`, `calc`, `clock`). The desktop prefers a theme's
  app icon to `/usr/share/icons/<name>.bmp`, and shows `trash_full` for
  `Icon=trash` while `/trash` isn't empty.

## The file

The file is little-endian, in this order:

| Part | Contents |
|---|---|
| Header (136 bytes) | `"LTHM"`, format 1, the header's size, the codename, name and version (NUL-padded), then the count and offset of each table and the file's size |
| Colours | one `uint32` per `THEME_C_*`; `0xFF000000` means unset |
| Metrics | one `int32` per `THEME_M_*`; `INT32_MIN` means unset |
| Icon directory | 12 bytes each: icon, size, width, height, offset |
| Pixels | each icon's `width × height` R, G, B, A bytes, rows top to bottom |

## Reading a theme

```c
static struct theme t;                  /* big: it holds its icons */
theme_open(&t, "retro");                /* failing, t is the built-in Light */
uint32_t bg = theme_color(&t, THEME_C_WINDOW);
int line = theme_metric(&t, THEME_M_OUTLINE);
const struct theme_image *im = theme_icon(&t, THEME_I_FOLDER, 16);
if (im)
    gfx_blit(&win, x, y, 16, 16, im->rgba, im->width, im->height);
```

- `theme_list()` calls back with each theme's codename.
- `theme_codename()`, `theme_name()` and `theme_version()` give its names.
- `theme_file_icon()` picks a directory entry's icon from its name.
- `theme_icon_id()` gives the `THEME_I_*` for an icon's key, such as
  `"appman"`, or -1.
- `theme_icon()` returns the size nearest the one asked for (the larger one
  on a tie), reading it the first time it's asked for. A missing icon falls
  back: `folder_open` to `folder`, `pdf`, `image`, `archive` and
  `executable` to `file`, `trash_full` to `trash`; app icons don't fall
  back. If none of those exists,
  you get NULL.

The reader trusts nothing in the file:
- **Codenames:** a codename must match `[a-z0-9_-]`, so `theme_open` can't
  leave `/usr/share/theme`.
- **Header:** the header must name the same theme as the file.
- **Offsets and sizes:** every offset and size is checked against the file
  before anything is read.

A damaged file just fails to open, and the reader keeps the built-in look.
