# Localization

LeptOS speaks the user's language: English, German, French or Hungarian.
The desktop, the system's windows and dialogs, the apps and their packs
show their text in it, and write numbers, sizes, dates and times its way.
Command-line tools stay English.

The translations were written with Claude (machine translation). Each
`.po` file says so at the top, and each is still to be checked by a
native speaker.

## For the user

The language is chosen in **Appearance** (the Language box; see
`language.md`). A program started after saving uses the new language
straight away. The desktop, the tray and other programs already running
keep the old one until they start again, at the next login at the latest.

What follows the language:

- the login screen and the lock screen (the language of the user picked,
  or of the session's user);
- the desktop: its menu and the launchers' names (`Name[hu]` lines in
  `.desktop` files);
- the system's windows: Settings and its panels, Files, the App
  Manager, Games, the Terminal's window, the Kernel journal's title, the
  volume mixer, Run as root, the file and message dialogs, the installer;
- the apps in packs: Archives, Calculator, Calendar, Clock, Contacts,
  DevKit, Documents, Doom's messages, Editor, the EPUB reader, the
  Image Viewer, the Jukebox, LeptOS GP, Mail, the Markdown editor, Paint,
  the Software Center, Spreadsheet, System Monitor, the Video Player;
- the App Manager's list: each pack's title and description;
- Links (its own translations) and NetSurf (German and French; it has no
  Hungarian);
- numbers, sizes and dates: "1 234,5" and "2026. 12. 16." in Hungarian,
  "1.234,5" and "16.12.2026" in German.

What stays English: command-line tools and their messages, the kernel
log, and anything a translation does not have yet.

## How it works

The text in a program's source stays English, and is marked:
`_("Open")`. At run time `gettext` looks it up in a **catalog** for the
user's language and returns the translation, or the English text when
the catalog does not have it. This is GNU gettext's design and its
interface: catalogs are the standard `.po` (text, for translators) and
`.mo` (compiled) files, and any `.po` editor (Poedit, Lokalize) works on
them.

The library is LeptOS's own, `src/user/lib/intl.c` (`libintl.h`): built
into native programs, and `/lib/libintl.so` for POSIX ones. It has
`gettext`, `ngettext`, `pgettext` (with a context), their `d`/`dc`
forms, `textdomain` and `bindtextdomain`, and reads GNU `.mo` files
including their `Plural-Forms` rule.

**Domains.** Each program's text is a domain, with its own catalogs.

| Where | Catalogs | Domains |
|---|---|---|
| The system | `/usr/share/locale/<lang>/LC_MESSAGES/<domain>.mo` | one per program: `desktop`, `filer`, `appman`, ... (`src/locale/<domain>/`); `forms` for the system's dialog forms |
| A pack | `/apps/<pack>/locale/<lang>/LC_MESSAGES/<pack>.mo` | the pack's name (`src/packs/<pack>/locale/`) |

**The language** is looked up as `hu_HU`, then `hu`. It comes from the
first of: `intl_set_language()` in the program; the `LANGUAGE`
variable; the user's choice (the locale file, then `LANG`;
`user_lang()`); `en_US`.

**LANG for every app.** applaunch passes its environment to the apps it
starts, with `LANG` set to the user's language (`hu_HU.UTF-8`). Programs
that follow `LANG` themselves, as Links and NetSurf do, speak it too.

## Numbers, sizes, dates and times

`lib/intlfmt.c`, in the same library:

| Function | English (US) | Hungarian |
|---|---|---|
| `intl_number` | `1,234,567` | `1 234 567` |
| `intl_fixed` (2 decimals) | `314.15` | `314,15` |
| `intl_size` | `1.5 MiB` | `1,5 MiB` |
| `intl_date` | `12/16/2026` | `2026. 12. 16.` |
| `intl_date_long` | `Wednesday, December 16, 2026` | `2026. december 16., szerda` |
| `intl_time_str` | `3:04:05 PM` | `15:04:05` |
| `intl_strftime` | strftime's `%Y %m %d %H %M %S %p %B %b %A %a %x %X %R`, LeptOS's `%L` (the long date), `%-d` without the leading zero | |

`intl_first_weekday`, `intl_weekday` and `intl_time_from_unix` help
with calendars. The rules are in the language's file,
`/usr/share/system/lang/<code>.txt` (`src/lang/`):

```
decimal=,
thousands=\s
size_units=B,KiB,MiB,GiB,TiB
date=%Y. %m. %d.
date_long=%Y. %B %-d., %A
time=%H:%M:%S
time_short=%H:%M
am=de.
pm=du.
first_weekday=1
months=január,február,...
months_short=jan.,febr.,...
days=vasárnap,hétfő,...
days_short=V,H,...
```

`\s` is a space. A line a file lacks comes from `en_US.txt`. `de` and
`de_AT` use `de_DE.txt`.

The user can count the clock's hours the other way: `HOURS=12` or
`HOURS=24` in their locale file (`~/.config/locale`, beside `LANG`;
`user_locale_get`/`user_locale_set` in `userdir.h`) replaces `time` and
`time_short` with `%-I:%M:%S %p` / `%-I:%M %p` (AM and PM where the
language has no `am`/`pm`) or `%H:%M:%S` / `%H:%M`. `intl_set_hours(12,
24 or 0)` overrides it in a program, as the lock screen does for the
locked user.

## Translating a program

**C** (native or POSIX):

```c
#include "libintl.h"
#define _(s)  gettext(s)
#define N_(s) (s)                      /* marked only, for a table */

bindtextdomain("mypack", "/apps/mypack/locale");   /* a pack; not for a system program */
textdomain("mypack");
gfx_text(w, x, y, _("Open"), color, s);
snprintf(b, sizeof b, ngettext("%d file", "%d files", n), n);
```

- A string in a table (a menu) is marked with `N_` and translated where
  it is shown, `_(item->label)`.
- A format with nothing to fill goes through `"%s"`:
  `snprintf(b, n, "%s", _("Done"))` (-Wformat-security).
- Widths must fit the longest language: measure the text
  (`gfx_text_width`) instead of fixing a button's width.
- `/* TRANSLATORS: ... */` just before a string goes into the catalog
  with it, for the translator.

**Lua** (the `sys` module 1.2):

```lua
local _, ngettext = sys.gettext("mypack")
w:text(8, 8, _("Settings"), 0xFFFFFF)
local s = ngettext("%d lap", "%d laps", n):format(n)
```

`sys.gettext(domain [, dir])` binds the pack's own `locale/` when it has
one. Do not name a throwaway variable `_` (`for _, v in ipairs(t)`): it
would hide the lookup. The LeptOS scripts use `__`.

**Forms** (Qt Designer `.ui`, shown by formdlg): every `<string>` is
translated, in the domain named by the top widget's dynamic `domain`
property (else `forms`); a pack's form uses its pack's catalogs.
`notr="true"` on a `<string>` leaves it as it is (a `{field}` filled in
by the program, a colour value). An item's value stays English, so a
program reading the form gets the same answer in every language.

**Manifests** (`manifest.json`): `"title[hu]"`, `"description[de]"` and
so on next to `"title"` and `"description"`. The App Manager and `open`
take the full code (`hu_HU`), then the language (`hu`), then the plain
key.

**Launchers** (`.desktop` files): `Name[hu]=...`, read the same way.

**Third-party programs** keep their sources: they get `LANG`, and their
own translations do the rest (Links' built-in ones; NetSurf's
`share/netsurf/<lang>/Messages`, made at build time from upstream's
`FatMessages`).

## The build

`mk/locale.mk` does the work. It needs GNU gettext on the build machine
(`msgfmt`, `xgettext`, `msgmerge`, `msginit`; Debian and Ubuntu: `apt
install gettext`).

A domain is a folder with a `POTFILES` list of its sources:

```
src/locale/<domain>/POTFILES                  a system program
src/packs/<pack>/locale/POTFILES              a pack (the domain is the pack's name)
```

with, beside it, the template `<domain>.pot` and one `<lang>.po` per
language.

- **`make pot`** runs xgettext on the sources (C, Lua, and `.ui` forms
  through `src/locale/ui.its`), writes the template when more than its
  date changed, and brings every `.po` up to date with it (msgmerge).
  New strings come in untranslated; changed ones are marked `fuzzy`.
- **The build** compiles each `.po` with `msgfmt -c`, which also checks
  it: a broken file, or a translation whose `%` conversions differ from
  the English, fails the build. Untranslated and fuzzy strings stay
  English.
- System catalogs go on the drive in `/usr/share/locale`. A pack's go in
  the pack: its `pack.mk` lists `$(call pack_locale_mo,<pack>)` among
  the prerequisites and passes `$(call pack_locale,<pack>)` to mkpack.

A new system domain is a `src/locale/<domain>/POTFILES` and a
`textdomain("<domain>")` in the program. The devkit's `c-window` and
`lua-window` templates have the same rules (`make pot`).

**A new language** is:
1. a language file, `src/lang/<code>.txt` (its name and its formats);
2. a `.po` for each domain: `msginit -l <lang> -i <domain>.pot -o <lang>.po`,
   then the translations;
3. `make`.

## Tests

- `intltest` (a boot test): lookups, plurals, contexts and the
  pack's own catalogs, through `/lib/libintl.so`.
- `intlsystest` (a boot test): the native library and the system catalogs.
- `make intl-check` (on the build machine, not part of the build): the
  library against glibc's gettext and Python's on the same catalogs, and
  the formats against golden cases and Python's calendar.

## Limits

- Sorting is the same in every language: case and accents aside ("Óra"
  among the o's), numbers by their value (`src/user/lib/namecmp.h`). A
  language's own order (ö after o in Hungarian) is not followed.
- newlib has the "C" locale only: `setlocale` changes nothing, and
  `printf("%f")` always writes a point. Programs format with `intl_*`.
- One language at a time: the first match in `hu_HU`, `hu`; no fallback
  list beyond English.
- Fonts cover Latin-1 and Latin Extended-A (`rat/charset.h`): languages
  that need other scripts would need more glyphs.
